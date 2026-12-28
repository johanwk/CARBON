#!/bin/sh
set -eu
dir=$(dirname "$0")
bin=$(mktemp "${TMPDIR:-/tmp}/carbon-test.XXXXXXXX")
trap 'rm -f "$bin"' EXIT
build() {
    "$CXX" -std=c++11 -Wall -Wextra -Werror -O2 ${CXXFLAGS:-} "$@" "$dir/test.cpp" -o "$bin"
}
if [ "$(uname -s)" = Darwin ] && [ -z "${CXX:-}" ]; then
    CXX=$(xcrun -f clang++)
    sdk=$(xcrun --show-sdk-path)
    build -isysroot "$sdk" -isystem "$sdk/usr/include/c++/v1"
else
    CXX=${CXX:-c++}
    build
fi
"$bin"
"${PYTHON:-python3}" -B "$dir/compare.py" "$bin" "$@"
