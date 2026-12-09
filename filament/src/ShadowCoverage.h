/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef TNT_FILAMENT_SHADOWCOVERAGE_H
#define TNT_FILAMENT_SHADOWCOVERAGE_H

#include <filament/Box.h>

#include <utils/BitmaskEnum.h>
#include <utils/compiler.h>
#include <utils/Mutex.h>

#include <math/mat4.h>
#include <math/vec2.h>
#include <math/vec3.h>

#include <array>
#include <type_traits>

#include <stddef.h>
#include <stdint.h>

namespace filament {

/**
 * Observable reasons a shadow coverage calculation had to degrade or sanitize its inputs.
 *
 * The flags are deliberately sticky for one call: a caller can log or assert on any non-zero
 * status without having to inspect the resulting numbers. A result is still usable (finite)
 * whenever `valid` is true, even if it was produced by a fallback or by replaying the previous
 * frame's coverage.
 */
enum class ShadowCoverageStatus : uint32_t {
    OK                          = 0u,
    INVALID_VIEW                = 1u << 0u,
    INVALID_PROJECTION          = 1u << 1u,
    INVALID_LIGHT_DIRECTION     = 1u << 2u,
    INVALID_LIGHT_UP            = 1u << 3u,
    INVALID_SCENE_BOUNDS        = 1u << 4u,
    EMPTY_RECEIVERS             = 1u << 5u,
    EMPTY_CASTERS               = 1u << 6u,
    ZERO_SHADOW_MAP             = 1u << 7u,
    CLAMPED_FAR                 = 1u << 8u,
    CLAMPED_COORDINATES         = 1u << 9u,
    DEGENERATE_COVERAGE         = 1u << 10u,
    RECOVERED_FROM_HISTORY      = 1u << 11u,
    HYSTERESIS_APPLIED          = 1u << 12u,
    USED_FALLBACK               = 1u << 13u,
};

} // namespace filament

template<>
struct utils::EnableBitMaskOperators<filament::ShadowCoverageStatus> : std::true_type {};

namespace filament {

/**
 * Tuning for `ShadowCoverage`.
 *
 * `referenceAspect` is the aspect ratio whose horizontal coverage every screen must at least
 * receive. Filament cameras normally keep the vertical field of view fixed, so normalizing the
 * horizontal extent to this reference makes portrait phones see the same world-space shadow
 * coverage as landscape desktops without changing vertical coverage.
 */
struct ShadowCoverageConfig {
    // Minimum horizontal coverage, expressed as width / height. Portrait screens are widened
    // to this reference; wider screens keep their native (larger) horizontal coverage.
    float referenceAspect = 16.0f / 9.0f;

    // Expand the camera frustum by this many shadow-map texels. This covers the one-texel atlas
    // border and the filter footprint at screen edges.
    uint32_t edgeGuardTexels = 2u;

    // Extra proportional frustum expansion. Keeps grazing/edge-on views from collapsing the
    // intersection to a sliver even when the shadow map is very small.
    float edgeGuardNdc = 0.01f;

    // Minimum relative and absolute extent of the final light-space coverage rectangle.
    float minCoverageFraction = 0.005f;
    float minCoverageWorld = 0.001f;

    // Any camera far distance above this value is treated as an invalid/unsafe clip distance and
    // clamped. This prevents reciprocal and projection math from producing infinities.
    float maxFarDistance = 1e7f;

    // Any frustum corner farther than this from the origin is clamped out of the coverage.
    float maxWorldCoordinate = 1e9f;

    // Shadow-map dimension used when the caller supplies zero (or no useful) dimension.
    uint16_t fallbackShadowMapDimension = 256u;

    // Fraction of a shrink that is allowed per call. 1 = exact coverage, 0 = frozen. Expansions
    // are always applied immediately; this only slows down shrinking so a moving camera cannot
    // make shadows pop out of existence.
    float shrinkFraction = 0.20f;
};

/**
 * Input for one camera/cascade coverage calculation.
 *
 * The matrices are in Filament's usual convention: `view` maps world to view space and
 * `projection` is the culling projection (view to clip). `lightUp` should match the up vector
 * used by the directional light view matrix (usually the camera's world-space X axis).
 */
struct ShadowCoverageInput {
    math::mat4f view{};
    math::mat4f projection{};
    math::float3 lightDirection{};
    math::float3 lightUp{};
    math::float3 cameraPosition{};

    // World-space scene bounds. Empty/invalid bounds are tolerated and reported.
    Aabb receivers{};
    Aabb casters{};

    // Camera clip distances (positive) and full shadow-map texture dimension.
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
    uint16_t shadowMapDimension = 1024u;

