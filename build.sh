#!/bin/sh
# Builds build/ghost-box.asi (32-bit, no extra DLLs). Requires g++-mingw-w64-i686-posix.
set -e
cd "$(dirname "$0")"
mkdir -p build
i686-w64-mingw32-g++-posix -std=c++17 -O2 -msse2 -mfpmath=sse -mstackrealign -fno-exceptions -fno-rtti -fno-threadsafe-statics \
  -Wall -Wextra -Wno-cast-function-type -Wno-format-truncation --param=min-pagesize=0 -shared -static -s src/*.cpp -o build/ghost-box.asi \
  -lole32 -lshell32 -lgdi32 -luuid -lpsapi -lntdll -lpdh -lpowrprof
