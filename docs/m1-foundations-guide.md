# M1.1 technical learning guide

Read the public interfaces in [Slice](../include/lsmkv/slice.h) and [Status](../include/lsmkv/status.h). The private [coding](../src/util/coding.h) and [CRC32C](../src/util/crc32c.h) interfaces show how the engine will interpret and validate bytes.

## Slice and object lifetime

`Slice` is a borrowed pointer and byte count backed by `std::string_view`. It can refer to an entire string, part of a WAL buffer, or bytes owned by an arena. Copying the Slice copies the view. If the buffer is freed, resized in a way that invalidates its address, or reused for a different record, an outstanding Slice can become invalid. Standard C++ cannot infer the lifetime of a raw pointer from its type.

```cpp
std::string backing("a\0b", 3);
lsmkv::Slice view(backing);  // Three bytes, including NUL.
view.remove_prefix(1);     // View of the last two bytes.
std::string saved = view.ToString();  // Its own two-byte copy.
```

Direct construction from a temporary `std::string` is rejected. A caller can still construct an invalid `std::string_view` first and pass it in. `view[i]` requires `i < view.size()` and returns an unsigned byte. That lets `0xff` sort after `0x7f` even on a platform with signed `char`. Bounds assertions help catch programming mistakes in Debug. Parse untrusted input through bounded decoders that check length in every build.

**Cost.** Creating, copying, indexing, and shortening a view take O(1) time and space. Comparison examines up to the common length. `ToString` copies O(n) bytes and needs O(n) storage. An owning string for every view would simplify lifetime management and increase copying in hot paths. `std::span` can model borrowed memory in newer C++, while this project uses C++17.

## Status and error propagation

Status combines a category with an optional owned `std::string` message. A future lookup can use `IsNotFound()` to detect an absent key, while `IsCorruption()` distinguishes data that failed validation. Category methods are independent of message wording.

```cpp
lsmkv::Status absent = lsmkv::Status::NotFound("key was deleted");
if (absent.IsNotFound()) {
  // Handle a regular negative lookup.
}
auto moved = std::move(absent);  // moved owns the diagnostic. absent is OK.
```

RAII handles the owned string. Default construction and message-free statuses allocate no diagnostic. The message-free `ResourceExhausted()` is `noexcept`, so a future DB API can report exhaustion after catching an allocation failure. Constructing detailed messages, copying them, and rendering them can allocate. `message()` borrows from the Status. Retain the Status or copy the message before changing or destroying its owner.

**Cost.** Classification and moves are O(1). Creating, copying, or formatting an m-byte diagnostic takes O(m) time and retains O(m) bytes. Alternatives include numeric error codes with static strings, which are compact but carry little context, and throwing exceptions, which changes control flow for common outcomes such as a missing key.

## Fixed-width encoding and byte order

Endianness defines how the bytes of a multi-byte integer are ordered. The engine fixes disk byte order as little-endian. For example, `0x12345678` becomes `78 56 34 12` in Fixed32. Big-endian would put the most significant byte first. The encoder extracts bytes with `value & 0xff` followed by a right shift. The decoder converts each unsigned byte to the destination type before shifting it left by a multiple of eight. This makes shift width and promotions explicit.

Decoding bytes individually also avoids casting a disk buffer to a potentially misaligned integer pointer. An alternative uses `memcpy` plus explicit host-to-little-endian conversion. That can handle unaligned storage and offer an efficient word load, but requires a byte-order branch or an endian-aware conversion. Fixed32 and Fixed64 take O(1) time and scratch space. The destination string may allocate when growing.

## Varints and bounded parsing

Varints carry seven data bits per byte. Bit 7 indicates whether another byte follows. For 300, the low group is 44 (`0x2c`), marked with continuation to get `0xac`. The next group is 2, so the encoding is `ac 02`. This saves space for common small values. Large values can take five bytes for Varint32 or ten for Varint64. The decoder bounds the iteration count, checks whether a group fits before shifting, and rejects a zero terminal payload on a multi-byte value. For example, `80 00` is a longer representation of zero and is rejected.

```cpp
std::string bytes;
lsmkv::coding::PutVarint32(bytes, 300);
lsmkv::Slice cursor(bytes);
std::uint32_t value = 0;
if (lsmkv::coding::ConsumeVarint32(cursor, value)) {
  // value == 300 and cursor is now empty.
}
```

Bounded length-prefixed fields solve a second problem. A length may fit in 32 bits and still claim more bytes than the actual buffer or permitted limit. The decoder consumes the prefix on a local cursor and publishes the new cursor and borrowed payload only after every check. A false result preserves both arguments. When encoding, bounds checks happen before narrowing, and the prefix and payload are appended after reserving enough destination space.

**Cost.** A varint of k encoded bytes takes O(k) time with a fixed upper bound and constant scratch space. Length-prefixed decode uses O(1) additional space and, after reading the prefix, O(1) work to borrow the payload. Encoding copies O(n) payload bytes. Separate fixed-width lengths would simplify decoding and cost more space for small fields. Accepting noncanonical varints can help interoperability with permissive formats. Here one byte representation per value simplifies validation and test vectors.

## CRC32C and hardware dispatch

CRC32C computes a 32-bit remainder using the Castagnoli polynomial. The implementation processes reflected bits using `0x82f63b78` with all-ones initialization and final XOR. The software implementation folds eight bit steps into one table lookup per byte using a 256-entry `constexpr` table. `Value(Slice("123456789"))` returns `0xe3069283`. A CRC detects accidental changes with a finite collision rate. A malicious writer can recompute it, so it provides no authentication.

