# Container benchmark baseline

Run `uv run python benchmarks/containers.py` in each build. By default the benchmark uses 100, 1,000, 10,000, and 100,000 objects, 100 calls per round, and the fastest of five rounds. Pass `--size` repeatedly to select sizes. Peak allocations are measured separately with `tracemalloc` during one call. Shallow storage is measured with `sys.getsizeof()` on populated containers and includes their owned table allocations. Shared keys, values, and allocator overhead beyond `getsizeof()` are excluded.

The current iteration workloads exhaust an iterator with `deque(iterator, maxlen=0)`. The historical iteration figures below include collecting the elements into a list and should be compared only with measurements using that same workload.

The README timings use CPython 3.15.2 under WSL2 with one pinned logical CPU, 30 calls per round, and the fastest of five rounds. The original rows used GCC 12.2.0. The IdentitySet member-iteration row, the OrderedDict rows, and the IdentityDict item-iteration row were remeasured with GCC 15.2.0 (`-O2 -Werror`) on an AMD Ryzen 7 8840HX.

## Proxy vectorcall

Compared `4e197f2` with constructor and method forwarding through vectorcall. Both extensions used GCC 15.2.0 with `-O2 -Werror` in the same CPython 3.15.2 process on WSL2, pinned to logical CPU 0. The two runs used hash seeds 0 and 37. Each value is the median of 11 rounds with 250,000 calls per round, interleaving the variants in randomized order. Construction wraps a prebuilt three-element list or set. Method calls use a prebuilt proxy over the same source.

| Workload | Before | After |
| --- | ---: | ---: |
| `SequenceProxy` positional constructor | 38.1 / 37.9 ns | 29.0 / 28.8 ns |
| `SequenceProxy` keyword constructor | 59.1 / 61.6 ns | 36.5 / 36.9 ns |
| `SetProxy` positional constructor | 37.0 / 36.4 ns | 27.5 / 27.3 ns |
| `SetProxy` keyword constructor | 58.0 / 57.2 ns | 34.7 / 34.9 ns |
| `SequenceProxy.count(2)` | 93.2 / 92.6 ns | 34.2 / 34.0 ns |
| `SequenceProxy.index(2, 0, 3)` | 75.2 / 75.0 ns | 36.2 / 36.6 ns |
| `SetProxy.isdisjoint({4})`, prebuilt operand | 90.4 / 90.8 ns | 30.6 / 30.2 ns |

Constructor calls receive the argument array directly. Forwarding uses interned method names and can skip allocating a bound method. The measurements capture call overhead on small containers.

## Item tuple reuse

Compared the tuple-recycling build with `d86a361` on CPython 3.15.2 under WSL2. Both extensions used GCC 15.2.0 with `-O2 -Werror`. The variants ran in randomized order in the same process, pinned to logical CPU 0. Each value is the median of 11 rounds with 60 calls per round. The two runs used hash seeds 0 and 37. Both used the same prebuilt object keys and integer values within each run.

| Workload at 10,000 entries | Standard library | Before | After |
| --- | ---: | ---: | ---: |
| `IdentityDict` items, exhaust | 44.8 / 46.7 µs | 108.3 / 119.6 µs | 41.1 / 41.3 µs |
| `IdentityDict` items, reverse exhaust | 60.7 / 57.7 µs | 109.1 / 110.6 µs | 41.1 / 41.8 µs |
| `IdentityDict` items, collect in a list | 156.7 / 152.0 µs | 177.1 / 170.6 µs | 150.8 / 142.4 µs |
| `OrderedDict` items, exhaust | 139.2 / 126.6 µs | 152.8 / 232.9 µs | 91.8 / 80.2 µs |
| `OrderedDict` items, reverse exhaust | 141.6 / 126.3 µs | 154.0 / 238.5 µs | 89.0 / 81.4 µs |
| `OrderedDict` items, collect in a list | 262.7 / 244.5 µs | 228.8 / 227.7 µs | 214.0 / 200.0 µs |

Exhaustion uses `deque(iterator, maxlen=0)`, so the iterator can reuse its result tuple. A list keeps the results alive. In that case the new path builds each pair from the references already owned by the iterator step. Both workloads also improved at 1,000 and 100,000 entries. The old OrderedDict exhaustion timings varied across the two runs, so the table gives both measurements.

## OrderedDict packed mutation state

Compared `11a8b01`, `bb0af9f` (move argument parsing), and `d86a361` (packed mutation state and key renaming). All three extensions used GCC 15.2.0 with `-O2 -Werror` and ran in the same CPython 3.15.2 process on WSL2, pinned to logical CPU 0. Each column shows the medians of two runs with hash seeds 0 and 37. Each run interleaved the variants in randomized order over 11 rounds. Iteration exhausts the iterator with `deque(..., maxlen=0)`. Timed move batches make 130,000 round trips between the front and back, or 200,000 calls with the key already at the back.

| Workload at 10,000 entries | `collections.OrderedDict` | `11a8b01` | `bb0af9f` | `d86a361` |
| --- | ---: | ---: | ---: | ---: |
| Move to front and back | 87.1 / 97.2 ns | 115.1 / 119.3 ns | 84.5 / 85.9 ns | 84.5 / 90.3 ns |
| Move already-last key to the end | 26.9 / 29.1 ns | 40.4 / 46.3 ns | 29.2 / 27.1 ns | 27.6 / 29.1 ns |
| Iterate keys | 84.6 / 81.0 µs | 26.7 / 25.5 µs | 23.7 / 24.2 µs | 24.0 / 23.7 µs |
| Iterate items | 148.8 / 135.7 µs | 164.6 / 159.5 µs | 170.7 / 154.8 µs | 175.9 / 155.7 µs |
| Shallow storage | 746,128 B | 746,136 B | 746,136 B | 746,128 B |

The faster move argument parsing held up after packing the state. Changes between the final two revisions were small at 10,000 entries and varied between runs. At 100,000 entries, item iteration was 12% slower than `bb0af9f` in the first run and 2% faster in the second, with overlapping round ranges. These measurements compare revisions and do not isolate the cost of a single increment or mask. The final revision also saved eight bytes at 1,000 and 100,000 entries, matching the standard library's shallow size at all three tested sizes.

On `d86a361`, renaming one string key back and forth took 132 / 128 ns at 1,000 entries, 140 / 151 ns at 10,000, and 183 / 174 ns at 100,000. These times include both calls and any backing-table rebuilds over each batch of 100,000 round trips.

## Set iteration and ordered movement

