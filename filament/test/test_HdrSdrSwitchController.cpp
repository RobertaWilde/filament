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

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

using namespace filament::details;

namespace {

HdrSdrSwitchConfig makeTestConfig(uint64_t maxGpuBytes = 16ULL * 1024ULL * 1024ULL) {
    HdrSdrSwitchConfig config;
    config.width = 64;
    config.height = 64;
    config.lutSize = 256;
    config.maxGpuBytes = maxGpuBytes;
    return config;
}

void expectColorNear(const HdrSdrEncodedColor& actual,
        const HdrSdrEncodedColor& expected, float tolerance = 1.0e-6f) {
    EXPECT_NEAR(actual.r, expected.r, tolerance);
    EXPECT_NEAR(actual.g, expected.g, tolerance);
    EXPECT_NEAR(actual.b, expected.b, tolerance);
}

void expectLutEqual(const HdrSdrPipelineState& actual,
        const std::array<float, HdrSdrSwitchController::MAX_LUT_SIZE>& expected) {
    for (uint32_t index = 0; index < actual.lutSize; ++index) {
        EXPECT_FLOAT_EQ(actual.lut[index], expected[index]) << "lut index=" << index;
    }
}

float srgbEncodeReference(float linear) noexcept {
    const float clamped = std::clamp(linear, 0.0f, 1.0f);
    if (clamped <= 0.0031308f) {
        return 12.92f * clamped;
    }
    return 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
}

float pqEncodeReference(float linearNits) noexcept {
    const float normalized = std::clamp(linearNits, 0.0f, 10000.0f) / 10000.0f;
    const float n = 2610.0f / 4096.0f / 4.0f;
    const float m = 2523.0f / 4096.0f * 128.0f;
    const float c1 = 3424.0f / 4096.0f;
    const float c2 = 2413.0f / 4096.0f * 32.0f;
    const float c3 = 2392.0f / 4096.0f * 32.0f;
    const float g = std::pow(normalized, n);
    return std::pow((c1 + c2 * g) / (1.0f + c3 * g), m);
}

std::vector<HdrSdrLinearColor> referenceSamples() {
    return {
        {0.0f, 0.0f, 0.0f},
        {0.01f, 0.01f, 0.01f},
        {0.18f, 0.18f, 0.18f},
        {0.5f, 0.5f, 0.5f},
        {1.0f, 1.0f, 1.0f},
        {2.0f, 2.0f, 2.0f},
        {4.0f, 4.0f, 4.0f},
        {16.0f, 16.0f, 16.0f},
        {64.0f, 64.0f, 64.0f},
        {256.0f, 256.0f, 256.0f},
        {1024.0f, 1024.0f, 1024.0f},
        {1.2f, 0.8f, 0.4f},
        {3.0f, 1.0f, 0.2f},
        {10.0f, 2.0f, 0.5f},
        {100.0f, 20.0f, 5.0f},
    };
}

} // namespace

TEST(HdrSdrSwitchController, LowDynamicRangeTransferMatchesFilamentReferenceMath) {
    const HdrSdrSwitchConfig config = makeTestConfig();

    const HdrSdrEncodedColor sdr =
            HdrSdrSwitchController::encodeDisplayColor(HdrSdrMode::SDR, config,
                    HdrSdrLinearColor{0.18f, 0.18f, 0.18f});
    EXPECT_NEAR(sdr.r, srgbEncodeReference(0.18f), 1.0e-6f);
    EXPECT_FLOAT_EQ(sdr.r, sdr.g);
    EXPECT_FLOAT_EQ(sdr.g, sdr.b);

    // At 0.18 display-linear units with 100 nits paper white, the HDR path
    // sends 18 nits through the same PQ OETF used by ColorSpaceUtils.
    const HdrSdrEncodedColor hdr =
            HdrSdrSwitchController::encodeDisplayColor(HdrSdrMode::HDR, config,
                    HdrSdrLinearColor{0.18f, 0.18f, 0.18f});
    EXPECT_NEAR(hdr.r, pqEncodeReference(18.0f), 2.0e-6f);
    EXPECT_FLOAT_EQ(hdr.r, hdr.g);
    EXPECT_FLOAT_EQ(hdr.g, hdr.b);
}

