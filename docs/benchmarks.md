# Container benchmark baseline

Run `uv run python benchmarks/containers.py` in each build. By default the benchmark uses 100, 1,000, 10,000, and 100,000 objects, 100 calls per round, and the fastest of five rounds. Pass `--size` repeatedly to select sizes. Peak allocations are measured separately with `tracemalloc` during one call. Shallow storage is measured with `sys.getsizeof()` on populated containers and includes their owned table allocations. Shared keys, values, and allocator overhead beyond `getsizeof()` are excluded.

## Storage and native-container comparisons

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

## Identity operation scaling

An IdentitySet of eight objects is used against a keys view containing all eight and up to 100,000 keys. Measurements compare `6632f8a` with the revised build. Timings are nanoseconds per call.

| Keys in view | Old difference | Revised difference | Old symmetric difference method | Revised symmetric difference method |
| ---: | ---: | ---: | ---: | ---: |
| 100 | 710 | 127 | 2,330 | 713 |
| 1,000 | 6,083 | 133 | 16,997 | 5,013 |
| 10,000 | 55,353 | 130 | 536,670 | 72,877 |
| 100,000 | 631,207 | 130 | 8,326,017 | 1,652,470 |

At 10,000 keys, peak traced allocation for the symmetric difference method went from 1,180,080 B to 262,544 B. The returned difference only scans the small left operand in this workload. Symmetric difference still has to visit the full source to emit its distinct keys.

## Earlier benchmark baseline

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