The paired measurements loaded the baseline extensions from `11a8b01` and the revised extensions in one CPython 3.15.2 process under WSL2. Both extensions were compiled with GCC 15.2.0 (`-O2 -Werror`). Each workload alternated the built-in and extension variants in randomized order on logical CPU 0. The figures below are medians of nine rounds at 10,000 entries. Rounds exhaust 60 set iterators or call the move workload 100,000 times (120,000 for endpoint controls). Each set variant begins with the same members. The sparse case removes every other member from a populated set before timing.

### IdentitySet iteration

| Members or layout | `set`, seed 0 | `IdentitySet`, seed 0 | `set`, seed 37 | `IdentitySet`, seed 37 |
| --- | ---: | ---: | ---: | ---: |
| Distinct `object()` | 32.0 µs | 31.0 µs | 29.2 µs | 30.8 µs |
| Half removed, `object()` | 23.8 µs | 23.0 µs | 23.6 µs | 23.0 µs |
| Integers | 30.4 µs | 30.3 µs | 30.4 µs | 30.1 µs |
| Strings | 40.3 µs | 30.9 µs | 40.5 µs | 30.5 µs |
| One-element tuples | 34.5 µs | 31.0 µs | 34.4 µs | 31.2 µs |

Both iterators visit table slots, skipping empty and deleted entries, and take a new reference to each member. They do no hashing or key comparison during iteration. The `object()` inputs produced the same iteration order in both containers and the same table capacity. The remaining spread in that case is therefore outside hash computation and the order of object accesses. Different key types change the placement of entries during construction. Strings and tuples showed a larger cost for the native table in this test, especially at 100,000 entries. The measurements do not isolate the contributions of branch prediction and cache misses.

Three local iterator variants were tested. Rewriting the loop to skip empty slots first made GCC 15.2 reload the key and compare the loop bound again on each hit. With 100,000 objects it took about 304 µs versus 277 µs for the existing scan. Adding a separate loop for tables with no deletions took about 300 µs versus 279 µs in a second paired run. Moving exhaustion and mutation-error code out of the hot function changed 1,000-object timings more than 10,000-object timings and gave no consistent win across the other inputs. The production iterator and table layout are unchanged.

### OrderedDict movement

| Workload | `collections.OrderedDict` | collex before | collex revised |
| --- | ---: | ---: | ---: |
| Move twice, `last=False` then default | 75.2 ns | 101.4 ns | 73.3 ns |
| Move twice, positional `False` then default | 67.4 ns | 93.3 ns | 67.9 ns |
| Already at the end, positional key | 27.1 ns | 40.1 ns | 27.7 ns |
| Already at the end, `last=True` | 37.9 ns | 54.3 ns | 35.4 ns |
| Already at the end, `key=key` | 36.5 ns | 47.8 ns | 47.8 ns |

The move workload alternates the same key between the front and back. In the endpoint controls the key is already last, so the implementation returns without hashing or relinking. The old gap remains even on those controls. CPython uses Argument Clinic's specialized argument unpacking, while collex previously always used the general format-string parser. The revised wrapper directly handles one or two positional arguments and a positional key with the single `last` keyword. Other forms still use the general parser, as the `key=key` control shows. Lookup, mutation guards and relinking stay on the same path.

## Identity container construction from sequences

Use `--identity-construct` for prebuilt lists, inputs with repeated references, and iterators over the same objects. The comparison with `cbf2f78` used CPython 3.15.2 and GCC 12.2.0 (`-O2 -Werror`) under WSL2. Both versions ran in one process on a pinned logical CPU. Each value below is the median of nine rounds with 35 constructions and disposals per round.

| Workload with 10,000 input elements | Standard library | Before | After |
| --- | ---: | ---: | ---: |
| `IdentityDict` from a list of pairs | 138.6 µs | 173.6 µs | 145.7 µs |
| `IdentityDict` from pairs with 100 distinct keys | 94.5 µs | 81.7 µs | 54.8 µs |
| `IdentityDict` from an iterator of pairs | 139.8 µs | 177.5 µs | 178.2 µs |
| `IdentitySet` from a list | 90.4 µs | 105.4 µs | 73.0 µs |
| `IdentitySet` from a list with 100 distinct members | 48.1 µs | 61.9 µs | 34.7 µs |
| `IdentitySet` from an iterator | 75.8 µs | 109.2 µs | 106.1 µs |

Exact list and tuple inputs use indexed reads. The optimization retains incremental table growth, so repeated references do not require reserving space for the full input length. At 100,000 distinct pairs, `IdentityDict` moved from 2.93 to 2.97 ms. At the same size, `IdentitySet` from a list improved from 1.78 to 1.30 ms.

## OrderedDict mirrored node index

Compared the independent node table at `18a074c` with the mirrored index on CPython 3.15.2 under WSL2, using GCC 12.2.0 (`-O2 -Werror`) and one pinned logical CPU. Each timing is the median of nine alternating rounds with the same prebuilt object keys.

| Workload at 10,000 entries | Standard library | Independent index | Mirrored index |
| --- | ---: | ---: | ---: |
| Shallow storage | 746,128 B | 877,216 B | 746,136 B |
| Construct and discard | 515 µs | 387 µs | 393 µs |
| Move a key to the front and back | 80 ns | 105 ns | 108 ns |
| Insert and delete a temporary key | 83 ns | 78 ns | 88 ns |

The mirrored index reports the currently allocated array. If the last insertion resized the backing dictionary, the array can still have its old capacity until the next node lookup. At 1,000 and 100,000 entries in this run, the mirrored index was within eight bytes of the standard library.

## IdentityDict construction from pairs

Compared the `cb6401b` baseline with direct insertion for exact receivers, empty-slot probing during index rebuilds, and reuse of the entry index returned by lookup. CPython 3.15.2, GCC 12.2.0 (`-O2 -Werror`), WSL2, and one pinned logical CPU. The same process alternated between binaries using 10,000 prebuilt, shuffled pairs. Each value is the median of eleven rounds of 50 constructions followed by disposal.

| Key type | `dict` | Baseline | Optimized with repeated index read | Optimized |
| --- | ---: | ---: | ---: | ---: |
| `object()` | 291 µs | 320 µs | 288 µs | 280 µs |
| `int` | 256 µs | 340 µs | 336 µs | 297 µs |
| `str` | 289 µs | 349 µs | 320 µs | 305 µs |

The last two builds differ only in whether insertion rereads the entry index. Their timing ranges overlapped, so the median differences do not establish a consistent speedup from that change alone.

## OrderedDict merge from exact pairs

