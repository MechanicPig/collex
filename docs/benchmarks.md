# Container benchmark baseline

Run `uv run python benchmarks/containers.py` in each build. The default workload uses 10,000 objects, 100 calls per round, and the fastest of five rounds. Peak bytes are measured separately with `tracemalloc` during one call. The identity workload matches the same eight objects against a set or keys view of 10,000 objects.

The recorded comparison uses the median of three alternating runs on Windows x86-64, CPython 3.15.2, and Zig 0.16.0 with `-O2`. The baseline uses the native sources from `065aea8`. The revised build uses the same interpreter and compiler.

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
