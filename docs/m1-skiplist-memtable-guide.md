# M1.3 learning guide

This phase builds an ordered in-memory index for immutable records. The walkthrough follows the private library code and its tests. [Skip list](../src/memtable/skiplist.h) · [MemTable](../src/memtable/memtable.cc)

## Ordered search and random heights

A skip list keeps every record at level zero, in sorted order. Higher levels contain progressively smaller subsets. At each level, a search follows links while the next key sorts before the target. When the next key is too large or missing, it drops a level. The first qualifying level-zero successor is the **lower bound**, including an exact match. The last skipped node is the **strict predecessor**.

In `SkipListHeightGenerator::Next`, one MT19937 word feeds `FromBits`. The code consumes two bits per potential promotion. The test `(bits & 3U) == 0` promotes for one of four values, and the height stops at 12. A fixed seed reproduces heights. This is a probabilistic index even though the test uses a deterministic sequence. Missing shortcuts affect work. They do not change ordering.

In `SkipList::Find`, the writer can also record the last node reached at each level for insertion. Readers need only the final pair of predecessor and successor. The function returns the exact successor it compared at the bottom level. Reloading the same link after the comparison could return a newly inserted key below the target.

The expected comparisons are roughly logarithmic for sizes that fit comfortably within the level cap. The worst case is linear, and at very large sizes the fixed height permits more top-level scanning. A balanced tree gives a deterministic logarithmic bound but balances through rotations or structural updates. A hash table is good for expected constant-time exact lookups, but it has no sorted traversal or lower bound. This implementation trades spare links and a probabilistic bound for simple insert-only publication and ordered traversal.

The tests check ascending, descending, and shuffled insertions against `std::set`, including exact hits, misses, lower bounds, predecessors, and traversal. The height test forces the minimum and cap with bit patterns and checks a broad geometric distribution on a fixed seed.

## Walkthrough 1. Constructing a node

`SkipList::Insert` uses this construction from the repository:

```cpp
auto* node = ::new (arena_.AllocateAligned(sizeof(Node))) Node(key, record);
```

`sizeof(Node)` covers two Slice views and a real array of 12 `std::atomic<Node*>` objects. The constructor calls `std::atomic_init` on each link. In C++17, having allocated enough bytes does not extend a declared array's bounds. The fixed layout avoids trailing-storage pointer arithmetic. The arena aligns the whole node, and `std::array` gives each link the correct element alignment. The node is trivially destructible, so its storage can be released in bulk. The key and record must remain immutable and live for the full reader lifetime.

A variable-height tower could save about 85 bytes of link space per node on the measured layout, but each trailing atomic would need a separately justified construction and address calculation. In this implementation, all 12 links cost 96 bytes even though the expected tower uses about 1.33 links.

## Walkthrough 2. Top-down search and insertion

Each read begins from the inline sentinel at `ActiveHeight() - 1`. The sentinel supplies a valid link array and is never used as a comparison key. `Find` repeatedly calls `NextAt` and compares each candidate's key. At a gap it descends from the same predecessor. At level zero it returns the candidate it just tested, or null.

The writer records predecessors, rejects a duplicate, draws a height, allocates and constructs a node, and sets its successor links. Newly reached levels use the sentinel as predecessor. The new node is then linked from level zero upward. A failed allocation cannot publish part of a node. Removing nodes would change the rules: readers might hold a pointer even after another thread unlinks it.

## Walkthrough 3. Atomic publication

The relevant publication statement in `Insert` is:

```cpp
predecessors[level]->next_[level].store(node, std::memory_order_release);
```

The actual traversal load in `Node::NextAt` is:

```cpp
return next_[level].load(std::memory_order_acquire);
```

Atomic variables give race-free access to the links. Ordinary key bytes still need a happens-before relationship. A release store publishes the completed initialization. An acquire load observing the pointer synchronizes with that release, so the reader can use the key and record. The release store at level zero is the insertion's **linearization point**, the moment at which the record joins the ordered bottom chain. Higher links are shortcuts that can appear later. A relaxed load of the active height is safe because all sentinel links were initialized before the list was published, and lower levels remain usable. Relaxed stores to the new node's private links are safe before its incoming release link. Using relaxed loads everywhere would lose the initialization guarantee.

