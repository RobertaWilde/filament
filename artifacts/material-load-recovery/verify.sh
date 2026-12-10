#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
BUILD_DIR="$ROOT_DIR/out/cmake-debug"

if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    cmake -S "$ROOT_DIR" -B "$BUILD_DIR" -G Ninja \
        -DCMAKE_BUILD_TYPE=Debug \
        -DFILAMENT_BUILD_TESTING=ON \
        -DFILAMENT_ENABLE_EXPERIMENTAL_GCC_SUPPORT=ON
fi

cmake --build "$BUILD_DIR" --target test_utils test_gltfio -j"$(nproc)"

"$BUILD_DIR/libs/utils/test_utils" --gtest_filter='ResourceLoadRecoveryTest.*'
"$BUILD_DIR/libs/gltfio/test_gltfio" \
    --gtest_filter='glTFIOTest.FileSystemTextureUsesBoundedResourceRecovery'