TEST(HdrSdrSwitchController, DifferentSwitchPathsEndWithIdenticalModeState) {
    const HdrSdrSwitchConfig config = makeTestConfig();

    HdrSdrSwitchController sdrReference(config);
    HdrSdrSwitchController hdrReference(config);
    ASSERT_EQ(hdrReference.switchTo(HdrSdrMode::HDR).status,
            HdrSdrSwitchStatus::Ok);

    HdrSdrSwitchController pathA(config);
    ASSERT_EQ(pathA.switchTo(HdrSdrMode::HDR).status, HdrSdrSwitchStatus::Ok);
    ASSERT_EQ(pathA.switchTo(HdrSdrMode::SDR).status, HdrSdrSwitchStatus::Ok);
    ASSERT_EQ(pathA.switchTo(HdrSdrMode::HDR).status, HdrSdrSwitchStatus::Ok);

    HdrSdrSwitchController pathB(config);
    for (uint32_t index = 0; index < 5; ++index) {
        const HdrSdrMode mode = index % 2 == 0 ? HdrSdrMode::HDR : HdrSdrMode::SDR;
        ASSERT_EQ(pathB.switchTo(mode).status, HdrSdrSwitchStatus::Ok);
    }

    expectLutEqual(pathA.currentState(), hdrReference.currentState().lut);
    expectLutEqual(pathB.currentState(), hdrReference.currentState().lut);
    EXPECT_EQ(pathA.currentState().mode, HdrSdrMode::HDR);
    EXPECT_EQ(pathB.currentState().mode, HdrSdrMode::HDR);
    EXPECT_EQ(pathA.currentState().generationBytes,
            hdrReference.currentState().generationBytes);
    EXPECT_EQ(pathB.currentState().generationBytes,
            hdrReference.currentState().generationBytes);

    for (const HdrSdrLinearColor& sample : referenceSamples()) {
        expectColorNear(pathA.mapColor(HdrSdrMode::HDR, sample),
                hdrReference.mapColor(HdrSdrMode::HDR, sample));
        expectColorNear(pathB.mapColor(HdrSdrMode::HDR, sample),
                hdrReference.mapColor(HdrSdrMode::HDR, sample));
    }

    HdrSdrSwitchController roundTripPath(config);
    ASSERT_EQ(roundTripPath.switchTo(HdrSdrMode::HDR).status,
            HdrSdrSwitchStatus::Ok);
    ASSERT_EQ(roundTripPath.switchTo(HdrSdrMode::SDR).status,
            HdrSdrSwitchStatus::Ok);

    expectLutEqual(roundTripPath.currentState(), sdrReference.currentState().lut);
    EXPECT_EQ(roundTripPath.currentState().mode, HdrSdrMode::SDR);
    for (const HdrSdrLinearColor& sample : referenceSamples()) {
        expectColorNear(roundTripPath.mapColor(HdrSdrMode::SDR, sample),
                sdrReference.mapColor(HdrSdrMode::SDR, sample));
    }
}

