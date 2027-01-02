#!/bin/bash

if [[ "$ENGINE_PLATFORM" == amd64-* && ! -x /build/out/nasm/usr/bin/nasm ]] && ! command -v nasm >/dev/null; then
  cmake -DOUT=/build/out -P /build/src/docker-build-v2/scripts/nasm.cmake || exit 1
fi

cmake --fresh -S /build/src -B /build/out \
    -DCMAKE_INSTALL_PREFIX:PATH=/build/out/install \
    -DAI_EXCLUDE_REGEX="^CppTestAI$" \
    -DUSERDOCS_PLAIN=ON \
    -DCMAKE_BUILD_TYPE=RELWITHDEBINFO \
    -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG" \
    -DCMAKE_C_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG" \
    -G Ninja \
    "$@"
