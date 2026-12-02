# TODO

## CPython runtime support

The current release targets CPython 3.15 on the main interpreter with the GIL enabled. CPython 3.15.2 is the pinned development and validation interpreter.

### Subinterpreters

- [ ] Convert the native modules to multi-phase initialization. Audit their static types and process-wide state, and move interpreter-owned types and references into module state where needed.
- [ ] Verify import, use, and teardown in multiple subinterpreters, including interpreters with independent GILs. Exercise repeated creation and destruction, garbage collection, and continued use from another interpreter after teardown. Declare the verified level with `Py_mod_multiple_interpreters`. See the [CPython module API](https://docs.python.org/3.15/c-api/module.html#c.Py_mod_multiple_interpreters).

### Free-threaded builds

- [ ] Audit table lookups and mutations, iterator invalidation, and reference lifetimes in IdentityDict, IdentitySet, OrderedDict, and the proxies. Synchronize shared state and account for reentrant hash, equality, and finalizer callbacks. Review the CPython dict and view layout assumptions in OrderedDict against the free-threaded build.
- [ ] Run the existing suite and concurrent access tests with the GIL disabled. Verify that importing all extensions leaves the GIL disabled before declaring `Py_MOD_GIL_NOT_USED`. See the [CPython free-threaded extension guide](https://docs.python.org/3.15/howto/free-threading-extensions.html).

### Build and release matrix

- [ ] Follow CPython's standard and free-threaded build variants. For collex, publish separate `cp315-cp315` and `cp315-cp315t` wheels from the same package version, with one sdist. Add the `cp315t-*` cibuildwheel builds after free-threaded validation, and test wheel installation and imports on each currently supported Windows, Linux, and macOS target. See [CPython's `3.15t` distribution](https://docs.python.org/3.15/using/windows.html#installing-free-threaded-binaries) and [cibuildwheel build selection](https://cibuildwheel.pypa.io/en/stable/options/#build-skip).
- [ ] Maintain each supported CPython minor version on its own branch. When adding a version, validate the private C API calls, dict and view layouts, source build, and wheel matrix. Update `requires-python` and support documentation once that version passes validation. Keep native wheels specific to the tested CPython minor and ABI while collex depends on those layouts.
