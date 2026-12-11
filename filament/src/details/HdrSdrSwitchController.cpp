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

#include "details/HdrSdrSwitchController.h"

#include "ColorSpaceUtils.h"

#include <math/vec3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>

namespace filament::details {

namespace {

constexpr uint64_t FNV_OFFSET_BASIS = 1469598103934665603ULL;
constexpr uint64_t FNV_PRIME = 1099511628211ULL;
constexpr float MAX_LINEAR_SCENE_VALUE = 1.0e12f;

uint64_t alignUp(uint64_t value, uint64_t alignment) noexcept {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

float sanitizeChannel(float value) noexcept {
    if (!std::isfinite(value)) {
        return 0.0f;
    }
    return std::clamp(value, 0.0f, MAX_LINEAR_SCENE_VALUE);
}

float softShoulder(float value, float knee, float peak) noexcept {
    if (value <= knee) {
        return value;
    }

    const float span = peak - knee;
    if (span <= 0.0f) {
        return peak;
    }

    const float distance = value - knee;
    return knee + span * distance / (distance + span);
}

float luminanceRec709(const HdrSdrLinearColor& color) noexcept {
    return 0.2126730f * color.r + 0.7151520f * color.g + 0.0721750f * color.b;
}

uint64_t fnv1aBytes(uint64_t hash, const void* data, size_t size) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= FNV_PRIME;
    }
    return hash;
}

void appendScalar(uint64_t& hash, const void* value, size_t size) noexcept {
    hash = fnv1aBytes(hash, value, size);
}

} // namespace

HdrSdrSwitchConfig HdrSdrSwitchController::sanitizeConfig(
        const HdrSdrSwitchConfig& config, bool* wasModified) noexcept {
    HdrSdrSwitchConfig result = config;
    bool modified = false;

    if (result.width == 0 || result.width > 8192) {
        result.width = 1920;
        modified = true;
    }
    if (result.height == 0 || result.height > 8192) {
        result.height = 1080;
        modified = true;
    }
    if (result.lutSize < 16 || result.lutSize > MAX_LUT_SIZE) {
        result.lutSize = 256;
        modified = true;
    }

    if (!std::isfinite(result.exposureStops)) {
        result.exposureStops = 0.0f;
        modified = true;
    } else {
        const float clampedExposure = std::clamp(result.exposureStops, -16.0f, 16.0f);
        if (clampedExposure != result.exposureStops) {
            result.exposureStops = clampedExposure;
            modified = true;
        }
    }

    auto sanitizeCurve = [&](float knee, float peak, float defaultKnee,
            float defaultPeak) -> std::pair<float, float> {
        if (!std::isfinite(knee) || !std::isfinite(peak) || knee <= 0.0f ||
                peak <= knee + 1.0e-3f || peak > 1.0e4f) {
            modified = true;
            return {defaultKnee, defaultPeak};
        }
        return {knee, peak};
    };

    std::tie(result.sdrKnee, result.sdrPeakLinear) =
            sanitizeCurve(result.sdrKnee, result.sdrPeakLinear, 0.72f, 1.0f);
    std::tie(result.hdrKnee, result.hdrPeakLinear) =
            sanitizeCurve(result.hdrKnee, result.hdrPeakLinear, 1.0f, 10.0f);

    if (!std::isfinite(result.paperWhiteNits) || result.paperWhiteNits < 1.0f ||
            result.paperWhiteNits > 10000.0f) {
        result.paperWhiteNits = 100.0f;
        modified = true;
    }

    if (result.swapchainImageCount < 1 || result.swapchainImageCount > 8) {
        result.swapchainImageCount = 2;
        modified = true;
    }
    if (result.maxGpuBytes == 0) {
        result.maxGpuBytes = 128ULL * 1024ULL * 1024ULL;
        modified = true;
    }

    if (wasModified != nullptr) {
        *wasModified = modified;
    }
    return result;
}