A data race involves conflicting concurrent accesses to a memory location, at least one write, without atomicity or the required happens-before order. Atomics alone do not protect the memory a pointer addresses after destruction. The caller publishes the list safely and waits for readers and borrowed views to finish before releasing the arena. No reclamation occurs during traversal. Hazard pointers or epochs can support reclamation with active readers at the cost of extra protocols. This phase needs neither. Traversal uses no reader mutex and can be lock-free when its atomics and comparator are lock-free. Allocation and writer serialization make the full update path a different guarantee. A live bottom-level walk gives increasing keys and can miss concurrent inserts. [C++17 memory ordering](https://timsong-cpp.github.io/cppwp/n4659/atomics.order)

## Walkthrough 4. MemTable Add

`MemTable::Add` checks the value policy and uses `InternalKey::Assign` to validate and encode the supplied sequence and type. It rejects an exact internal-key duplicate. `EncodeMemTableRecord` stages the specified key and value length prefixes. Add then starts a char array in the arena with placement array new, copies the staged bytes, and decodes the bounded record once before insertion. The node receives the validated internal-key subspan for comparison and the full record span for later value access. The key is never reparsed merely to find its boundaries during a comparison.

Returning allocation failure as ResourceExhausted keeps a failed write distinct from an ordinary miss. If a record has been allocated and node allocation fails, the unused record remains in its arena block until destruction. Staging keeps the bounds checks simple and uses transient scratch memory for large values. A later batch protocol must prepare record and node memory before its durable WAL append, then publish without allocation. Today's single-record API leaves that split for a later phase. The codec tests use actual byte vectors, truncated prefixes, bad types and sequences, noncanonical encodings, and the value limit.

## Walkthrough 5. Versioned lookup

`MemTable::Get` calls `InternalKey::AssignForLookup` with the requested read sequence and uses `entries_.LowerBound(seek.Encode())`. Internal keys order each user's versions newest first. The synthetic search key sorts before both types at the same sequence, so the first match is eligible. The result from a neighboring user is a miss even if its internal key is the first key after the boundary.

A matching value returns a borrowed Slice. It can be empty and still carry the value outcome. A matching deletion returns a tombstone. A miss means the caller may search an older source. Treating a tombstone like a miss would resurrect an older value. Already linked records newer than the supplied sequence are skipped. The caller supplies and captures that sequence. Get may allocate while constructing the seek key, even though skip-list traversal itself performs no allocation.

For the tested sequence of v1 at 1, v2 at 2, deletion at 3, and reinsertion at 5, lookups return miss at 0, v1 at 1, v2 at 2, tombstone at 3 and 4, and v5 from 5 onward.

## Differential tests and ThreadSanitizer

Differential testing compares one implementation with a structurally different model. The skip-list tests use `std::set`. The MemTable tests use a map of user keys to sequence-ordered history and select the largest sequence at or below the requested value. Shared production comparison code would weaken the model by letting a common mistake agree with itself.

The concurrent tests coordinate startup and progress without sleeps. The writer inserts while four readers search or traverse. In MemTable tests the writer releases a test-only committed watermark after Add. Readers acquire it, compare the corresponding historical result against immutable precomputed histories, and keep the table alive until every worker joins. Checkpoints guarantee fresh observations during the write sequence. They also preserve legitimate differences between live traversals.

ThreadSanitizer detects conflicting unsynchronized accesses in executions it observes. It does not prove every interleaving is correct, that an algorithm is linearizable, or that teardown is safe under an API violation. Tests still need the independent model and the publication and lifetime argument.

## Interview questions

| Question | Answer |
| --- | --- |
| 1. What does level zero contain? | Every node, ordered by the comparator. |
| 2. Why do upper levels make search faster? | They skip runs of lower-level nodes while remaining ordered. |
| 3. How is one-quarter promotion generated? | Each successive zero two-bit group promotes. There are four possible groups. |
| 4. Why is a seed useful in tests? | It reproduces node heights and helps isolate ordering and performance regressions. |
| 5. Is skip-list search always logarithmic? | No. The worst case is linear, and a fixed height can increase scans at the highest level. |
| 6. What does lower bound return? | The first key that compares greater than or equal to the target. |
| 7. Why can a hash table be unsuitable here? | It does not directly support sorted walks or lower-bound search. |
| 8. What is the benefit of a balanced tree? | It provides a deterministic logarithmic path bound, with more complex structural maintenance. |
| 9. Why use a real fixed atomic array? | Its elements have valid C++17 lifetimes and bounds, with no trailing-storage assumptions. |
| 10. Why initialize atomics before linking the node? | Readers can use every forward link immediately after acquiring a published pointer. |
| 11. What is this insertion's linearization point? | The release store that adds the node to level zero. |
| 12. Why must level zero go first? | Upper links can expose the node to readers, so the base chain must already include it. |
| 13. What does an acquiring link load establish? | When it observes a release publication, prior initialization happens before the reader uses the node. |
| 14. Why can the active height be relaxed? | It selects a starting shortcut. Even an older value leaves the ordered bottom chain available. |
| 15. Why return the already compared successor? | Reloading can observe a racing insert that sorts below the target. |
| 16. Is a live walk a snapshot? | No. It is ordered and can omit entries inserted during traversal. |
| 17. Why are arena lifetime pins necessary? | Atomics on links do not make a dangling node or value address usable. |
| 18. Can a value be empty and present? | Yes. The lookup kind carries presence independently of the bytes. |
| 19. Why is a tombstone distinct from a miss? | A visible deletion must end the search across older sources. |
| 20. How are future versions filtered? | Build an internal seek key at the requested sequence and use descending version order. |
| 21. What makes the differential model independent? | It uses original user keys and sequence-ordered histories without the production comparator or traversal. |
| 22. What does a clean TSan run establish? | It found no data race under those instrumented executions. The memory-model argument remains necessary. |