    // Selects a fixed history slot. Different cascades/lights must use different slots.
    uint32_t historySlot = 0u;
    uint64_t frame = 0u;
};

/**
 * Result of a coverage calculation.
 *
 * `coverageProjection` is a sanitized, aspect-normalized, edge-guarded version of the camera
 * projection. `lightSpaceBounds` is the world-space coverage rectangle transformed into light
 * space (x/y are the focus rectangle, z is the receiver/caster depth range). `worldBounds` is
 * the corresponding world-space AABB. All published numbers are finite when `valid` is true.
 */
struct ShadowCoverageResult {
    bool valid = false;
    ShadowCoverageStatus status = ShadowCoverageStatus::OK;

    math::mat4f lightView{};
    math::mat4f coverageProjection{};

    Aabb worldBounds{};
    Aabb lightSpaceBounds{};

    float nearPlane = 0.1f;
    float farPlane = 100.0f;
    float aspectScale = 1.0f;
    float texelWorldSize = 0.0f;

    uint32_t historySlot = 0u;
    uint64_t frame = 0u;

    bool degraded() const noexcept {
        return status != ShadowCoverageStatus::OK;
    }

    bool has(ShadowCoverageStatus flag) const noexcept {
        return !!(status & flag);
    }
};

/**
 * Fixed-capacity shadow coverage calculator.
 *
 * The component is intended to be called once per camera/cascade before submitting shadow work.
 * It owns no per-light storage and allocates neither heap memory nor variable-length buffers:
 * all history lives in a fixed array of `MAX_HISTORY_SLOTS` entries. This keeps its footprint
 * independent of the number of lights in the scene.
 *
 * Threading: `compute()`, `getLastResult()`, `setConfig()`, `reset()` and `getStats()` all use
 * the same internal mutex. Concurrent calls therefore never race, and a render thread can read
 * the last published result while an update thread computes the next one. `computeStateless()`
 * is additionally safe to call concurrently with any number of readers because it touches no
 * member state.
 */
class ShadowCoverage {
public:
    static constexpr size_t MAX_HISTORY_SLOTS = 8u;

    // A hard, compile-time cap on the per-component storage. There are only two matrices, two
    // AABBs and a handful of scalars per slot; changing this should trigger this assertion.
    static constexpr size_t MAX_BYTES = 4096u;

    ShadowCoverage() noexcept;
    explicit ShadowCoverage(ShadowCoverageConfig config) noexcept;

    ShadowCoverage(ShadowCoverage const&) = delete;
    ShadowCoverage& operator=(ShadowCoverage const&) = delete;

    void setConfig(ShadowCoverageConfig config) noexcept;
    ShadowCoverageConfig getConfig() const noexcept;

    /**
     * Compute coverage and update the selected history slot.
     *
     * On invalid inputs, the previous result for the slot is replayed (when available), or a
     * finite fallback is generated. The returned status always describes what happened.
     */
    ShadowCoverageResult compute(ShadowCoverageInput const& input) noexcept;

    /**
     * Pure variant with no history. Safe to call from multiple threads concurrently; useful
     * when the caller already owns temporal state or only needs a one-shot conservative bound.
     */
    static ShadowCoverageResult computeStateless(ShadowCoverageInput const& input,
            ShadowCoverageConfig const& config) noexcept;

    /**
     * Copy the last result for `historySlot`. Returns a default (invalid) result if the slot has
     * never been computed. Safe to call concurrently with compute().
     */
    ShadowCoverageResult getLastResult(uint32_t historySlot) const noexcept;

    void reset() noexcept;

    struct Stats {
        uint64_t calls = 0u;
        uint64_t degradedCalls = 0u;
        uint64_t recoveredCalls = 0u;
        uint64_t zeroShadowMapCalls = 0u;
        uint64_t clampedFarCalls = 0u;
        uint64_t invalidMatrixCalls = 0u;
        uint32_t historySlotsUsed = 0u;
    };

    Stats getStats() const noexcept;

    static const char* statusName(ShadowCoverageStatus status) noexcept;

private:
    struct HistorySlot {
        bool valid = false;
        ShadowCoverageResult result{};
    };

    ShadowCoverageResult computeLocked(ShadowCoverageInput const& input,
            ShadowCoverageConfig const& config, Stats& stats) noexcept UTILS_REQUIRES(mMutex);

    mutable utils::Mutex mMutex;
    ShadowCoverageConfig mConfig UTILS_GUARDED_BY(mMutex);
    std::array<HistorySlot, MAX_HISTORY_SLOTS> mHistory UTILS_GUARDED_BY(mMutex);
    Stats mStats UTILS_GUARDED_BY(mMutex);
};

static_assert(sizeof(ShadowCoverage) <= ShadowCoverage::MAX_BYTES,
        "ShadowCoverage exceeded its fixed storage budget");

} // namespace filament

#endif // TNT_FILAMENT_SHADOWCOVERAGE_H