Compared `116fd36` and `9f00acd` with CPython 3.15.2, GCC 15.2.0 with `-O2 -Werror`, and one pinned logical CPU under Linux x86-64 WSL2. Address randomization was disabled. Run `uv run python benchmarks/containers.py --ordered-merge --number 100 --rounds 5`. Construction starts with a prebuilt list of two-element tuples or exact dict. Update replaces values in an already populated OrderedDict using the same source. Four paired runs alternate which build goes first. Each sample is the fastest of five rounds of 100 calls.

| Entries | Workload | Before, four samples (ns) | After, four samples (ns) | Median (ns) | Peak bytes |
| ---: | --- | --- | --- | ---: | ---: |
| 100 | Construct from tuples | 4,977 / 4,897 / 5,077 / 5,164 | 3,214 / 3,233 / 3,208 / 3,225 | 5,027.0 to 3,219.5 | 11,859 |
| 100 | Construct from dict | 6,288 / 5,998 / 6,011 / 6,206 | 4,182 / 4,178 / 4,223 / 4,151 | 6,108.5 to 4,180.0 | 12,568 |
| 100 | Update from tuples | 3,464 / 3,315 / 3,458 / 3,312 | 1,529 / 1,583 / 1,459 / 1,597 | 3,386.5 to 1,556.0 | 91 |
| 100 | Update from dict | 4,119 / 4,198 / 4,249 / 4,289 | 2,506 / 2,464 / 2,414 / 2,511 | 4,223.5 to 2,485.0 | 800 |
| 1,000 | Construct from tuples | 48,606 / 47,287 / 47,677 / 49,560 | 28,712 / 29,378 / 29,616 / 29,663 | 48,141.5 to 29,497.0 | 93,811 |
| 1,000 | Construct from dict | 60,380 / 61,057 / 60,736 / 59,462 | 40,645 / 41,027 / 41,230 / 41,423 | 60,558.0 to 41,128.5 | 101,720 |
| 1,000 | Update from tuples | 32,762 / 35,642 / 33,171 / 32,378 | 14,158 / 14,486 / 14,372 / 14,747 | 32,966.5 to 14,429.0 | 91 |
| 1,000 | Update from dict | 45,390 / 44,760 / 44,512 / 44,675 | 25,427 / 25,706 / 26,813 / 26,014 | 44,717.5 to 25,860.0 | 8,000 |
| 10,000 | Construct from tuples | 717,722 / 719,044 / 737,797 / 737,290 | 537,140 / 563,985 / 527,174 / 529,945 | 728,167.0 to 533,542.5 | 950,523 |
| 10,000 | Construct from dict | 685,581 / 652,563 / 665,600 / 648,897 | 468,852 / 497,353 / 475,170 / 479,583 | 659,081.5 to 477,376.5 | 1,542,432 |
| 10,000 | Update from tuples | 334,192 / 344,831 / 332,656 / 335,955 | 160,849 / 172,747 / 153,551 / 158,824 | 335,073.5 to 159,836.5 | 91 |
| 10,000 | Update from dict | 505,394 / 507,445 / 492,896 / 500,616 | 323,448 / 327,299 / 314,136 / 318,607 | 503,005.0 to 321,027.5 | 592,000 |

All four workloads had lower median times at each tested size. Traced peaks matched in these runs. Exact dict inputs still take an items snapshot. The fast path consumes its two-element tuples directly while continuing to dispatch the receiver's setter.

## OrderedDict deletion misses, relative insertion, and popitem

Compared `07b3bb2` and `a5f0894` on the same CPython 3.15.2 interpreter, GCC 15.2.0 with `-O2 -Werror`, and one pinned logical CPU under Linux x86-64 WSL2. The standard suite ran three alternating pairs using `--ordered-mutations --size 100 --size 1000 --number 100 --rounds 7` with address randomization disabled. At 100 background keys, deletion misses went from 181 to 152 ns for a distinct target hash and from 957 to 556 ns when eight keys shared its hash. The 1,000-key batches varied more across processes.

The table reports a follow-up with both binaries in one process and identical keys, anchor, and insertion order. Each round used 16 prepared receivers and timed only the requested operation or pair. Values are medians of seven alternating pairs, taking each run's best of eleven rounds, in ns/call.

| Operation | Target hash | 100 background keys | 1,000 background keys |
| --- | --- | ---: | ---: |
| Deletion miss | Distinct | 180 to 159 | 323 to 242 |
| Deletion miss | Colliding | 1,246 to 775 | 1,566 to 961 |
| Append | Distinct | 86 to 86 | 147 to 150 |
| Append | Colliding | 995 to 999 | 1,234 to 1,223 |
| Relative insert and delete | Distinct | 157 to 155 | 259 to 267 |
| Relative insert and delete | Colliding | 2,078 to 2,068 | 2,501 to 2,467 |
| Move before | Distinct | 88 to 88 | 177 to 161 |
| Move before | Colliding | 539 to 537 | 696 to 725 |
| `popitem()` | Distinct | 91 to 97 | 175 to 193 |
| `popitem()` | Colliding | 894 to 897 | 1,152 to 1,215 |

A missing deletion in a populated mapping hashes the query once, down from twice. The short-circuit also removes the backing dict probe. Relative insertion registers the node at its final position in one link operation. Its measured timings overlapped with the baseline. The follow-up measured a higher median for distinct-key `popitem()`, which now allocates the return tuple before mutation. Traced peak allocation and shallow receiver storage matched in the measured workloads.

## OrderedDict deletion and setdefault

Compared `c8001fc` and `944f8ab` on the same CPython 3.15.2 interpreter, GCC 15.2.0 with `-O2 -Werror`, and one pinned logical CPU under Linux x86-64 WSL2. Address randomization was disabled. Run `uv run python benchmarks/containers.py --ordered-mutations --size 100 --size 1000 --size 10000 --number 80 --rounds 5`. Each invocation operates on a separate prebuilt receiver. Eight additional keys have distinct hashes or share the target's hash. Except for `popitem()`, successful lookups use a query that equals the stored key but is a separate object. The table gives the median of each revision's three fastest rounds in ns/call. The paired runs alternated which build ran first.

| Operation | Target key | 100 background keys | 1,000 background keys | 10,000 background keys |
| --- | --- | ---: | ---: | ---: |
| `del` | distinct | 204 → 214 | 456 → 363 | 899 → 1,510 |
| `del` | colliding | 950 → 945 | 1,671 → 2,100 | 7,038 → 7,672 |
| `pop()` | distinct | 216 → 224 | 423 → 388 | 883 → 1,443 |
| `pop()` | colliding | 976 → 970 | 2,703 → 2,546 | 6,874 → 6,796 |
| `popitem()` | distinct | 124 → 94 | 274 → 229 | 784 → 1,149 |
| `popitem()` | colliding | 889 → 820 | 1,819 → 1,813 | 7,264 → 4,255 |
| `setdefault()` hit | distinct | 144 → 145 | 236 → 255 | 317 → 802 |
| `setdefault()` hit | colliding | 520 → 525 | 1,363 → 1,243 | 3,500 → 3,409 |
| `setdefault()` miss | distinct | 127 → 111 | 278 → 222 | 660 → 950 |
| `setdefault()` miss | colliding | 1,246 → 1,179 | 2,719 → 2,633 | 7,160 → 6,667 |

