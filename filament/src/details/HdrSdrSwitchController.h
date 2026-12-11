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

#ifndef TNT_FILAMENT_DETAILS_HDR_SDR_SWITCH_CONTROLLER_H
#define TNT_FILAMENT_DETAILS_HDR_SDR_SWITCH_CONTROLLER_H

#include <array>
#include <cstdint>

namespace filament::details {

/**
 * Display mode selected by an HDR/SDR switch.
 */
enum class HdrSdrMode : uint8_t {
    SDR = 0,
    HDR = 1,
};

/**
 * Result of an atomic HDR/SDR mode switch.
 */
enum class HdrSdrSwitchStatus : uint8_t {
    Ok = 0,
    BudgetExceeded,
    PrepareFailed,
    ValidationFailed,
    CommitFailed,
};

/**
 * Optional fault injected into one switch transaction. The unit and
 * validation tests use this to exercise rollback paths without a GPU.
 */
enum class HdrSdrFault : uint8_t {
    None = 0,
    Prepare,
    Validate,
    Commit,
};

/**
 * Sanitized configuration for one display-mode switch coordinator.
 *
 * The byte budget is an upper bound for the switch working set accounted by
 * the controller: the current generation plus the staged generation. A real
 * backend can register its swapchain, LUT and staging allocations through the
 * same accounting boundary.
 */
struct HdrSdrSwitchConfig {
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t lutSize = 256;
    float exposureStops = 0.0f;

    // SDR display-linear shoulder. Values at or below sdrKnee are unchanged.
    float sdrKnee = 0.72f;
    float sdrPeakLinear = 1.0f;

    // HDR display-linear shoulder in multiples of paper-white luminance.
    // The default peak is 1000 nits when paperWhiteNits is 100.
    float hdrKnee = 1.0f;
    float hdrPeakLinear = 10.0f;
    float paperWhiteNits = 100.0f;

    uint32_t swapchainImageCount = 2;
    uint64_t maxGpuBytes = 128ULL * 1024ULL * 1024ULL;
};

/**
 * Linear-light RGB sample. Values above one are valid HDR scene radiance.
 */
struct HdrSdrLinearColor {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

/**
 * Encoded display signal in [0, 1]. SDR uses sRGB transfer; HDR uses PQ.
 */
struct HdrSdrEncodedColor {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

/**
 * Immutable color and resource description committed after a successful
 * switch. Every switch builds this value from the fixed configuration and the
 * requested mode; it never transforms the previously committed output.
 */
struct HdrSdrPipelineState {
    uint64_t revision = 0;
    uint64_t switchSequence = 0;
    HdrSdrMode mode = HdrSdrMode::SDR;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t lutSize = 0;
    uint32_t bytesPerPixel = 0;
    uint32_t swapchainImageCount = 0;

    float exposureStops = 0.0f;
    float knee = 0.0f;
    float peakLinear = 0.0f;
    float paperWhiteNits = 0.0f;

    uint64_t generationBytes = 0;
    uint64_t checksum = 0;
    bool valid = false;

    // Complete scalar transfer LUT for the active mode. The grid covers
    // [0, kLutInputMax] in linear scene units.
    std::array<float, 1024> lut{};
};

struct HdrSdrSwitchResult {
    HdrSdrSwitchStatus status = HdrSdrSwitchStatus::Ok;
    uint64_t committedMemoryBytes = 0;
    uint64_t stagedMemoryBytes = 0;
    uint64_t memoryPeakBytes = 0;
};

/**
 * Coordinates deterministic HDR/SDR display-mode switches.
 *
 * The controller is the single source of truth for the active color pipeline.
 * A switch is a transaction: build and validate a complete candidate state,
 * reserve the staged resource budget, then atomically replace the committed
 * state. Any preparation, validation, budget or commit failure releases the
 * staged generation and leaves the previous state untouched.
 *
 * Color conversion is stateless with respect to switch history. Repeated
 * switches recompute the same pipeline from the same configuration, so 50 or
 * 500 alternations cannot add gamma, exposure, clipping or rounding error.
 * The highlight rolloff uses one luminance-derived gain for all channels,
 * preserving neutrality and chromaticity while replacing hard clamping with
 * a smooth, strictly ordered shoulder.
 *
 * This controller is intentionally single-threaded. The owner must serialize
 * switchTo() with frame submission and backend resource replacement, matching
 * the renderer's control/render-thread boundary.
 */
class HdrSdrSwitchController {
public:
    static constexpr uint32_t MAX_LUT_SIZE = 1024;
    static constexpr float LUT_INPUT_MAX = 4096.0f;