HdrSdrSwitchController::HdrSdrSwitchController(HdrSdrSwitchConfig config)
        : mConfig(sanitizeConfig(config)) {
    mModeTemplates[static_cast<size_t>(HdrSdrMode::SDR)] =
            buildState(HdrSdrMode::SDR, 0, 0);
    mModeTemplates[static_cast<size_t>(HdrSdrMode::HDR)] =
            buildState(HdrSdrMode::HDR, 0, 0);
    mCurrent = instantiateState(HdrSdrMode::SDR, mRevision, 0);
    mCommittedBytes = mCurrent.generationBytes;
    mMemoryPeakBytes = mCommittedBytes;
}

HdrSdrSwitchController::ResourcePlan HdrSdrSwitchController::makeResourcePlan(
        HdrSdrMode mode) const noexcept {
    const uint32_t bytesPerPixel = mode == HdrSdrMode::HDR ? 8u : 4u;
    ResourcePlan plan;
    plan.colorTargetBytes = alignUp(
            static_cast<uint64_t>(mConfig.width) * mConfig.height * bytesPerPixel *
                    mConfig.swapchainImageCount,
            256);
    plan.lutBytes = alignUp(
            static_cast<uint64_t>(mConfig.lutSize) * 3u * sizeof(float), 64);
    plan.descriptorBytes = 256;
    plan.generationBytes = alignUp(
            plan.colorTargetBytes + plan.lutBytes + plan.descriptorBytes, 256);
    return plan;
}

HdrSdrPipelineState HdrSdrSwitchController::buildState(HdrSdrMode mode,
        uint64_t revision, uint64_t sequence) const noexcept {
    HdrSdrPipelineState state;
    state.revision = revision;
    state.switchSequence = sequence;
    state.mode = mode;
    state.width = mConfig.width;
    state.height = mConfig.height;
    state.lutSize = mConfig.lutSize;
    state.bytesPerPixel = mode == HdrSdrMode::HDR ? 8u : 4u;
    state.swapchainImageCount = mConfig.swapchainImageCount;
    state.exposureStops = mConfig.exposureStops;

    if (mode == HdrSdrMode::SDR) {
        state.knee = mConfig.sdrKnee;
        state.peakLinear = mConfig.sdrPeakLinear;
    } else {
        state.knee = mConfig.hdrKnee;
        state.peakLinear = mConfig.hdrPeakLinear;
    }
    state.paperWhiteNits = mConfig.paperWhiteNits;
    state.generationBytes = makeResourcePlan(mode).generationBytes;

    for (uint32_t index = 0; index < state.lutSize; ++index) {
        const float linearInput = LUT_INPUT_MAX *
                static_cast<float>(index) / static_cast<float>(state.lutSize - 1);
        const HdrSdrLinearColor neutral{linearInput, linearInput, linearInput};
        const HdrSdrLinearColor displayLinear =
                compressLinearColor(mode, mConfig, neutral);
        const HdrSdrEncodedColor encoded =
                encodeDisplayColor(mode, mConfig, displayLinear);
        state.lut[index] = encoded.r;
    }

    state.checksum = computeChecksum(state);
    state.valid = validateState(state);
    return state;
}

HdrSdrPipelineState HdrSdrSwitchController::instantiateState(HdrSdrMode mode,
        uint64_t revision, uint64_t sequence) const noexcept {
    HdrSdrPipelineState state =
            mModeTemplates[static_cast<size_t>(mode)];
    state.revision = revision;
    state.switchSequence = sequence;
    state.checksum = computeChecksum(state);
    state.valid = validateState(state);
    return state;
}

bool HdrSdrSwitchController::validateState(
        const HdrSdrPipelineState& state) const noexcept {
    if (state.lutSize < 16 || state.lutSize > MAX_LUT_SIZE) {
        return false;
    }
    if (state.width == 0 || state.height == 0 || state.generationBytes == 0) {
        return false;
    }
    if (state.mode != HdrSdrMode::SDR && state.mode != HdrSdrMode::HDR) {
        return false;
    }
    if (state.checksum != computeChecksum(state)) {
        return false;
    }

    for (uint32_t index = 0; index < state.lutSize; ++index) {
        const float value = state.lut[index];
        if (!std::isfinite(value) || value < 0.0f || value > 1.0f + 1.0e-6f) {
            return false;
        }
    }
    return true;
}