The larger batches showed substantial timing variation, including on ordinary deletion. A follow-up loaded both binaries in one interpreter, used the same key objects for both builds, and reduced each batch to 16 receivers. With 10,000 background keys, the median of seven paired runs for `popitem()` was 867 to 768 ns with a distinct target hash and 3,276 to 2,614 ns with collisions. For `setdefault()` miss the same medians were 725 to 664 ns and 4,097 to 3,641 ns. `setdefault()` hit measured 673 to 753 ns for the distinct target and 2,331 to 2,217 ns with collisions. Ordinary `del` and `pop()` retain the public `PyDict_Pop` path and their measurements varied across runs and sizes.

Initial and final shallow storage and peak allocations matched in all measured workloads. The only measured allocation was the 32 B node on a `setdefault()` miss.

The hash-call counts below use CPython 3.15.2 and the same shape as the timing benchmark. They also held for colliding keys.

| Operation | Standard-library OrderedDict | collex before | collex after |
| --- | ---: | ---: | ---: |
| `del` | 1 | 2 | 2 |
| `pop()` | 1 | 2 | 2 |
| `popitem()` | 0 | 1 | 0 |
| `setdefault()` hit | 1 | 1 | 1 |
| `setdefault()` miss | 2 | 2 | 1 |

The old `popitem()` searched the node index and then the backing dict before locating the index slot for removal. The new path starts from the live node and probes the backing dict twice, retaining the value before deletion. The pointer-only search for the index slot to remove still runs. With eight colliding keys and 100 background keys, both versions made 16 equality calls in the fixture. The callbacks now come from the backing dict twice, so their order depends on its probe path. Ordinary `pop()` and `del` keep the query-key lookup and made 18 equality calls each in that fixture.

## IdentitySet toggle and shared scans

Compared `d7506dd` and `d721984` on Linux x86-64 under WSL2 with the same CPython 3.15.2 interpreter, GCC 15.2.0, `CFLAGS="-O2 -Werror"`, one pinned logical CPU, and address randomization disabled. The table reports nanoseconds per call, taking the median of three paired runs that alternated which build ran first. Each run used the quickest of five rounds of 30 calls.

Each in-place XOR call starts with a separately prepared receiver and a shared native right operand. Construction, restoration, and deallocation are outside the timed loop. Miss-only workloads use either all N absent keys or about N/16 absent keys. The latter needed no growth at the tested sizes. The dummy workload starts with N keys, removes half during setup, then toggles those identities back in. The reserve workload starts from an empty receiver and exercises the existing upfront reserve.

| Workload | 100 keys | 1,000 keys | 10,000 keys | 100,000 keys |
| --- | ---: | ---: | ---: | ---: |
| All hits, set | 604 → 519 | 4,630 → 3,889 | 61,293 → 51,385 | 489,230 → 435,320 |
| All hits, keys view | 452 → 373 | 4,089 → 3,473 | 51,353 → 42,132 | 447,091 → 387,115 |
| All misses, N keys, set | 772 → 602 | 38,408 → 26,079 | 511,254 → 359,046 | 3,263,134 → 2,738,302 |
| All misses, N keys, keys view | 656 → 436 | 37,947 → 25,007 | 468,418 → 348,912 | 4,087,903 → 3,490,182 |
| All misses, about N/16 keys, set | 59 → 47 | 422 → 1,309 | 6,792 → 5,241 | 72,385 → 64,572 |
| All misses, about N/16 keys, keys view | 60 → 47 | 406 → 1,346 | 6,208 → 4,973 | 63,188 → 53,391 |
| Half overlap, set | 704 → 574 | 27,416 → 13,234 | 198,775 → 120,450 | 845,201 → 704,762 |
| Half overlap, keys view | 538 → 411 | 26,508 → 12,452 | 162,686 → 105,463 | 811,175 → 650,769 |
| Reinsert deleted keys, set | 1,133 → 582 | 14,362 → 7,927 | 161,509 → 90,585 | 1,531,351 → 905,194 |
| Reinsert deleted keys, keys view | 1,140 → 529 | 13,924 → 7,115 | 138,479 → 73,268 | 1,519,682 → 863,150 |
| Reserve an empty receiver, set | 835 → 641 | 10,100 → 8,098 | 142,026 → 123,173 | 1,706,223 → 1,414,716 |
| Reserve an empty receiver, keys view | 626 → 476 | 9,442 → 7,543 | 133,337 → 116,104 | 1,603,255 → 1,339,829 |

Peak allocation and shallow storage matched at every size for both native operands. The smaller miss-only workload and the dummy workload allocated zero traced bytes. At 100,000 keys the full-miss workload grew the original 2,097,296 B receiver to 4,194,448 B, with a traced peak of 4,194,304 B.

The 1,000-key small miss-only workload was sensitive to how each process laid out the objects. A follow-up loaded both builds into one interpreter and used identical object addresses and insertion order in each pair. All eight paired samples favored the revised build for both operand types. The median was 438 to 315 ns with a set and 421 to 314 ns with a keys view.

