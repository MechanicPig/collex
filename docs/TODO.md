# TODO

## CPython runtime support

- [ ] Revisit isolated subinterpreter support when OrderedDict can preserve its native view type relationships with interpreter-local extension types.

- [ ] Maintain each supported CPython minor version on its own branch. When adding a version, validate the private C API calls, dict and view layouts, source build, and wheel matrix. Update `requires-python` and support documentation once that version passes validation. Keep native wheels specific to the tested CPython minor and ABI while collex depends on those layouts.
