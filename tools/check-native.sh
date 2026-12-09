#!/usr/bin/env bash
set -euo pipefail

archive=$(realpath "$1")
build=$(realpath -m "$2")
uv=$(command -v "${UV:-uv}")
root=$(pwd)
configure_args=(--with-pydebug)
if [[ ${3:-} == --disable-gil ]]; then
    configure_args+=(--disable-gil)
fi

mkdir -p "$build/cpython"
if [[ ! -x "$build/cpython/python" ]]; then
    tar -xf "$archive" --strip-components=1 -C "$build/cpython"
    (
        cd "$build/cpython"
        ./configure "${configure_args[@]}" >"$build/configure.log" 2>&1
        make -j"${JOBS:-$(nproc)}" >"$build/build.log" 2>&1
    )
fi
python="$build/cpython/python"
"$python" -VV

run_checks() {
    local mode=$1
    shift
    local stage="$build/$mode-stage"
    mkdir -p "$stage"
    cp -a "$root/src/collex" "$stage/"
    "$uv" venv --allow-existing --python "$python" "$build/$mode-venv"
    local executable="$build/$mode-venv/bin/python"
    "$uv" pip install --python "$executable" 'setuptools>=77' pytest
    env "$@" "$executable" setup.py build_ext --force --build-lib "$stage" \
        --build-temp "$build/$mode-objects"
    if [[ "$mode" == sanitized ]]; then
        export PYTHONMALLOC=malloc
        export LD_PRELOAD
        LD_PRELOAD=$(gcc -print-file-name=libasan.so)
        export ASAN_OPTIONS=detect_leaks=0:halt_on_error=1
        export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
    fi
    PYTHONPATH="$stage" "$executable" -X dev -m pytest -q --basetemp "$build/$mode-pytest" "$root/tests"
}

run_checks debug CFLAGS=-Werror
if [[ ${3:-} != --disable-gil ]]; then
    run_checks sanitized CC=gcc CFLAGS='-O1 -g -Werror -fno-omit-frame-pointer -fsanitize=address,undefined' \
        LDFLAGS=-fsanitize=address,undefined
fi