| Workload | 100 keys | 1,000 keys | 10,000 keys | 100,000 keys |
| --- | ---: | ---: | ---: | ---: |
| Set / set intersection, small left | 134 → 106 | 136 → 109 | 130 → 103 | 133 → 111 |
| 8 vs N keys-view intersection | 174 → 162 | 179 → 181 | 174 → 166 | 173 → 164 |
| 8 vs N keys-view intersection method | 173 → 158 | 180 → 181 | 172 → 163 | 175 → 162 |
| 8 vs N keys-view difference | 97 → 97 | 102 → 131 | 95 → 99 | 95 → 106 |
| 8 vs N keys-view disjointness | 89 → 73 | 91 → 102 | 86 → 77 | 89 → 81 |
| 8 vs N keys-view XOR | 1,007 → 794 | 9,380 → 7,527 | 99,598 → 78,915 | 1,064,588 → 855,162 |
| Keys-view XOR, same backing dict | 41 → 40 | 42 → 73 | 41 → 41 | 53 → 61 |
| Set / set XOR | 1,060 → 645 | 8,146 → 5,098 | 93,066 → 60,411 | 976,458 → 679,833 |
| Set / view XOR, full overlap | 1,056 → 964 | 8,968 → 8,022 | 93,976 → 85,625 | 1,007,227 → 906,983 |
| Set / view XOR, one survivor | 1,095 → 987 | 8,952 → 8,065 | 93,300 → 85,068 | 998,833 → 894,629 |
| Set / view XOR, half overlap | 2,162 → 1,872 | 19,783 → 17,252 | 225,109 → 200,613 | 1,952,213 → 1,651,791 |
| Set / view XOR, disjoint | 2,591 → 2,166 | 37,361 → 31,491 | 517,428 → 422,563 | 3,828,801 → 3,252,732 |
| View / view XOR, full overlap | 1,130 → 1,101 | 10,828 → 10,681 | 106,755 → 106,501 | 1,100,320 → 1,071,116 |
| View / view XOR, one survivor | 1,186 → 1,166 | 11,197 → 11,044 | 107,004 → 110,509 | 1,107,853 → 1,115,368 |
| View / view XOR, half overlap | 2,288 → 2,036 | 20,742 → 19,407 | 225,790 → 215,337 | 2,111,138 → 1,927,656 |
| View / view XOR, disjoint | 2,651 → 2,329 | 32,598 → 29,329 | 511,858 → 454,775 | 4,132,171 → 3,554,698 |
| OrderedDict relative insert and delete | 84 → 74 | 98 → 103 | 84 → 77 | 97 → 77 |
| OrderedDict move to head and back | 85 → 84 | 114 → 109 | 88 → 88 | 109 → 88 |

The identity workloads and relative OrderedDict operations matched in peak allocation and result storage. The same-dictionary XOR retained a 144 B result at all sizes. A same-process check with 150,000 calls per round measured its median at 37 ns in both builds at 1,000 and 100,000 keys. The 8 vs N keys-view difference in the same check took 91 to 92 ns and 93 to 94 ns respectively.

## Identity set operation refactor

Compared `b5a21e6` and `5c0c65e` with the same CPython 3.15.2 interpreter, GCC 15.2.0, `CFLAGS="-O2 -Werror"`, and one pinned logical CPU on Linux x86-64 under WSL2. Three paired runs alternated build order and used the same benchmark script at 100, 1,000, 10,000, and 100,000 keys, 30 calls per round and five rounds. Each cell gives the median of the three fastest-round results for each build, in nanoseconds per call.

| Workload | 100 keys, before → after | 10,000 keys, before → after | 100,000 keys, before → after |
| --- | ---: | ---: | ---: |
| Set / set intersection, small left | 131 → 131 | 133 → 134 | 135 → 135 |
| 8 vs N keys-view intersection | 171 → 176 | 176 → 174 | 174 → 175 |
| 8 vs N keys-view intersection method | 170 → 176 | 173 → 178 | 175 → 175 |
| 8 vs N keys-view difference | 94 → 96 | 100 → 98 | 95 → 95 |
| 8 vs N keys-view disjointness | 88 → 87 | 91 → 89 | 89 → 87 |
| 8 vs N keys-view XOR | 965 → 986 | 99,453 → 99,511 | 1,083,582 → 990,560 |
| Keys-view XOR, same backing dict | 40 → 41 | 42 → 42 | 42 → 41 |
| Set / set XOR | 1,033 → 1,051 | 93,969 → 93,398 | 970,441 → 915,353 |
| Set / view XOR, full overlap | 1,021 → 1,032 | 92,813 → 94,902 | 1,045,778 → 956,673 |
| Set / view XOR, one survivor | 1,054 → 1,064 | 93,481 → 94,526 | 1,031,123 → 965,943 |
| Set / view XOR, half overlap | 2,048 → 2,100 | 178,976 → 188,536 | 2,317,877 → 2,154,694 |
| Set / view XOR, disjoint | 2,464 → 2,524 | 475,128 → 467,003 | 5,284,253 → 4,847,663 |
| View / view XOR, disjoint | 2,542 → 2,637 | 473,751 → 468,373 | 4,944,925 → 4,995,022 |
| OrderedDict move to end and back | 95 → 95 | 96 → 99 | 97 → 97 |
| SequenceProxy index method | 84 → 96 | 82 → 84 | 82 → 83 |

Peak allocation and shallow result storage matched for the identity operations at all four sizes. Native intersection, difference, and disjointness stayed within a few nanoseconds on the mixed workloads. Larger XOR timing varied between runs. The 100-key `SequenceProxy.index` samples also varied (79–86 ns before and 81–104 ns after), with the other three sizes differing by 1–2 ns in the median.

## Symmetric difference capacity lower bound

Compared `ba64161` and `0b80ab5` with the same CPython 3.15.2 interpreter, GCC 15.2.0, `CFLAGS="-O2 -Werror"`, and one pinned logical CPU on the WSL2 host. Both builds ran the standard suite at 100, 1,000, 10,000, and 100,000 keys with 30 calls per round and five rounds. Two paired runs alternated which revision ran first. Timings are the median of the two fastest-round results. Peak and retained storage measurements use the maximum of the two runs.

Native symmetric difference reserves from the absolute difference in live input counts, since each common key removes one result candidate from both operands. Equal-sized inputs have a zero lower bound and use the existing growth path. Measurements are baseline → revised.