```cpp
const auto partial = lsmkv::crc32c::Value(lsmkv::Slice("1234"));
const auto full = lsmkv::crc32c::Extend(partial, lsmkv::Slice("56789"));
// full == 0xe3069283
const auto stored = lsmkv::crc32c::Mask(full);
// Unmask(stored) == full
```

`Extend` undoes finalization to resume from the previous register state. The mask rotates and adds a constant, which makes the stored CRC a different representation for nested CRC use. It is reversible and adds no error-detection bits.

The first production call selects a backend through a thread-safe function-local static. Linux ARM64 checks the kernel's `HWCAP_CRC32`, macOS queries CPU features, and x86 checks SSE4.2 support. Per-function ISA attributes keep the intrinsics contained. The word loops load with `memcpy` to avoid misalignment and aliasing assumptions. Byte operations handle leftovers. Software remains available regardless of the feature result and is independently exercised in tests.

**Cost.** Both backends process n bytes in O(n) time and use O(1) working memory. The compile-time table occupies 1 KiB. A simple bit-at-a-time algorithm uses less table storage and does more work per byte. Wider or multiple folding streams are possible optimizations and would add complexity. This phase makes no measured performance claim.

## Where the pieces will be used

| Component | Planned use |
| --- | --- |
| WAL | Fixed integers and varints encode headers and batches, bounded Slice parsing checks the envelope, and CRC32C verifies the type and payload. I/O and malformed records map to different Status categories. |
| Internal keys | The fixed little-endian trailer packs the sequence and type. A comparator parses that trailer and compares user-key bytes, then sequence numbers. Bytewise sorting of the packed trailer alone would give the wrong numeric order. |
| MemTable | A future arena owns bytes. Slice refers to entries while a pin keeps the arena alive. Bounded varints frame stored key and value lengths. |
| SSTables | Slice borrows block data, varints frame prefix-compressed entries, fixed integers index restart offsets, and CRC32C checks block payloads. |

## C++17 details in this phase

- `std::string_view` stores a length even if the data contains NUL. Constructing it from only a C-string pointer first scans for NUL.
- Deleted overloads participate in overload resolution. A temporary owning string selects the deleted overload, so that common lifetime bug is caught at compile time.
- `constexpr` lets the compiler build the CRC table from the polynomial with no runtime table initialization. An ordinary function-local static, such as the selected backend, instead initializes at runtime at most once with synchronization.
- The numeric encoding templates use one checked implementation for both integer widths. `std::numeric_limits<UInt>::digits` is the number of value bits, so a shift never reaches the full width.
- Nested namespace declarations such as `namespace lsmkv::coding` and structured bindings such as `[value, encoding]` are C++17 features. Structured bindings let tests name the fields of a test case directly.
- `std::exchange` in the Status move operations returns the old category while replacing it with OK. Self-move checks preserve the object before any move occurs.

## Interview questions

| Question | Concise answer |
| --- | --- |
| 1. When can a copied Slice dangle? | As soon as the referenced storage is destroyed or an operation invalidates its address. Copying the view does not affect storage lifetime. |
| 2. How does binary Slice construction differ from C-string construction? | The sized constructor preserves all bytes including NUL. The C-string constructor scans to the first NUL. |
| 3. Why return an unsigned byte from indexing? | It preserves the range 0–255 and avoids sign extension of high-bit bytes during shifts and comparisons. |
| 4. Why distinguish NotFound and Corruption? | NotFound is a valid negative result. Corruption means data failed validation and should be surfaced to the caller. |
| 5. What can allocation-free error reporting do after an allocation failure? | Return a message-free ResourceExhausted without allocating a diagnostic. Formatting it later can still allocate. |
| 6. What does moving a Status guarantee? | It transfers the owned diagnostic and category and sets the source to OK. The implemented self-move leaves the Status unchanged. |
| 7. What bytes encode Fixed32(0x12345678)? | `78 56 34 12`. The least significant byte goes first regardless of host endianness. |
| 8. How can an unaligned load become undefined behavior? | A cast to an integer pointer may violate that type's alignment or aliasing rules. Per-byte operations and `memcpy` avoid that requirement. |
| 9. Why does 300 encode as `ac 02`? | Its low seven bits are `0x2c` and its next group is 2. Set the first byte's continuation bit to get `0xac`. |
| 10. Why must the final payload of a five-byte Varint32 be at most `0x0f`? | The first four groups cover 28 bits, leaving four bits in a 32-bit value. Validate before shifting the final group. |
| 11. Why keep the input cursor unchanged on decode failure? | Recovery and nested parsers retain the original field boundary and can report the failure without treating a partially parsed value as committed. |
| 12. What happens if a full EOF record fails CRC? | The planned recovery contract reports corruption. It cannot infer a torn append from the checksum failure alone. |
| 13. Why check the CPU feature before calling an intrinsic? | A binary can compile the instruction successfully and still fault on a CPU that lacks it. Guarded dispatch keeps the baseline binary usable. |
| 14. Is CRC32C sufficient for tamper resistance? | No. Its linear checksum is designed for accidental corruption, and an adversary who can change the data can recompute it. |
| 15. When can a batch become visible in the future DB? | After all entries have been inserted and a release store publishes the final sequence. An acquiring reader filters out entries newer than its captured sequence. |