HdrSdrSwitchResult HdrSdrSwitchController::switchTo(HdrSdrMode mode,
        HdrSdrFault fault) noexcept {
    HdrSdrSwitchResult result;
    result.committedMemoryBytes = mCommittedBytes;
    result.stagedMemoryBytes = mStagedBytes;
    result.memoryPeakBytes = mMemoryPeakBytes;

    if (mode == mCurrent.mode) {
        result.status = HdrSdrSwitchStatus::Ok;
        return result;
    }

    const HdrSdrPipelineState candidate =
            instantiateState(mode, mRevision + 1, mSwitchCount + 1);
    const ResourcePlan plan = makeResourcePlan(mode);
    const uint64_t transientPeak = mCommittedBytes + plan.generationBytes;

    if (transientPeak > mConfig.maxGpuBytes) {
        result.status = HdrSdrSwitchStatus::BudgetExceeded;
        result.memoryPeakBytes = mMemoryPeakBytes;
        return result;
    }

    mStagedBytes = plan.generationBytes;
    mMemoryPeakBytes = std::max(mMemoryPeakBytes, transientPeak);
    result.stagedMemoryBytes = mStagedBytes;
    result.memoryPeakBytes = mMemoryPeakBytes;

    if (fault == HdrSdrFault::Prepare) {
        mStagedBytes = 0;
        result.status = HdrSdrSwitchStatus::PrepareFailed;
        result.stagedMemoryBytes = 0;
        return result;
    }

    if (!validateState(candidate) || fault == HdrSdrFault::Validate) {
        mStagedBytes = 0;
        result.status = HdrSdrSwitchStatus::ValidationFailed;
        result.stagedMemoryBytes = 0;
        return result;
    }

    if (fault == HdrSdrFault::Commit) {
        mStagedBytes = 0;
        result.status = HdrSdrSwitchStatus::CommitFailed;
        result.stagedMemoryBytes = 0;
        return result;
    }

    mPrevious = mCurrent;
    mHasPrevious = true;
    mCurrent = candidate;
    mCommittedBytes = plan.generationBytes;
    mStagedBytes = 0;
    ++mRevision;
    ++mSwitchCount;

    result.status = HdrSdrSwitchStatus::Ok;
    result.committedMemoryBytes = mCommittedBytes;
    result.stagedMemoryBytes = 0;
    result.memoryPeakBytes = mMemoryPeakBytes;
    return result;
}

HdrSdrSwitchResult HdrSdrSwitchController::revertToPrevious() noexcept {
    if (!mHasPrevious) {
        HdrSdrSwitchResult result;
        result.status = HdrSdrSwitchStatus::ValidationFailed;
        result.committedMemoryBytes = mCommittedBytes;
        result.memoryPeakBytes = mMemoryPeakBytes;
        return result;
    }
    return switchTo(mPrevious.mode);
}

float HdrSdrSwitchController::lutValue(uint32_t index) const noexcept {
    if (index >= mCurrent.lutSize) {
        return 0.0f;
    }
    return mCurrent.lut[index];
}

float HdrSdrSwitchController::sampleLut(float linearInput) const noexcept {
    if (mCurrent.lutSize == 0) {
        return 0.0f;
    }
    const float clampedInput = std::clamp(linearInput, 0.0f, LUT_INPUT_MAX);
    const float position = clampedInput / LUT_INPUT_MAX *
            static_cast<float>(mCurrent.lutSize - 1);
    const uint32_t lower = static_cast<uint32_t>(std::floor(position));
    const float fraction = position - static_cast<float>(lower);
    const uint32_t upper = std::min(lower + 1, mCurrent.lutSize - 1);
    return mCurrent.lut[lower] +
            (mCurrent.lut[upper] - mCurrent.lut[lower]) * fraction;
}

