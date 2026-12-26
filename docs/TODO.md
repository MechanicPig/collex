# TODO

## macOS wheel builds

- [ ] Restore separate native Intel and Apple silicon builds on `main` once [GitHub's ARM64 capacity](https://github.com/actions/runner-images/issues/15291) has recovered and recent jobs start reliably. Keep macOS off pull requests. Until then, Intel cross-compiles the ARM64 wheels and the tag workflow tests those exact files on Apple silicon before publication. When restoring the native jobs, verify both ABIs for each supported Python version on each architecture before removing the tag-only test.

## CPython runtime support

- [ ] Revisit isolated subinterpreter support when OrderedDict can preserve its native view type relationships with interpreter-local extension types.
