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

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace filament::details;

namespace {

using Clock = std::chrono::steady_clock;

uint64_t nowNanoseconds() noexcept {
    return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                    Clock::now().time_since_epoch())
                    .count());
}

template <typename Function>
double measureNanosecondsPerSwitch(uint32_t iterations, uint64_t& checksum,
        Function&& function) {
    const uint64_t start = nowNanoseconds();
    for (uint32_t index = 0; index < iterations; ++index) {
        checksum += function(index);
    }
    const uint64_t elapsed = nowNanoseconds() - start;
    return static_cast<double>(elapsed) / static_cast<double>(iterations);
}

HdrSdrMode modeForIteration(uint32_t index) noexcept {
    return index % 2 == 0 ? HdrSdrMode::HDR : HdrSdrMode::SDR;
}

/**
 * Representative baseline switch path: every switch allocates a fresh LUT
 * and staging buffer, then rebuilds the complete transfer table. The fixed
 * controller performs the same deterministic color work but keeps the
 * transaction state and fixed accounting outside per-switch heap lifetimes.
 */
class LegacySwitchBaseline {
public:
    explicit LegacySwitchBaseline(const HdrSdrSwitchConfig& config)
            : mConfig(config) {}

    uint64_t switchTo(HdrSdrMode mode) {
        const uint32_t lutSize = mConfig.lutSize;
        const uint32_t bytesPerPixel = mode == HdrSdrMode::HDR ? 8u : 4u;
        const size_t stagingBytes = static_cast<size_t>(mConfig.width) *
                mConfig.height * bytesPerPixel * mConfig.swapchainImageCount +
                static_cast<size_t>(lutSize) * 3u * sizeof(float);

        std::vector<float> lut(lutSize);
        std::vector<unsigned char> staging(stagingBytes);

        for (uint32_t index = 0; index < lutSize; ++index) {
            const float linearInput = HdrSdrSwitchController::LUT_INPUT_MAX *
                    static_cast<float>(index) / static_cast<float>(lutSize - 1);
            const HdrSdrLinearColor neutral{linearInput, linearInput, linearInput};
            const HdrSdrLinearColor displayLinear =
                    HdrSdrSwitchController::compressLinearColor(mode, mConfig, neutral);
            const HdrSdrEncodedColor encoded =
                    HdrSdrSwitchController::encodeDisplayColor(mode, mConfig, displayLinear);
            lut[index] = encoded.r;
        }

        uint64_t checksum = static_cast<uint64_t>(mode) * 0x9e3779b97f4a7c15ULL;
        for (float value : lut) {
            uint32_t bits;
            __builtin_memcpy(&bits, &value, sizeof(bits));
            checksum ^= static_cast<uint64_t>(bits) +
                    0x9e3779b97f4a7c15ULL + (checksum << 6) + (checksum >> 2);
        }
        for (size_t index = 0; index < staging.size(); index += 4096) {
            checksum ^= staging[index];
        }
        return checksum;
    }

private:
    HdrSdrSwitchConfig mConfig;
};

bool lutMatches(const HdrSdrPipelineState& state,
        const std::array<float, HdrSdrSwitchController::MAX_LUT_SIZE>& expected) {
    for (uint32_t index = 0; index < state.lutSize; ++index) {
        if (std::fabs(state.lut[index] - expected[index]) > 1.0e-7f) {
            return false;
        }
    }
    return true;
}

} // namespace

int main() {
    constexpr uint32_t rounds = 3;
    constexpr uint32_t iterationsPerRound = 1000;
    constexpr double maxRatio = 1.3;

    HdrSdrSwitchConfig config;
    config.width = 64;
    config.height = 64;
    config.lutSize = 256;
    config.maxGpuBytes = 1024ULL * 1024ULL;

    HdrSdrSwitchController controller(config);
    const std::array<float, HdrSdrSwitchController::MAX_LUT_SIZE> initialSdrLut =
            controller.currentState().lut;

    std::vector<double> ratios;
    double controllerNsTotal = 0.0;
    double baselineNsTotal = 0.0;
    uint64_t controllerChecksum = 0;
    uint64_t baselineChecksum = 0;

    for (uint32_t round = 0; round < rounds; ++round) {
        const double controllerNs = measureNanosecondsPerSwitch(
                iterationsPerRound, controllerChecksum, [&](uint32_t index) -> uint64_t {
                    const HdrSdrMode mode = modeForIteration(index);
                    const HdrSdrSwitchResult result = controller.switchTo(mode);
                    return static_cast<uint64_t>(result.status) +
                            controller.currentState().checksum;
                });

        LegacySwitchBaseline baseline(config);
        const double baselineNs = measureNanosecondsPerSwitch(
                iterationsPerRound, baselineChecksum, [&](uint32_t index) -> uint64_t {
                    return baseline.switchTo(modeForIteration(index));
                });

        controllerNsTotal += controllerNs;
        baselineNsTotal += baselineNs;
        ratios.push_back(controllerNs / baselineNs);
    }

    std::sort(ratios.begin(), ratios.end());
    const double medianRatio = ratios[ratios.size() / 2];
    const double controllerNs = controllerNsTotal / rounds;
    const double baselineNs = baselineNsTotal / rounds;
    const bool deterministic = lutMatches(controller.currentState(), initialSdrLut) &&
            controller.switchCount() == rounds * iterationsPerRound;
    const bool memoryWithinLimit = controller.memoryPeakBytes() <= config.maxGpuBytes;
    const bool finiteTiming = std::isfinite(controllerNs) && std::isfinite(baselineNs) &&
            controllerNs > 0.0 && baselineNs > 0.0;
    const bool performancePass = medianRatio <= maxRatio;
    const bool pass = deterministic && memoryWithinLimit && finiteTiming && performancePass;

    std::printf("HdrSdrSwitchBench: controller_ns_per_switch=%.3f "
                "baseline_ns_per_switch=%.3f median_ratio=%.3f limit=%.2f "
                "switches=%u memory_peak_bytes=%llu deterministic=%d "
                "controller_checksum=0x%016llx baseline_checksum=0x%016llx\n",
            controllerNs, baselineNs, medianRatio, maxRatio,
            rounds * iterationsPerRound,
            static_cast<unsigned long long>(controller.memoryPeakBytes()),
            deterministic ? 1 : 0,
            static_cast<unsigned long long>(controllerChecksum),
            static_cast<unsigned long long>(baselineChecksum));
    std::printf("HdrSdrSwitchBench: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