TEST(HdrSdrSwitchController, FiftyAlternatingSwitchesDoNotAccumulateColorDrift) {
    const HdrSdrSwitchConfig config = makeTestConfig(1024ULL * 1024ULL);
    HdrSdrSwitchController controller(config);

    const std::array<float, HdrSdrSwitchController::MAX_LUT_SIZE> initialSdrLut =
            controller.currentState().lut;
    std::array<float, HdrSdrSwitchController::MAX_LUT_SIZE> baselineHdrLut{};

    for (uint32_t iteration = 0; iteration < 50; ++iteration) {
        const HdrSdrMode mode = iteration % 2 == 0 ? HdrSdrMode::HDR : HdrSdrMode::SDR;
        const HdrSdrSwitchResult result = controller.switchTo(mode);
        ASSERT_EQ(result.status, HdrSdrSwitchStatus::Ok) << "iteration=" << iteration;
        EXPECT_EQ(result.stagedMemoryBytes, 0u);

        if (mode == HdrSdrMode::HDR) {
            if (iteration == 0) {
                baselineHdrLut = controller.currentState().lut;
            } else {
                expectLutEqual(controller.currentState(), baselineHdrLut);
            }
        } else {
            expectLutEqual(controller.currentState(), initialSdrLut);
        }

        for (const HdrSdrLinearColor& sample : referenceSamples()) {
            const HdrSdrEncodedColor color = controller.mapCurrentColor(sample);
            EXPECT_TRUE(std::isfinite(color.r));
            EXPECT_TRUE(std::isfinite(color.g));
            EXPECT_TRUE(std::isfinite(color.b));
            EXPECT_GE(color.r, 0.0f);
            EXPECT_LE(color.r, 1.0f);
            EXPECT_GE(color.g, 0.0f);
            EXPECT_LE(color.g, 1.0f);
            EXPECT_GE(color.b, 0.0f);
            EXPECT_LE(color.b, 1.0f);
        }
    }

    EXPECT_EQ(controller.switchCount(), 50u);
    EXPECT_EQ(controller.currentState().mode, HdrSdrMode::SDR);
    expectLutEqual(controller.currentState(), initialSdrLut);
    EXPECT_LE(controller.memoryPeakBytes(), config.maxGpuBytes);
    EXPECT_EQ(controller.stagedMemoryBytes(), 0u);
}

TEST(HdrSdrSwitchController, HighlightGradientRemainsOrderedAndDetailed) {
    const HdrSdrSwitchConfig config = makeTestConfig();
    const float highlightInputs[] = {
        1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 12.0f,
        16.0f, 20.0f, 24.0f, 32.0f, 48.0f, 64.0f, 96.0f, 128.0f,
        192.0f, 256.0f, 384.0f, 512.0f, 768.0f, 1024.0f,
    };

    for (const HdrSdrMode mode : {HdrSdrMode::SDR, HdrSdrMode::HDR}) {
        float previous = -1.0f;
        float minimumStep = std::numeric_limits<float>::infinity();
        for (float input : highlightInputs) {
            const HdrSdrEncodedColor color = HdrSdrSwitchController::mapColor(
                    mode, config, HdrSdrLinearColor{input, input, input});
            EXPECT_TRUE(std::isfinite(color.r));
            EXPECT_GE(color.r, 0.0f);
            EXPECT_LE(color.r, 1.0f);
            EXPECT_FLOAT_EQ(color.r, color.g);
            EXPECT_FLOAT_EQ(color.g, color.b);
            if (previous >= 0.0f) {
                const float step = color.r - previous;
                EXPECT_GT(step, 0.0f) << "mode=" << static_cast<int>(mode)
                                       << " input=" << input;
                minimumStep = std::min(minimumStep, step);
            }
            previous = color.r;
        }
        EXPECT_GT(minimumStep, 1.0e-7f);
    }

    // The old hard-clip path maps every value above one to the same SDR code.
    const float clippedA = srgbEncodeReference(std::min(20.0f, 1.0f));
    const float clippedB = srgbEncodeReference(std::min(20.5f, 1.0f));
    EXPECT_FLOAT_EQ(clippedA, clippedB);

    const HdrSdrEncodedColor detailedA = HdrSdrSwitchController::mapColor(
            HdrSdrMode::SDR, config, HdrSdrLinearColor{20.0f, 20.0f, 20.0f});
    const HdrSdrEncodedColor detailedB = HdrSdrSwitchController::mapColor(
            HdrSdrMode::SDR, config, HdrSdrLinearColor{20.5f, 20.5f, 20.5f});
    EXPECT_GT(detailedB.r - detailedA.r, 1.0e-5f);
}