    explicit HdrSdrSwitchController(HdrSdrSwitchConfig config = {});

    HdrSdrSwitchController(const HdrSdrSwitchController&) = delete;
    HdrSdrSwitchController& operator=(const HdrSdrSwitchController&) = delete;

    /**
     * Validates and clamps configuration values. Non-finite or impossible
     * values are replaced with safe defaults.
     */
    static HdrSdrSwitchConfig sanitizeConfig(const HdrSdrSwitchConfig& config,
            bool* wasModified = nullptr) noexcept;

    const HdrSdrSwitchConfig& getConfig() const noexcept { return mConfig; }

    /**
     * Builds, reserves, validates and commits the requested mode. A fault is
     * consumed only by this call and is intended for failure-injection tests.
     */
    HdrSdrSwitchResult switchTo(HdrSdrMode mode,
            HdrSdrFault fault = HdrSdrFault::None) noexcept;

    /**
     * Switches back to the mode captured before the latest successful switch.
     */
    HdrSdrSwitchResult revertToPrevious() noexcept;

    const HdrSdrPipelineState& currentState() const noexcept { return mCurrent; }
    const HdrSdrPipelineState* previousState() const noexcept {
        return mHasPrevious ? &mPrevious : nullptr;
    }

    uint64_t switchCount() const noexcept { return mSwitchCount; }
    uint64_t revision() const noexcept { return mRevision; }
    uint64_t memoryPeakBytes() const noexcept { return mMemoryPeakBytes; }
    uint64_t committedMemoryBytes() const noexcept { return mCommittedBytes; }
    uint64_t stagedMemoryBytes() const noexcept { return mStagedBytes; }

    /**
     * Evaluates the complete reference color transform for one mode. This is
     * independent of the controller's current mode and therefore can compare
     * different switching paths ending in the same mode.
     */
    HdrSdrEncodedColor mapColor(HdrSdrMode mode,
            HdrSdrLinearColor linearColor) const noexcept;

    /** Stateless reference transform using an explicit configuration. */
    static HdrSdrEncodedColor mapColor(HdrSdrMode mode,
            const HdrSdrSwitchConfig& config,
            HdrSdrLinearColor linearColor) noexcept;

    HdrSdrEncodedColor mapCurrentColor(HdrSdrLinearColor linearColor) const noexcept {
        return mapColor(mCurrent.mode, linearColor);
    }

    /** Returns the active LUT entry at index in [0, currentState().lutSize). */
    float lutValue(uint32_t index) const noexcept;

    /** Linear interpolation in the active LUT's scene-linear input grid. */
    float sampleLut(float linearInput) const noexcept;

    /**
     * Applies exposure and the luminance-preserving highlight shoulder. The
     * returned color is display-linear in the mode's normalized units.
     */
    static HdrSdrLinearColor compressLinearColor(
            HdrSdrMode mode, const HdrSdrSwitchConfig& config,
            HdrSdrLinearColor linearColor) noexcept;

    /** Encodes display-linear color using the mode transfer function. */
    static HdrSdrEncodedColor encodeDisplayColor(
            HdrSdrMode mode, const HdrSdrSwitchConfig& config,
            HdrSdrLinearColor displayLinearColor) noexcept;

    static uint64_t computeChecksum(const HdrSdrPipelineState& state) noexcept;

private:
    struct ResourcePlan {
        uint64_t colorTargetBytes = 0;
        uint64_t lutBytes = 0;
        uint64_t descriptorBytes = 0;
        uint64_t generationBytes = 0;
    };

    ResourcePlan makeResourcePlan(HdrSdrMode mode) const noexcept;
    HdrSdrPipelineState buildState(HdrSdrMode mode, uint64_t revision,
            uint64_t sequence) const noexcept;
    HdrSdrPipelineState instantiateState(HdrSdrMode mode, uint64_t revision,
            uint64_t sequence) const noexcept;
    bool validateState(const HdrSdrPipelineState& state) const noexcept;

    HdrSdrSwitchConfig mConfig;
    std::array<HdrSdrPipelineState, 2> mModeTemplates{};
    HdrSdrPipelineState mCurrent;
    HdrSdrPipelineState mPrevious;
    bool mHasPrevious = false;

    uint64_t mRevision = 1;
    uint64_t mSwitchCount = 0;
    uint64_t mCommittedBytes = 0;
    uint64_t mStagedBytes = 0;
    uint64_t mMemoryPeakBytes = 0;
};

} // namespace filament::details

#endif // TNT_FILAMENT_DETAILS_HDR_SDR_SWITCH_CONTROLLER_H
