# Temporal Ambient Occlusion (`temporalAo.mat`)

This document describes the temporal accumulation and reprojection pass added on top of
Filament's per-frame SSAO. It is the companion design reference for
[`temporalAo.mat`](temporalAo.mat), the `AmbientOcclusionOptions::Temporal` options in
[`Options.h`](../../../../include/filament/Options.h), and
[`PostProcessManager::temporalAmbientOcclusion()`](../../../PostProcessManager.cpp).

## 1. Problem

The single-frame SAO/GTAO estimators trade sample count for cost, so at mobile quality levels
the occlusion buffer carries high-frequency per-frame noise. The separable bilateral blur
removes spatial noise but also flattens fine contact occlusion while the camera or an object
moves, and the noise visibly "boils" between frames. Temporal accumulation converges many
independent per-frame samples at a fixed per-frame cost, but only if history is reprojected to
where its surface is now and discarded whenever it no longer corresponds to the current pixel.

## 2. Persistent per-pixel state

The pass keeps two history textures at SSAO-buffer resolution, detached from the frame graph
at the end of the frame and re-imported on the next one (see `FrameHistoryEntry::TemporalAO`):

| Buffer | Channels | Meaning |
| --- | --- | --- |
| `ao` (R8/RGB8) | `r` | Accumulated occlusion, in the exact SSAO layout consumed by the bilateral blur and lighting. |
| `meta` (RGBA8) | `r` | Accumulation weight (sample count folded into the history), scaled to fill the 8-bit channel. |
| | `gb` | History reversed-Z depth, stored with the SSAO 16-bit `pack()` encoding. |
| | `a` | Per-pixel validity flag (`1` = accumulated, `0` = reset/sky/never written). |

Every pixel therefore carries the four required pieces of state: the occlusion value, its
accumulation weight, the depth the history was produced at, and a validity marker. All four are
rewritten each frame by the full-screen pass.

The color attachment keeps the SSAO 2D-array layout: layer 0 is
`{ ao, packedDepth.xy }` and layer 1 carries the bent normal (a placeholder when bent normals
are disabled). The current frame's packed depth is passed through untouched so the downstream
bilateral filter and the lighting upsampler always see this frame's geometry.

## 3. Reprojection and accumulation

1. The current pixel's structure depth is transformed by
   `reprojection = historyProjection * inverse(current.projection) * normalizedToClip`,
   giving the previous-frame render-target UV and the expected history clip-space depth
   `q.z / q.w`. Both projections are the unjittered camera projections, matching the motion
   vector and TAA conventions.
2. When object motion vectors are available, `uvCurr - uvPrev` is subtracted from the
   reprojected UV so rigid object motion is followed, not just camera motion.
3. With a valid history sample, occlusion is blended as a bounded running average:
   `newWeight = min(historyWeight + 1, 64)` and
   `ao = historyAo * (historyWeight / newWeight) * (1 - feedback)
        + currentAo * (1 - that term)`.
   The weight keeps each frame's contribution bounded while converging; at the cap the filter
   behaves as a fixed-strength exponential blend.
4. When history is rejected, the pixel resets to the current frame with weight 1 and a single
   sample of history, so convergence restarts immediately instead of smearing stale data.

## 4. Boundary conditions

Each failure mode maps to an explicit reset (`historyValid = false`) in the shader:

- **Occlusion relationship change (disocclusion)**: the reprojected current depth is compared
  against the 16-bit depth stored in `meta.gb`; a raw reversed-Z difference above
  `depthThreshold` rejects the history. This catches surfaces uncovered by camera or object
  motion even without motion vectors.
- **Camera jump**: a reprojected position outside `[0,1]` or displaced by more than
  `maxReprojectionTexels` (in AO texels) rejects the history, so a teleport cannot drag in
  unrelated content.
- **History buffer invalid**: on the first frame, after the feature is re-enabled, after an AO
  resolution change, or on any pixel never accumulated, `meta.a == 0` forces a reset. The CPU
  side backs this with `FrameHistoryEntry::TemporalAO::valid` and imports the zero texture when
  no history exists.
- **Missing motion vectors**: when the View has no motion-vector pass, the
  `hasMotionVectors` constant is false and the pass relies on camera reprojection plus the
  depth disocclusion test. A motion vector with `|v| >= 1` (the MOT pass's "no valid previous
  position" encoding) also resets the pixel.

Sky pixels (the SSAO clear sentinel `g * b == 1`) bypass accumulation, keep the white clear
value, and write an invalid metadata marker.

The pass is limited to monoscopic views. In multiview rendering the SSAO 2D array stores one
eye per layer rather than a bent-normal layer, so the renderer skips temporal accumulation and
uses the un-accumulated SSAO buffer instead.

## 5. Performance

The pass is a single full-screen quad with five unfilterable texture fetches (current SSAO,
structure depth, history AO, history metadata, motion vectors) and one MRT write of three
attachments. There are no neighborhood loops or dependent texture taps. At 1080p this is well
under the 2 ms frame budget on mobile GPUs; the dominant cost is roughly three AO-resolution
loads plus two RGBA8-sized history loads, and the history textures persist across frames
rather than reallocating.
