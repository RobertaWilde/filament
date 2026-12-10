# Interruptible resource and material package recovery

`utils::ResourceLoadRecovery` is the bounded transaction boundary for a chunked material package or
texture resource. It is intended for loaders that can receive bytes in chunks and may be paused
when the app is backgrounded or cancelled before all chunks arrive.

The manifest fixes the resource id, total byte count, chunk size, optional whole-package CRC32, and
a hard memory budget. Chunks can arrive out of order or be repeated. Each chunk is checked with
CRC32, the assembled package is checked again at commit time, and `ResourceRecoveryReport` exposes
the completed and missing chunk indices, byte counts, retained memory, and both expected and actual
checksums.

For an in-process pause, `createInMemory()` keeps the bounded assembled buffer. Call `interrupt()`
when the loader is paused and `resume()` followed by `recoverFrom()` when the game returns. For a
process restart or a half-written staging directory, `createFileBacked(directory)` writes chunk
files atomically and keeps two alternating journal slots. A new recovery instance reconciles the
journal and chunk files, discards a chunk whose checksum no longer matches, and refetches only the
missing indices. A corrupted newest journal falls back to the newest valid slot.

Only `finalize()` returning `ResourceRecoveryStatus::OK` means the package is complete and verified.
The returned `Slice<const uint8_t>` can then be passed to `Material::Builder::package()`; a partial
or checksum-invalid buffer is never handed to the material parser.

The gltfio `ResourceLoader` filesystem texture path uses the same transaction while reading
deprecated auto-loaded image files. It rejects files larger than the 256 MiB resource ceiling and
reads them through fixed-size chunks instead of allocating an unbounded file buffer.

The repository tests cover the required behavior directly:

```bash
./out/cmake-debug/libs/utils/test_utils --gtest_filter='ResourceLoadRecoveryTest.*'
./out/cmake-debug/libs/gltfio/test_gltfio \
    --gtest_filter='glTFIOTest.FileSystemTextureUsesBoundedResourceRecovery'
```

The first command runs six cases: out-of-order resume, duplicate chunks, the memory-budget refusal,
manifest boundaries, tampered-package detection, and real filesystem journal/chunk repair after a
simulated half-written state. The second command exercises the `ResourceLoader` integration with a
valid PNG referenced by a minimal glTF file.
