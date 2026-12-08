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

#include <gtest/gtest.h>

#include "../src/ColorSpaceUtils.h"
#include "../src/details/HighlightRange.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <vector>

using namespace filament;
using namespace filament::details;

TEST(HighlightRange, MatchesColorGradingLutDomain) {
    float const lutMax = LogC_to_linear(math::float3{ 1.0f }).x;
    EXPECT_NEAR(lutMax, kMaxHdrLuminance, 1e-3f);
}

TEST(HighlightRange, BoundedAndMonotonic) {
    constexpr std::array<float, 16> INPUTS = {
            0.0f, 0.125f, 0.5f, 1.0f, 4.0f, 16.0f, 58.8566f, 64.0f,
            128.0f, 1024.0f, 1.0e4f, 1.0e5f, 1.0e6f, 1.0e9f, 1.0e18f, 1.0e30f
    };

    float previous = 0.0f;
    for (float const input : INPUTS) {
        float const output = softClipHdr(input);
        EXPECT_GE(output, 0.0f);
        EXPECT_LE(output, kMaxHdrLuminance);
        EXPECT_GE(output, previous);
        previous = output;
    }

    // Values well below the ceiling are essentially untouched.
    EXPECT_NEAR(softClipHdr(1.0f), 1.0f, 4.0e-2f);
    EXPECT_GT(softClipHdr(1.0e30f), 0.999f * kMaxHdrLuminance);
}

TEST(HighlightRange, TwentyLightsKeepOrdering) {
    // The same pixel receives twenty lights. Even after compression, a slightly
    // stronger stack must remain distinguishable instead of collapsing to white.
    for (float const perLight : { 0.5f, 5.0f, 50.0f, 500.0f, 5000.0f }) {
        float const twenty = softClipHdr(20.0f * perLight);
        float const twentyOne = softClipHdr(21.0f * perLight);
        EXPECT_LT(twenty, twentyOne);
    }
}

TEST(HighlightRange, HundredLightsAreDeterministic) {
    constexpr size_t LIGHT_COUNT = 100;
    std::vector<float> contributions(LIGHT_COUNT, 0.5f);

    float const reference = softClipHdr(0.5f * float(LIGHT_COUNT));

    std::mt19937 generator(74533);
    for (size_t iteration = 0; iteration < 32; ++iteration) {
        std::shuffle(contributions.begin(), contributions.end(), generator);
        float sum = 0.0f;
        for (float const contribution : contributions) {
            sum += contribution;
        }
        EXPECT_FLOAT_EQ(sum, 0.5f * float(LIGHT_COUNT));
        EXPECT_FLOAT_EQ(softClipHdr(sum), reference);
    }

    EXPECT_LT(reference, kMaxHdrLuminance);
}

TEST(HighlightRange, ColorDoesNotHaveNaNOrInf) {
    math::float3 const color{ 2.0e6f, 1.0e5f, 10.0f };
    math::float3 const result = softClipHdr(color);
    EXPECT_TRUE(std::isfinite(result.x));
    EXPECT_TRUE(std::isfinite(result.y));
    EXPECT_TRUE(std::isfinite(result.z));
    EXPECT_LT(std::max(result.x, std::max(result.y, result.z)), kMaxHdrLuminance);
}