| N keys | Workload | ns/call | Peak bytes | Retained bytes |
| ---: | --- | ---: | ---: | ---: |
| 100 | 8 vs N operator | 1,412 → 981 | 5,264 → 2,192 | 4,240 → 2,192 |
| 100 | 8 vs N method | 1,374 → 992 | 5,264 → 2,192 | 4,240 → 2,192 |
| 100 | Set / view, full overlap | 1,142 → 1,026 | 144 → 144 | 144 → 144 |
| 100 | View / view, full overlap | 1,112 → 1,102 | 144 → 144 | 144 → 144 |
| 100 | Set / view, disjoint | 2,625 → 2,445 | 5,264 → 5,264 | 4,240 → 4,240 |
| 100 | View / view, disjoint | 2,553 → 2,525 | 5,264 → 5,264 | 4,240 → 4,240 |
| 1,000 | 8 vs N operator | 10,785 → 9,120 | 20,624 → 16,528 | 16,528 → 16,528 |
| 1,000 | 8 vs N method | 10,806 → 8,970 | 20,624 → 16,528 | 16,528 → 16,528 |
| 1,000 | Set / view, full overlap | 9,140 → 8,830 | 144 → 144 | 144 → 144 |
| 1,000 | View / view, full overlap | 10,626 → 10,504 | 144 → 144 | 144 → 144 |
| 1,000 | Set / view, disjoint | 45,118 → 31,922 | 82,064 → 82,064 | 65,680 → 65,680 |
| 1,000 | View / view, disjoint | 35,590 → 30,180 | 82,064 → 82,064 | 65,680 → 65,680 |
| 10,000 | 8 vs N operator | 143,950 → 104,544 | 327,824 → 262,288 | 262,288 → 262,288 |
| 10,000 | 8 vs N method | 139,187 → 105,081 | 327,824 → 262,288 | 262,288 → 262,288 |
| 10,000 | Set / view, full overlap | 105,748 → 104,279 | 144 → 144 | 144 → 144 |
| 10,000 | View / view, full overlap | 108,465 → 108,491 | 144 → 144 | 144 → 144 |
| 10,000 | Set / view, disjoint | 512,269 → 446,928 | 1,310,864 → 1,310,864 | 1,048,720 → 1,048,720 |
| 10,000 | View / view, disjoint | 475,088 → 476,276 | 1,310,864 → 1,310,864 | 1,048,720 → 1,048,720 |
| 100,000 | 8 vs N operator | 1,901,479 → 1,142,366 | 3,145,872 → 2,097,296 | 2,097,296 → 2,097,296 |
| 100,000 | 8 vs N method | 1,907,152 → 1,144,514 | 3,145,872 → 2,097,296 | 2,097,296 → 2,097,296 |
| 100,000 | Set / view, full overlap | 1,093,482 → 1,126,704 | 144 → 144 | 144 → 144 |
| 100,000 | View / view, full overlap | 1,088,713 → 1,090,944 | 144 → 144 | 144 → 144 |
| 100,000 | Set / view, disjoint | 5,612,345 → 6,283,890 | 6,291,600 → 6,291,600 | 4,194,448 → 4,194,448 |
| 100,000 | View / view, disjoint | 5,114,682 → 6,405,462 | 6,291,600 → 6,291,600 | 4,194,448 → 4,194,448 |

The 8 vs N workload consumes fewer allocations while growing the result. Equal-sized, fully overlapping workloads still retain only the empty set. Equal-sized disjoint workloads retain the same allocation profile. Their timings vary across sizes and do not indicate a consistent effect from reserving by the lower bound.

## FASTCALL method calls

Compared `c487c01` and `feb2621` on the same Linux x86-64 WSL2 host as the native identity benchmark below. Both builds used the same CPython 3.15.2 interpreter, GCC 15.2.0, `CFLAGS="-O2 -Werror"`, and one pinned logical CPU. Three paired runs alternated which revision ran first. Each run timed 200,000 calls per round for five rounds. The table uses the median of each revision's three fastest-round results.

The backing containers were prepared outside the timed loop. The identity sets had two and one members, and the sequence proxy wrapped a two-item list. Lookup and update workloads used populated mappings. The updates wrote existing keys from prebuilt argument data. `kw2` and `kw32` were dictionaries expanded with `**`, with two and 32 entries respectively. The timed `fromkeys()` workload built a two-key tuple and passed it to the constructor.

| Operation | Before (ns/call) | FASTCALL (ns/call) | Time change |
| --- | ---: | ---: | ---: |
| `IdentityDict.get(key)` | 36.0 | 32.0 | -11.1% |
| `IdentityDict.setdefault(key, default)` | 39.6 | 35.0 | -11.7% |
| `IdentityDict.pop(missing, default)` | 40.7 | 35.3 | -13.2% |
| `IdentityDict.fromkeys(keys)` | 116.2 | 117.5 | +1.1% |
| `IdentityDict.update(pairs)` | 97.9 | 91.8 | -6.2% |
| `IdentityDict.update(key=1)` | 84.9 | 31.0 | -63.4% |
| `IdentityDict.update(**kw2)` | 122.4 | 100.6 | -17.8% |
| `IdentityDict.update(**kw32)` | 644.7 | 471.3 | -26.9% |
| `IdentitySet.intersection(other)` | 67.4 | 56.4 | -16.4% |
| `IdentitySet.union(other)` | 71.2 | 59.6 | -16.2% |
| `IdentitySet.difference(other)` | 65.4 | 55.6 | -15.0% |
| `IdentitySet.update(other)` | 39.1 | 29.1 | -25.5% |
| `OrderedDict.fromkeys(keys)` | 153.2 | 147.6 | -3.7% |
| `OrderedDict.fromkeys(iterable=keys, value=1)` | 244.8 | 175.4 | -28.3% |
| `OrderedDict.setdefault(key, default)` | 51.3 | 43.8 | -14.6% |
| `OrderedDict.pop(missing, default)` | 55.1 | 45.4 | -17.6% |
| `OrderedDict.pop(key=missing, default=0)` | 136.3 | 57.9 | -57.5% |
| `OrderedDict.move_to_end(key)` | 45.3 | 36.9 | -18.6% |
| `OrderedDict.move_to_end(key, last=False)` | 96.3 | 50.6 | -47.5% |
| `OrderedDict.move_before(key, anchor)` | 44.9 | 31.0 | -30.8% |
| `OrderedDict.swap(key, anchor)` | 46.6 | 41.4 | -11.1% |
| `OrderedDict.update(pairs)` | 160.7 | 159.0 | -1.1% |
| `OrderedDict.update(key=1)` | 113.2 | 34.4 | -69.6% |
| `OrderedDict.update(**kw2)` | 174.5 | 110.1 | -36.9% |
| `OrderedDict.update(**kw32)` | 1,611.7 | 572.6 | -64.5% |
| `SequenceProxy.index(value)` | 88.9 | 91.1 | +2.5% |
| `SequenceProxy.index(value, start, stop)` | 92.5 | 93.9 | +1.5% |

Keyword-heavy dictionary calls saw the largest gains. `SequenceProxy.index(value)` ranged from 87.1 to 90.0 ns before and from 80.6 to 111.2 ns after. The runs do not establish a consistent speedup or regression for that method.

The standard `benchmarks/containers.py` suite was also run twice per revision in alternating order at 100, 1,000, 10,000, and 100,000 entries, with 30 calls per round and five rounds. Populated containers' shallow storage matched at all four sizes. The traced peak of the workload that calls `OrderedDict.move_to_end()` twice fell from 45 B to 0 B at every size. Disjoint set/view symmetric difference was 18.6% slower at 10,000 keys and 22.1% faster at 100,000 keys. Those measurements do not establish a consistent FASTCALL effect on that workload.

## Native identity operations on CPython 3.15.2

Compared baseline `a40f546` with `1e8d117` on Linux x86-64 under WSL2 (kernel 6.18.58.1, AMD Ryzen 7 8840HX). Both extensions used GCC 15.2.0 with `CFLAGS="-O2 -Werror"` and ran under the same CPython 3.15.2 release interpreter, pinned to the same logical CPU.

