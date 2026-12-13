# M1.2 learning guide

M1.2 adds raw storage for future MemTable records and an ordering for versioned keys. Read the interfaces alongside the examples. [Arena](../src/util/arena.h) · [Internal keys](../src/db/internal_key.h)

## Storage duration and allocator costs

A local `Arena arena;` normally has automatic storage duration. The compiler may place the arena object on the stack. Its backing arrays come from dynamic storage and have addresses independent of the location of the arena object. Returning a pointer to a local array would leave a dangling pointer when the function returns. Returning a pointer from an arena depends on the lifetime of the arena, which can extend beyond the allocation function.

A general-purpose heap allocator supports separately sized allocations, arbitrary deallocation order, and reuse of freed regions. It may need free lists, size classes, metadata, and synchronization. The arena groups objects that will die together. It obtains a few blocks from the general-purpose allocator and hands out slices of those blocks. This trades individual deallocation for stable addresses and fewer heap requests. One growing buffer would eliminate the block-owner vector and invalidate pointers on relocation. Separate heap allocations would preserve addresses and spread the objects across more allocations.

The tests fill one 4 KiB block exactly, cross into the next block, and keep using the original bytes. A seeded workload also verifies earlier regions after many later allocations. [Arena tests](../tests/unit/arena_test.cc)

## Bump allocation, fragmentation, and locality

For small allocations, the arena tracks an address and a remaining byte count. `Allocate(3)` from a fresh arena obtains a 4096-byte block, returns the start, and leaves the pointer at byte three. Further small allocations use the rest of the block. Requests above 1024 bytes obtain dedicated arrays and preserve the small-block cursor. The accounting includes all the reserved array capacity, so the first three-byte request reports 4096 bytes, and a later dedicated 1025-byte request raises the figure to 5121 bytes. Neither value measures process RSS.

Internal fragmentation is unused space within reserved storage. Here it includes alignment gaps and abandoned block tails. External fragmentation arises when available space is split across regions and a large contiguous request cannot use it. The arena does not search old blocks for gaps, so a large request obtains a dedicated block. The general-purpose heap may still have fragmentation of its own. Smaller shared blocks reduce slack while increasing allocator traffic. Larger ones can improve density for sustained allocations and strand more capacity at teardown.

Consecutive small allocations usually keep records close in virtual memory. Cache lines fetch nearby bytes together, which can make sequential access cheaper. A pointer-chasing skip list has access patterns that may reduce this advantage. The tests establish adjacency and stable bytes. They establish no cache-hit or performance measurements.

The small fit path takes O(1) time. Block ownership insertion is amortized O(1) and can move O(b) owner records when the vector grows, where b is the number of blocks. It never moves the arrays. Destruction makes b deallocation calls. Space is total capacity plus O(b) owner bookkeeping.

## Alignment and C++17 object lifetime

`alignof(T)` is the address-alignment requirement of T. A pointer suitable for arbitrary bytes can fail this requirement after an odd-sized allocation. `AllocateAligned` uses `alignof(std::max_align_t)` to support fundamental alignment. Extended alignment, such as a type with a stronger `alignas`, is outside its contract. If the current address is offset 3 from a 16-byte aligned base, the next 16-byte aligned address is offset 16, so the padding is 13. `std::align` accounts for this padding within the available span. If the padded request cannot fit, the arena uses the aligned base of a fresh block.

Misaligned placement of an atomic object violates the C++ alignment requirement. A processor or runtime may fault, or the operation may fail to provide the semantics the code expects. A correctly aligned address is only the storage prerequisite. In C++17, explicitly construct the object before accessing its members.

```cpp
struct Link {
  std::atomic<Link*> next{nullptr};
};

lsmkv::Arena arena;
auto* storage = arena.AllocateAligned(sizeof(Link));
auto* link = ::new (storage) Link{};
link->next.store(nullptr, std::memory_order_relaxed);
link->~Link();
```