TEST(HdrSdrSwitchController, MemoryBudgetBlocksSwitchAndPeakIsFixed) {
    HdrSdrSwitchConfig tightConfig = makeTestConfig(100000);
    HdrSdrSwitchController tightController(tightConfig);
    const uint64_t initialBytes = tightController.committedMemoryBytes();
    EXPECT_EQ(initialBytes, 36096u);

    const HdrSdrSwitchResult rejected = tightController.switchTo(HdrSdrMode::HDR);
    EXPECT_EQ(rejected.status, HdrSdrSwitchStatus::BudgetExceeded);
    EXPECT_EQ(tightController.currentState().mode, HdrSdrMode::SDR);
    EXPECT_EQ(tightController.switchCount(), 0u);
    EXPECT_EQ(tightController.committedMemoryBytes(), initialBytes);
    EXPECT_EQ(tightController.stagedMemoryBytes(), 0u);
    EXPECT_LE(tightController.memoryPeakBytes(), tightConfig.maxGpuBytes);

    HdrSdrSwitchConfig exactConfig = makeTestConfig(104960);
    HdrSdrSwitchController controller(exactConfig);
    const HdrSdrSwitchResult hdr = controller.switchTo(HdrSdrMode::HDR);
    ASSERT_EQ(hdr.status, HdrSdrSwitchStatus::Ok);
    EXPECT_EQ(controller.memoryPeakBytes(), 104960u);
    EXPECT_LE(controller.memoryPeakBytes(), exactConfig.maxGpuBytes);

    for (uint32_t iteration = 0; iteration < 50; ++iteration) {
        const HdrSdrMode mode = iteration % 2 == 0 ? HdrSdrMode::SDR : HdrSdrMode::HDR;
        const HdrSdrSwitchResult result = controller.switchTo(mode);
        ASSERT_EQ(result.status, HdrSdrSwitchStatus::Ok);
        EXPECT_LE(controller.memoryPeakBytes(), exactConfig.maxGpuBytes);
    }
    EXPECT_EQ(controller.memoryPeakBytes(), 104960u);
}

TEST(HdrSdrSwitchController, FailedPreparationValidationOrCommitRollsBack) {
    const HdrSdrSwitchConfig config = makeTestConfig();
    const HdrSdrFault faults[] = {
        HdrSdrFault::Prepare,
        HdrSdrFault::Validate,
        HdrSdrFault::Commit,
    };
    const HdrSdrSwitchStatus expected[] = {
        HdrSdrSwitchStatus::PrepareFailed,
        HdrSdrSwitchStatus::ValidationFailed,
        HdrSdrSwitchStatus::CommitFailed,
    };

    for (uint32_t caseIndex = 0; caseIndex < 3; ++caseIndex) {
        HdrSdrSwitchController controller(config);
        const HdrSdrPipelineState initial = controller.currentState();
        const std::array<float, HdrSdrSwitchController::MAX_LUT_SIZE> initialLut =
                initial.lut;

        const HdrSdrSwitchResult failed =
                controller.switchTo(HdrSdrMode::HDR, faults[caseIndex]);
        EXPECT_EQ(failed.status, expected[caseIndex]);
        EXPECT_EQ(controller.currentState().mode, HdrSdrMode::SDR);
        EXPECT_EQ(controller.currentState().checksum, initial.checksum);
        expectLutEqual(controller.currentState(), initialLut);
        EXPECT_EQ(controller.switchCount(), 0u);
        EXPECT_EQ(controller.revision(), 1u);
        EXPECT_EQ(controller.committedMemoryBytes(), initial.generationBytes);
        EXPECT_EQ(controller.stagedMemoryBytes(), 0u);

        const HdrSdrSwitchResult retry = controller.switchTo(HdrSdrMode::HDR);
        ASSERT_EQ(retry.status, HdrSdrSwitchStatus::Ok);
        EXPECT_EQ(controller.currentState().mode, HdrSdrMode::HDR);
        EXPECT_EQ(controller.switchCount(), 1u);
    }

    HdrSdrSwitchController controller(config);
    const HdrSdrSwitchResult noPrevious = controller.revertToPrevious();
    EXPECT_EQ(noPrevious.status, HdrSdrSwitchStatus::ValidationFailed);
    EXPECT_EQ(controller.currentState().mode, HdrSdrMode::SDR);
}