Both builds used the workloads from this revision with `--size 100 --size 1000 --size 10000 --size 100000 --number 30 --rounds 5`. The runs alternated baseline/revised and revised/baseline. Time is the median of the two fastest-round values, in ns/call. Peak is the maximum of two independently traced single calls. Retained storage is the returned set’s shallow `getsizeof()`, measured after tracing and outside timing. Input containers and their keys were built in advance. The populated update reuses an existing set with identical membership, so its retained size includes that existing table and its peak only measures additional allocation. The sparse view retains the last 1% of its keys after deletions.

Each measurement shows baseline → revised.

### 100 input keys

| Workload | ns/call | Peak bytes | Retained bytes |
| --- | ---: | ---: | ---: |
| Set / view XOR, full overlap | 1,164 → 988 | 2,192 → 144 | 2,192 → 144 |
| View / view XOR, full overlap | 1,379 → 1,016 | 5,264 → 144 | 4,240 → 144 |
| Set / view XOR, one survivor | 1,175 → 1,004 | 2,192 → 144 | 2,192 → 144 |
| View / view XOR, one survivor | 1,509 → 1,088 | 5,264 → 144 | 4,240 → 144 |
| Set / view XOR, half overlap | 1,352 → 2,608 | 2,192 → 5,264 | 2,192 → 4,240 |
| View / view XOR, half overlap | 1,577 → 2,052 | 5,264 → 5,264 | 4,240 → 4,240 |
| Set / view XOR, disjoint | 2,013 → 2,414 | 10,384 → 5,264 | 8,336 → 4,240 |
| View / view XOR, disjoint | 1,616 → 2,326 | 5,264 → 5,264 | 4,240 → 4,240 |
| 8 vs N XOR operator | 1,096 → 1,451 | 2,448 → 5,264 | 2,192 → 4,240 |
| 8 vs N symmetric_difference() | 1,048 → 1,452 | 2,448 → 5,264 | 2,192 → 4,240 |
| Construct from view | 1,016 → 620 | 5,264 → 2,192 | 4,240 → 2,192 |
| Update an empty set from view | 974 → 660 | 5,264 → 2,192 | 4,240 → 2,192 |
| Update a populated set from identical view | 472 → 476 | 0 → 0 | 4,240 → 4,240 |
| Construct from sparse view | 94 → 120 | 144 → 144 | 144 → 144 |

### 1,000 input keys

| Workload | ns/call | Peak bytes | Retained bytes |
| --- | ---: | ---: | ---: |
| Set / view XOR, full overlap | 6,002 → 9,338 | 16,528 → 144 | 16,528 → 144 |
| View / view XOR, full overlap | 10,770 → 12,217 | 20,624 → 144 | 16,528 → 144 |
| Set / view XOR, one survivor | 6,536 → 10,096 | 16,528 → 144 | 16,528 → 144 |
| View / view XOR, one survivor | 11,452 → 13,212 | 20,624 → 144 | 16,528 → 144 |
| Set / view XOR, half overlap | 18,548 → 28,468 | 49,296 → 20,624 | 32,912 → 16,528 |
| View / view XOR, half overlap | 21,890 → 26,260 | 49,296 → 20,624 | 32,912 → 16,528 |
| Set / view XOR, disjoint | 23,530 → 38,857 | 82,064 → 82,064 | 65,680 → 65,680 |
| View / view XOR, disjoint | 27,758 → 37,636 | 82,064 → 82,064 | 65,680 → 65,680 |
| 8 vs N XOR operator | 7,373 → 12,499 | 16,784 → 20,624 | 16,528 → 16,528 |
| 8 vs N symmetric_difference() | 7,402 → 11,692 | 16,784 → 20,624 | 16,528 → 16,528 |
| Construct from view | 6,922 → 5,148 | 20,624 → 16,528 | 16,528 → 16,528 |
| Update an empty set from view | 6,830 → 5,166 | 20,624 → 16,528 | 16,528 → 16,528 |
| Update a populated set from identical view | 4,286 → 4,421 | 0 → 0 | 16,528 → 16,528 |
| Construct from sparse view | 533 → 516 | 400 → 400 | 400 → 400 |

### 10,000 input keys

| Workload | ns/call | Peak bytes | Retained bytes |
| --- | ---: | ---: | ---: |
| Set / view XOR, full overlap | 77,144 → 150,421 | 262,288 → 144 | 262,288 → 144 |
| View / view XOR, full overlap | 172,044 → 123,551 | 327,824 → 144 | 262,288 → 144 |
| Set / view XOR, one survivor | 89,740 → 112,070 | 262,288 → 144 | 262,288 → 144 |
| View / view XOR, one survivor | 173,302 → 110,933 | 327,824 → 144 | 262,288 → 144 |
| Set / view XOR, half overlap | 130,244 → 216,166 | 262,288 → 327,824 | 262,288 → 262,288 |
| View / view XOR, half overlap | 187,168 → 245,866 | 327,824 → 327,824 | 262,288 → 262,288 |
| Set / view XOR, disjoint | 376,975 → 461,614 | 1,310,864 → 1,310,864 | 1,048,720 → 1,048,720 |
| View / view XOR, disjoint | 458,739 → 595,092 | 1,310,864 → 1,310,864 | 1,048,720 → 1,048,720 |
| 8 vs N XOR operator | 100,372 → 156,060 | 262,544 → 327,824 | 262,288 → 262,288 |
| 8 vs N symmetric_difference() | 103,322 → 169,462 | 262,544 → 327,824 | 262,288 → 262,288 |
| Construct from view | 109,321 → 93,114 | 327,824 → 262,288 | 262,288 → 262,288 |
| Update an empty set from view | 108,408 → 94,340 | 327,824 → 262,288 | 262,288 → 262,288 |
| Update a populated set from identical view | 46,634 → 60,730 | 0 → 0 | 262,288 → 262,288 |
| Construct from sparse view | 5,107 → 5,010 | 5,264 → 2,192 | 4,240 → 2,192 |

### 100,000 input keys