The non-allocating placement form of new uses existing storage and returns the constructed object's typed pointer. The owned `unsigned char[]` provides storage for the object. The arena destroys the byte arrays in its destructor. The caller runs any required object destructors first. Casting the raw address to `Link*` by itself would leave the atomic member unconstructed. The tests construct a node with an atomic member, read and write the atomic, and invoke its destructor. [C++17 working draft, object model and new expressions](https://www.open-std.org/JTC1/SC22/WG21/docs/papers/2017/n4659.pdf)

A future reader needs both a live arena and initialized objects. An atomic member does not make allocation thread-safe. The future skip list must publish a pointer with release semantics after constructing and initializing its node, and readers must acquire that published pointer. The arena must outlive readers, and the owner serializes allocation and memory-accounting queries.

## RAII and exception safety

The arena uses `unique_ptr<unsigned char[]>` to pair arrays with `delete[]`. `NewBlock` temporarily owns a fresh block before it adds its smart pointer to the vector. Successful insertion transfers ownership. If bookkeeping allocation fails, stack unwinding releases the pending array. The active pointer and accounting change only after successful insertion. If accounting would wrap, the code throws `std::bad_alloc` before asking the allocator.

An alternative would manage raw pointers manually and catch failures to free them. That approach leaves ownership implicit between statements. RAII makes cleanup dependent on scope. The tests trigger deterministic span and accounting rejections, then verify that the old contents, allocation cursor, and accounting still work. They do not exhaust physical memory or inject a failed vector allocation.

## Internal keys and bit packing

An internal key stores the user key followed by a Fixed64 trailer. The expression `(sequence << 8) | type` makes room for the type in the low byte. For `61 00 80` and sequence `0x01020304050607`, the value-type encoding is `61 00 80 01 07 06 05 04 03 02 01`. Parsing shifts the trailer right by eight for the sequence and masks the low byte with `0xff` for the type. Numeric shifts operate on the decoded word. The codec handles disk byte order.

A separate sequence object would avoid decoding during comparison and add space to each record. The packed key keeps one canonical binary representation, with validated bounds before encoding or parsing. `InternalKey` owns its string. Its lvalue-only `Encode` returns a borrowed Slice, and parsed or extracted user keys also borrow their backing bytes. Mutation, moving the owner, or destruction can invalidate a view. Treat a default key as unassigned.

Checked parsing rejects bad sizes, types, and stored sequence zero before publishing output. Checked append stages a whole key before mutating its destination. This supports a Slice that borrows from the destination and avoids partial keys on failure. Appending to an existing string copies the staged bytes. An empty destination takes the staged buffer by swap. The known-vector, alias, and output-preservation tests exercise these paths. [Internal-key tests](../tests/unit/internal_key_test.cc)

## Sequence bounds and reservation

A 56-bit sequence can represent 0 through `2^56 - 1`. Zero is reserved for the initial state and a lookup boundary, so stored entries begin at one. When the last committed sequence is 10 and the count is three, `ReserveSequenceRange` produces [11, 13]. It first checks whether the count fits in `max - committed`. Computing `committed + count` first could wrap and make an invalid range appear small. An empty request returns first zero and retains the committed value as last. The helper leaves the output unchanged on failure.

The helper performs O(1) work and does not publish a sequence, limit the size of a WriteBatch, or synchronize writers. Its caller will validate batch limits and publish a committed watermark after the whole write becomes visible. Tests cover exact exhaustion, one operation over the bound, invalid current sequences, empty reservations at the maximum, and a count near the integer limit.

## Strict weak ordering and historical lookup

Order user keys by ascending unsigned bytes, then compare equal-user versions by descending sequence and descending type. This forms a lexicographic order on three ordered fields. Equivalent entries compare false in both directions, and less-than is irreflexive and transitive. Comparing the decoded trailer numerically implements the last two fields, since the sequence occupies every bit above the type. Comparing raw little-endian trailer bytes would put some values across a byte boundary in the wrong order, such as sequence 255 versus 256.