TEST(HdrSdrSwitchController, RevertReturnsToPreviousCommittedMode) {
    const HdrSdrSwitchConfig config = makeTestConfig();
    HdrSdrSwitchController controller(config);
    const auto initialLut = controller.currentState().lut;

    ASSERT_EQ(controller.switchTo(HdrSdrMode::HDR).status, HdrSdrSwitchStatus::Ok);
    ASSERT_NE(controller.currentState().mode, HdrSdrMode::SDR);

    const HdrSdrSwitchResult reverted = controller.revertToPrevious();
    ASSERT_EQ(reverted.status, HdrSdrSwitchStatus::Ok);
    EXPECT_EQ(controller.currentState().mode, HdrSdrMode::SDR);
    expectLutEqual(controller.currentState(), initialLut);
    EXPECT_NE(controller.previousState(), nullptr);
    EXPECT_EQ(controller.previousState()->mode, HdrSdrMode::HDR);
}

TEST(HdrSdrSwitchController, InvalidConfigurationIsSanitizedAndStaysFinite) {
    HdrSdrSwitchConfig config;
    config.width = 0;
    config.height = 20000;
    config.lutSize = 7;
    config.exposureStops = std::numeric_limits<float>::quiet_NaN();
    config.sdrKnee = std::numeric_limits<float>::infinity();
    config.sdrPeakLinear = 0.1f;
    config.hdrKnee = -1.0f;
    config.hdrPeakLinear = 0.5f;
    config.paperWhiteNits = -100.0f;
    config.swapchainImageCount = 64;
    config.maxGpuBytes = 0;

    bool modified = false;
    const HdrSdrSwitchConfig sanitized =
            HdrSdrSwitchController::sanitizeConfig(config, &modified);
    EXPECT_TRUE(modified);
    EXPECT_GE(sanitized.width, 1u);
    EXPECT_LE(sanitized.width, 8192u);
    EXPECT_GE(sanitized.height, 1u);
    EXPECT_LE(sanitized.height, 8192u);
    EXPECT_GE(sanitized.lutSize, 16u);
    EXPECT_LE(sanitized.lutSize, HdrSdrSwitchController::MAX_LUT_SIZE);
    EXPECT_TRUE(std::isfinite(sanitized.exposureStops));
    EXPECT_GT(sanitized.sdrPeakLinear, sanitized.sdrKnee);
    EXPECT_GT(sanitized.hdrPeakLinear, sanitized.hdrKnee);
    EXPECT_GT(sanitized.paperWhiteNits, 0.0f);
    EXPECT_GE(sanitized.swapchainImageCount, 1u);
    EXPECT_LE(sanitized.swapchainImageCount, 8u);
    EXPECT_GT(sanitized.maxGpuBytes, 0u);

    HdrSdrSwitchController controller(config);
    for (uint32_t iteration = 0; iteration < 10; ++iteration) {
        const HdrSdrMode mode = iteration % 2 == 0 ? HdrSdrMode::HDR : HdrSdrMode::SDR;
        ASSERT_EQ(controller.switchTo(mode).status, HdrSdrSwitchStatus::Ok);
        for (float input : {0.0f, 0.18f, 1.0f, 10.0f, 1000.0f}) {
            const HdrSdrEncodedColor color = controller.mapCurrentColor(
                    HdrSdrLinearColor{input, input, input});
            EXPECT_TRUE(std::isfinite(color.r));
            EXPECT_TRUE(std::isfinite(color.g));
            EXPECT_TRUE(std::isfinite(color.b));
        }
    }
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