| Workload | ns/call | Peak bytes | Retained bytes |
| --- | ---: | ---: | ---: |
| Set / view XOR, full overlap | 1,025,214 → 1,195,619 | 2,097,296 → 144 | 2,097,296 → 144 |
| View / view XOR, full overlap | 2,360,372 → 1,270,139 | 3,145,872 → 144 | 2,097,296 → 144 |
| Set / view XOR, one survivor | 980,088 → 1,223,217 | 2,097,296 → 144 | 2,097,296 → 144 |
| View / view XOR, one survivor | 2,377,411 → 1,201,332 | 3,145,872 → 144 | 2,097,296 → 144 |
| Set / view XOR, half overlap | 1,988,794 → 2,745,770 | 2,097,296 → 3,145,872 | 2,097,296 → 2,097,296 |
| View / view XOR, half overlap | 3,615,644 → 2,641,608 | 3,145,872 → 3,145,872 | 2,097,296 → 2,097,296 |
| Set / view XOR, disjoint | 3,717,707 → 8,070,529 | 6,291,600 → 6,291,600 | 4,194,448 → 4,194,448 |
| View / view XOR, disjoint | 5,176,629 → 7,826,726 | 6,291,600 → 6,291,600 | 4,194,448 → 4,194,448 |
| 8 vs N XOR operator | 1,340,448 → 2,295,344 | 2,097,552 → 3,145,872 | 2,097,296 → 2,097,296 |
| 8 vs N symmetric_difference() | 1,167,336 → 2,065,958 | 2,097,552 → 3,145,872 | 2,097,296 → 2,097,296 |
| Construct from view | 1,633,956 → 763,526 | 3,145,872 → 2,097,296 | 2,097,296 → 2,097,296 |
| Update an empty set from view | 1,556,390 → 705,816 | 3,145,872 → 2,097,296 | 2,097,296 → 2,097,296 |
| Update a populated set from identical view | 589,870 → 521,887 | 0 → 0 | 2,097,296 → 2,097,296 |
| Construct from sparse view | 63,490 → 46,125 | 20,624 → 16,528 | 16,528 → 16,528 |

The new symmetric difference keeps storage proportional to the surviving keys. At 100,000 keys, equal or nearly equal results retain 144 B in this build, down from roughly 2 MiB. Disjoint mixed operands took about twice as long at that size. The 8 vs N workload also ran slower and reached a higher peak while growing the result. Both cases emit most input keys, and the two scans deliberately keep input-sized preallocation out of the general symmetric-difference path.

Reserving an unused destination from the live view count saves repeated growth. At 100,000 live keys, the peak for construction or an empty update fell from roughly 3 MiB to 2 MiB. An already populated destination took the existing update path and added no traced allocations. Sparse input storage was scanned as before, with result capacity based on the live count.

## Historical Windows measurements

### Storage and native-container comparisons

Windows x86-64, CPython 3.15.2, Zig 0.16.0 with `-O2`, 30 calls per round. Construction uses the same prebuilt pairs or object list for both implementations. The identity comparisons use the same object instances on both sides.

| Entries | dict | IdentityDict | set | IdentitySet | collections.OrderedDict | collex.OrderedDict |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 100 | 4,688 B | 3,312 B | 8,408 B | 4,240 B | 10,000 B | 10,016 B |
| 1,000 | 36,952 B | 26,016 B | 32,984 B | 16,528 B | 85,400 B | 85,416 B |
| 10,000 | 294,992 B | 207,600 B | 524,504 B | 262,288 B | 746,128 B | 877,216 B |
| 100,000 | 5,242,960 B | 3,844,848 B | 4,194,520 B | 2,097,296 B | 10,540,176 B | 10,540,192 B |

At 10,000 entries, `6632f8a` used 207,616 B for IdentityDict and 524,504 B for IdentitySet. Removing unused dict fields saved 16 B per populated IdentityDict. Pointer-only set slots halved the shallow storage in this workload.

| Operation at 10,000 entries | Reference ns/call | collex ns/call |
| --- | ---: | ---: |
| dict / IdentityDict construction | 145,037 | 165,687 |
| dict / IdentityDict lookup | 27 | 27 |
| dict / IdentityDict item iteration | 170,550 | 211,767 |
| set / IdentitySet construction | 202,657 | 108,780 |
| set / IdentitySet membership | 27 | 27 |
| set / IdentitySet iteration | 24,293 | 35,620 |
| collections / collex OrderedDict construction | 607,810 | 862,073 |
| collections / collex OrderedDict `move_to_end` twice | 90 | 173 |
| collections / collex OrderedDict key iteration | 104,770 | 32,293 |

### Identity operation scaling

An IdentitySet of eight objects is used against a keys view containing all eight and up to 100,000 keys. Measurements compare `6632f8a` with the revised build. Timings are nanoseconds per call.

| Keys in view | Old difference | Revised difference | Old symmetric difference method | Revised symmetric difference method |
| ---: | ---: | ---: | ---: | ---: |
| 100 | 710 | 127 | 2,330 | 713 |
| 1,000 | 6,083 | 133 | 16,997 | 5,013 |
| 10,000 | 55,353 | 130 | 536,670 | 72,877 |
| 100,000 | 631,207 | 130 | 8,326,017 | 1,652,470 |

At 10,000 keys, peak traced allocation for the symmetric difference method went from 1,180,080 B to 262,544 B. The returned difference only scans the small left operand in this workload. Symmetric difference still has to visit the full source to emit its distinct keys.

### Earlier benchmark baseline

The earlier comparison uses 10,000 objects and the median of three alternating runs on Windows x86-64, CPython 3.15.2, and Zig 0.16.0 with `-O2`. The baseline uses the native sources from `065aea8`. The revised build uses the same interpreter and compiler.

| Operation | Baseline ns/call | Revised ns/call | Baseline peak bytes | Revised peak bytes |
| --- | ---: | ---: | ---: | ---: |
| OrderedDict construction | 914,357 | 994,339 | 1,542,432 | 1,542,432 |
| OrderedDict key iteration | 64,792 | 31,426 | 80,128 | 80,128 |
| OrderedDict item iteration | 302,398 | 248,799 | 592,168 | 592,168 |
| OrderedDict relative insertion and deletion | 622 | 106 | 32 | 32 |
| `collections.OrderedDict` key iteration | 109,920 | 120,614 | 80,136 | 80,136 |
| IdentitySet intersection, larger set on the left | 26,555 | 115 | 728 | 728 |
| IdentitySet intersection, smaller set on the left | 117 | 116 | 728 | 728 |
| IdentitySet intersection with a keys view | 143,287 | 225 | 655,648 | 792 |
| IdentitySet comparison with a keys view | 148,847 | 135 | 655,648 | 64 |
| IdentitySet symmetric difference with a keys view | 364,326 | 110,728 | 1,180,080 | 525,016 |
| SequenceProxy iteration | 28,488 | 21,742 | 80,096 | 80,056 |

The key-iteration control varied by about 10%, so similarly sized timing differences are inconclusive. The identity comparisons and intersections expose the effects of scanning fewer entries and eliminating intermediate tables. Symmetric difference uses a temporary identity table for general iterables to handle duplicate inputs. A keys view already has unique identities and can be streamed into the result.
