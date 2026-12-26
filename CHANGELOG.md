# Changelog

## Unreleased

- Support standard and free-threaded CPython 3.14 alongside 3.15. `FrozenCaseFoldDict` remains available on 3.15 only because it uses the built-in `frozendict`.
- Fix an assertion failure on free-threaded CPython debug builds when a key comparison during an `OrderedDict` neighbor lookup updates or clears the mapping.

## 0.5.0 - 2026-12-25

- Expose `CaseFoldMapping[VT]` as the abstract base of `CaseFoldDict` and `FrozenCaseFoldDict`. Custom mappings can implement `.casefolded` to inherit case-folded lookups and views.
- Return the original object from `FrozenCaseFoldDict(source)` when the source is an exact `FrozenCaseFoldDict` and no keyword entries are supplied.
- Accept `cls` as a keyword entry in `CaseFoldDict` and `FrozenCaseFoldDict`.
- Improve type checking for `IdentityDict` keyword entries, `KeyedDict.pop()` defaults and set operations on CaseFold sets and keys views.

## 0.4.0 - 2026-12-09

- Support free-threaded CPython 3.15 in the main interpreter.
- Build and test wheels for both CPython 3.15 ABIs on the existing release platforms.

## 0.3.0 - 2026-12-03

### Ordered, derived-key and identity containers

- Add `OrderedDict.rename_key(old, new)` to change a key while preserving its value and position.
- Accept `key=` in `KeyedOrderedDict.move_to_end()` and delegate cross-type equality to the backing mapping.
- Support pickling the remaining elements of forward and reverse `IdentityDict` iterators, including key, value and item iterators.
- Register identity containers and views with the corresponding `collections.abc` classes.

### Case-folded containers

- Compare CaseFold dictionaries, sets, keys views and items views directly with native counterparts using stored keys and members. For example, `CaseFoldDict(A=1) == {'a': 1}` and `CaseFoldSet(['A']) == {'a'}`. Custom mapping and set operands can supply their own comparison.
- Give shallow copies of mutable CaseFold containers independent storage while preserving shallow references to values and subclass state.

### Read-only proxies

- Accept the source by keyword as `SequenceProxy(sequence=...)` or `SetProxy(set=...)`, and align constructor errors with `MappingProxy`.
- Delegate `str()` on both proxies and `hash()` on `SetProxy` to their sources.

### Performance and typing

- Use vectorcall for sequence and set proxy construction and common method calls. Reduce argument parsing overhead in common `OrderedDict.move_to_end()` calls.
- Reuse unshared item tuples in `OrderedDict` and `IdentityDict` iterators.
- Improve typing for mapping factories, unions, keyword arguments and CaseFold items views.

## 0.2.0 - 2026-12-03

### Ordered and derived-key mappings

- `OrderedDict` and `KeyedOrderedDict` accept a positional default in `peek_before()` and `peek_after()` when the anchor or adjacent key is missing.
- `KeyedDict.mapping` and `KeyedOrderedDict.mapping` expose live, read-only views of their derived-key mappings.
- The derived-key constructors rename the `values` keyword to `other`. Construction fixes the key function and allocates storage in `__new__`. Calling `__init__` again updates the existing mapping using the original key function. Load pickles that reconstruct these mappings without `key` with the version that created them.

### Read-only proxies

- `SequenceProxy` delegates concatenation, repetition, comparisons, and hashing to its backing sequence. Concatenation and repetition also support reflected operations.
- `SequenceProxy` rejects `+=` and `*=`. `SetProxy` rejects `|=`, `&=`, `-=`, and `^=` on the proxy.
- Sequence and set proxies retain nested wrappers in `repr()` and unwrap one layer per binary operation. Comparisons pass the other operand to the backing object as supplied.

### Performance and typing

- Speed up `IdentityDict` and `IdentitySet` construction from exact lists and tuples. `IdentityDict` also reuses lookup results during insertion and simplifies index rebuilds. `IdentitySet` writes back the iterator cursor once per scan.
- Reduce `OrderedDict` node-index storage by mirroring the CPython 3.15 dictionary index. The first node lookup after a backing-dict resize can rebuild the index.
- Align mapping type parameters and `OrderedDict.fromkeys()` overloads with typeshed, and match native identity view names and proxy finality in the stubs.
- Document the container timings and memory costs relative to the standard library. Iteration benchmarks now exhaust iterators without collecting results into a list.

## 0.1.1 - 2026-12-01

- Add a link to the GitHub repository on the PyPI project page.

## 0.1.0 - 2026-12-01

Initial release for CPython 3.15 with the GIL enabled. Wheels are available for Windows x86-64, Linux x86-64 and ARM64, and macOS Intel and Apple silicon.

- `OrderedDict` inserts and moves entries relative to existing keys, swaps entries, and looks up adjacent keys. `KeyedDict` and `KeyedOrderedDict` derive keys from values.
- `IdentityDict` and `IdentitySet` distinguish objects by identity and accept unhashable keys or members.
- `CaseFoldDict` and `CaseFoldSet`, including their frozen variants, normalize string keys or members for case-insensitive lookup. Use `.casefolded` to access the normalized contents.
- `SequenceProxy`, `SetProxy`, and `MappingProxy` provide live read-only views.

See the [API guide](https://github.com/MechanicPig/collex/blob/v0.1.0/docs/api.md) for usage and complexity.
