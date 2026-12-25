# TODO

## macOS wheel builds

- [ ] Restore separate native Intel and Apple silicon builds on `main` once [GitHub's ARM64 capacity](https://github.com/actions/runner-images/issues/15291) has recovered and recent jobs start reliably. Keep macOS off pull requests. Until then, Intel cross-compiles both ARM64 wheels and the tag workflow tests those exact files on Apple silicon before publication. When restoring the native jobs, verify both ABIs on each architecture before removing the tag-only test.

## CPython runtime support

- [ ] Revisit isolated subinterpreter support when OrderedDict can preserve its native view type relationships with interpreter-local extension types.

- [ ] Maintain each supported CPython minor version on its own branch. When adding a version, validate the private C API calls, dict and view layouts, source build, and wheel matrix. Update `requires-python` and support documentation once that version passes validation. Keep native wheels specific to the tested CPython minor and ABI while collex depends on those layouts.