HdrSdrEncodedColor HdrSdrSwitchController::mapColor(HdrSdrMode mode,
        HdrSdrLinearColor linearColor) const noexcept {
    return mapColor(mode, mConfig, linearColor);
}

HdrSdrEncodedColor HdrSdrSwitchController::mapColor(HdrSdrMode mode,
        const HdrSdrSwitchConfig& config, HdrSdrLinearColor linearColor) noexcept {
    return encodeDisplayColor(mode, config, compressLinearColor(mode, config, linearColor));
}

HdrSdrLinearColor HdrSdrSwitchController::compressLinearColor(HdrSdrMode mode,
        const HdrSdrSwitchConfig& config, HdrSdrLinearColor linearColor) noexcept {
    HdrSdrLinearColor color{
        sanitizeChannel(linearColor.r),
        sanitizeChannel(linearColor.g),
        sanitizeChannel(linearColor.b),
    };

    const float exposure = std::exp2f(config.exposureStops);
    color.r *= exposure;
    color.g *= exposure;
    color.b *= exposure;

    const float knee = mode == HdrSdrMode::SDR ? config.sdrKnee : config.hdrKnee;
    const float peak = mode == HdrSdrMode::SDR ? config.sdrPeakLinear : config.hdrPeakLinear;
    const float luminance = luminanceRec709(color);
    if (luminance <= knee) {
        return color;
    }

    const float compressedLuminance = softShoulder(luminance, knee, peak);
    const float gain = compressedLuminance / luminance;
    return {
        color.r * gain,
        color.g * gain,
        color.b * gain,
    };
}

HdrSdrEncodedColor HdrSdrSwitchController::encodeDisplayColor(HdrSdrMode mode,
        const HdrSdrSwitchConfig& config,
        HdrSdrLinearColor displayLinearColor) noexcept {
    const math::float3 linear{
        displayLinearColor.r,
        displayLinearColor.g,
        displayLinearColor.b,
    };

    math::float3 encoded;
    if (mode == HdrSdrMode::SDR) {
        encoded = OETF_sRGB(linear);
    } else {
        encoded = OETF_PQ(linear * config.paperWhiteNits);
    }

    return {
        std::clamp(encoded.x, 0.0f, 1.0f),
        std::clamp(encoded.y, 0.0f, 1.0f),
        std::clamp(encoded.z, 0.0f, 1.0f),
    };
}

uint64_t HdrSdrSwitchController::computeChecksum(
        const HdrSdrPipelineState& state) noexcept {
    uint64_t hash = FNV_OFFSET_BASIS;
    appendScalar(hash, &state.revision, sizeof(state.revision));
    appendScalar(hash, &state.switchSequence, sizeof(state.switchSequence));
    appendScalar(hash, &state.mode, sizeof(state.mode));
    appendScalar(hash, &state.width, sizeof(state.width));
    appendScalar(hash, &state.height, sizeof(state.height));
    appendScalar(hash, &state.lutSize, sizeof(state.lutSize));
    appendScalar(hash, &state.bytesPerPixel, sizeof(state.bytesPerPixel));
    appendScalar(hash, &state.swapchainImageCount, sizeof(state.swapchainImageCount));
    appendScalar(hash, &state.exposureStops, sizeof(state.exposureStops));
    appendScalar(hash, &state.knee, sizeof(state.knee));
    appendScalar(hash, &state.peakLinear, sizeof(state.peakLinear));
    appendScalar(hash, &state.paperWhiteNits, sizeof(state.paperWhiteNits));
    appendScalar(hash, &state.generationBytes, sizeof(state.generationBytes));
    hash = fnv1aBytes(hash, state.lut.data(),
            static_cast<size_t>(state.lutSize) * sizeof(float));
    return hash;
}

} // namespace filament::details