Keeping versions adjacent allows one `lower_bound` search for the newest eligible entry. A bound for sequence S uses type 1, the highest valid type, so it sorts at or before both types at S. Any entry with sequence greater than S sorts before the bound and is skipped. After the search, verify the candidate's user key. If it matches and is a deletion, the correct result is absence. Continuing to an older value would resurrect the deleted record.

| Read sequence | Versions for user key | Result |
| --- | --- | --- |
| 0 | Delete at 3, value v2 at 2, value v1 at 1 | Absent. The search can reach the next user key. |
| 1 | Same history | v1 |
| 2 | Same history | v2 |
| 3 or later | Same history | Absent, because the tombstone is visible. |

Ascending version order could support a backward search but would change the seek operation and its boundary handling. A separate list per user key would simplify per-user history and introduce a second indexing structure. The implemented comparator compares up to the common user-key length and reads the fixed trailer only on ties. A sorted array can seek in O(log n) comparisons. A seeded test compares the complete production ordering to a reference comparator over the original bytes, sequences, and types. Explicit tests cover type ties, binary prefixes, ordering laws, exact seeks, and next-user-key rejection.

## C++17 features to recognize

- Ref-qualified methods distinguish lvalues and rvalues. The deleted `Encode() const&&` catches direct borrowing from a temporary owner.
- `std::void_t` makes validity of an expression a compile-time test. The tests use it to check that `Encode` is available only on lvalues.
- `inline constexpr` lets the internal header define shared typed constants with no separate definition in a source file.
- `[[nodiscard]]` encourages callers to handle a failing Status before using an output.
- `std::align` adjusts a local pointer and available byte count. The arena commits those values only after establishing that the allocation fits.

## Interview questions

| Question | Answer |
| --- | --- |
| 1. Where do the arena object and its blocks live? | A local arena has automatic storage duration. Its arrays have dynamic storage duration and are owned by the arena. |
| 2. Why use an arena for a MemTable? | Many records share one lifetime. Bulk release amortizes allocation costs and preserves record addresses. |
| 3. When does a small allocation call the heap? | The first time or when the current block cannot fit the payload and any alignment padding. |
| 4. Why keep a dedicated block separate? | A large request cannot consume the active block's remaining space. Subsequent small requests can use that space. |
| 5. What does the arena report as memory usage? | Total reserved array capacities, including dedicated arrays, unused tails, and padding. |
| 6. Why can arena memory usage and RSS differ? | RSS describes resident process pages and includes unrelated memory. Arena capacity describes storage reserved for its arrays. |
| 7. What is the difference between internal and external fragmentation? | Internal fragmentation wastes space inside reserved storage, while external fragmentation splits free space across regions. |
| 8. Why does an aligned request consume more than its payload? | It may need to advance past bytes before the next aligned address. |
| 9. Is aligned storage sufficient to use an atomic member? | No. C++17 still requires construction of the containing object and proper initialization before access or publication. |
| 10. What owns a newly allocated block if vector growth fails? | The local unique pointer owns it and deletes it during unwinding. |
| 11. How does the arena preserve pointers across vector growth? | The vector moves smart pointers. The owned arrays stay at the same addresses. |
| 12. How is a stored type extracted from a trailer? | Decode Fixed64 and mask the low eight bits with `0xff`. |
| 13. Why reject stored sequence zero? | It represents the initial state and is reserved for lookup boundaries rather than persisted updates. |
| 14. Why check `count <= max - committed` first? | It proves the later addition fits and prevents wraparound before the ceiling check. |
| 15. Why compare equal-user trailers numerically? | Little-endian representation encodes significant bytes later. Numeric order puts the sequence and type in their intended order. |
| 16. Why use the maximum type in a lookup boundary? | It prevents skipping a value at the exact requested sequence. |
| 17. Why check the candidate's user key after a seek? | The lower bound may advance to the next user when the requested key has no visible version. |
| 18. Why stop at a visible tombstone? | It is the newest visible version and makes the key absent. An older value cannot override it. |
