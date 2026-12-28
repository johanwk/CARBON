#!/bin/sh
set -eu
base=$(dirname "$0")/..
rack=${RACK_DIR:-/tmp/Rack-SDK}
sdk=$(xcrun --show-sdk-path)
lib="$HOME/Applications/VCV Rack 2 Free.app/Contents/Resources"
make -C "$base/rack" dist
/usr/bin/clang++ -std=c++11 -isysroot "$sdk" -isystem "$sdk/usr/include/c++/v1" -I"$rack/include" -I"$rack/dep/include" "$base/tests/rack.cpp" -L"$lib" -lRack -o "$base/rack/build/smoke"
DYLD_LIBRARY_PATH="$lib" "$base/rack/build/smoke" "$base/rack/dist/CarbonVirtualCV/plugin.dylib"
