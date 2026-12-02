# Changelog

## Unreleased

- Accept an optional default in `peek_before()` and `peek_after()` on both ordered mappings.

- Forward sequence concatenation (`+`) and repetition (`*`) through `SequenceProxy`, including reflected operations. Reject `+=` and `*=` on the proxy.
- Delegate `SequenceProxy` comparisons and hashing to the backing sequence.
- Raise `TypeError` for `|=`, `&=`, `-=`, and `^=` with a `SetProxy` on the left.
- Preserve nesting in sequence and set proxies and delegate one layer per operation.
- Pass the original other operand to the wrapped sequence or set during comparison.
- Expose a live, read-only mapping view through `KeyedDict.mapping` and `KeyedOrderedDict.mapping`.
- Rename the derived-key mapping constructor's `values` parameter to `other`. The constructor sets the key function and allocates storage in `__new__`. Calling `__init__` again updates the existing storage using the original key function. Pickles that reconstruct these mappings without passing `key` require the previous version.

## 0.1.1 - 2026-12-01

- Add a link to the GitHub repository on the PyPI project page.

## 0.1.0 - 2026-12-01

Initial release for CPython 3.15 with the GIL enabled. Wheels are available for Windows x86-64, Linux x86-64 and ARM64, and macOS Intel and Apple silicon.

- `OrderedDict` inserts and moves entries relative to existing keys, swaps entries, and looks up adjacent keys. `KeyedDict` and `KeyedOrderedDict` derive keys from values.
- `IdentityDict` and `IdentitySet` distinguish objects by identity and accept unhashable keys or members.
- `CaseFoldDict` and `CaseFoldSet`, including their frozen variants, normalize string keys or members for case-insensitive lookup. Use `.casefolded` to access the normalized contents.
- `SequenceProxy`, `SetProxy`, and `MappingProxy` provide live read-only views.

See the [API guide](https://github.com/MechanicPig/collex/blob/v0.1.0/docs/api.md) for usage and complexity.
