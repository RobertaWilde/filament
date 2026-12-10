# Verification summary

The workspace has GCC 15 but no `clang++`. Filament's default CMake compiler check only accepts
Clang unless `FILAMENT_ENABLE_EXPERIMENTAL_GCC_SUPPORT=ON`, so the direct Debug build used:

```bash
cmake -S . -B out/cmake-debug -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DFILAMENT_BUILD_TESTING=ON \
  -DFILAMENT_ENABLE_EXPERIMENTAL_GCC_SUPPORT=ON \
  -DFILAMENT_ENABLE_EXCEPTIONS=ON \
  -DFILAMENT_SUPPORTS_WEBGPU=OFF
```

Results on the final source:

- `artifacts/test-utils-full-final-80372.xml`: `test_utils` 377 tests, 0 failures, 0 errors.
- `artifacts/test-gltfio-full-final-80372.xml`: `test_gltfio` 82 tests, 0 failures, 0 errors.
- `artifacts/material-load-recovery/verify-final.log`: the committed
  `artifacts/material-load-recovery/verify.sh` runs 6 `ResourceLoadRecoveryTest` cases and the
  `glTFIOTest.FileSystemTextureUsesBoundedResourceRecovery` integration case; all pass.
- `artifacts/test-resource-load-recovery-asan-final-80372.log`: the 6 recovery tests also pass in
  the separate ASan/UBSan Debug build with leak detection enabled.
- `ninja -C out/cmake-debug gltfio_core test_utils test_gltfio` completes and links.

The AGENTS-provided `./build.sh -ip desktop debug` was executed and is recorded in
`artifacts/build-sh-80372.log`. It stops in the split host-tools CMake configure because the
environment's default compiler is GCC and the script does not pass the experimental GCC switch.
A full `ninja -C out/cmake-debug all` also reaches the sample/SDL dependency and fails because
`X11/extensions/xf86vmode.h` is not installed; this is an environment dependency gap unrelated to
the recovery change. The engine, utils, gltfio libraries and all relevant test binaries build and
pass in the configured Debug tree.
