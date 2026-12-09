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

#include "ShadowCoverage.h"

#include <math/mat4.h>
#include <math/scalar.h>
#include <math/vec3.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>

using namespace filament;
using namespace filament::math;

namespace {

constexpr float kAspect = 16.0f / 9.0f;

mat4f makeView(float3 const& eye, float3 const& target,
        float3 const& up = { 0.0f, 1.0f, 0.0f }) noexcept {
    return inverse(mat4f::lookTo(normalize(target - eye), eye, up));
}

ShadowCoverageInput makeInput(float const aspect, float3 const& eye,
        float3 const& target, float const nearPlane, float const farPlane,
        uint16_t const shadowMapDimension, uint32_t const slot = 0u,
        uint64_t const frame = 0u) noexcept {
    ShadowCoverageInput input;
    input.view = makeView(eye, target);
    input.projection = mat4f::perspective(45.0f, aspect, nearPlane, farPlane,
            mat4f::Fov::VERTICAL);
    input.lightDirection = normalize(float3{ -0.35f, -1.0f, -0.25f });
    input.lightUp = float3{ 1.0f, 0.0f, 0.0f };
    input.cameraPosition = eye;
    input.receivers = Aabb{
        .min = { -50.0f, -0.5f, -50.0f },
        .max = {  50.0f,  0.5f,  50.0f },
    };
    input.casters = Aabb{
        .min = { -1.0f, 9.0f, -1.0f },
        .max = {  1.0f, 11.0f, 1.0f },
    };
    input.nearPlane = nearPlane;
    input.farPlane = farPlane;
    input.shadowMapDimension = shadowMapDimension;
    input.historySlot = slot;
    input.frame = frame;
    return input;
}

bool finite(Aabb const& bounds) noexcept {
    auto const finite3 = [](float3 const& value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    return finite3(bounds.min) && finite3(bounds.max);
}

float width(Aabb const& bounds) noexcept {
    return bounds.max.x - bounds.min.x;
}

float height(Aabb const& bounds) noexcept {
    return bounds.max.y - bounds.min.y;
}

bool contains(Aabb const& outer, Aabb const& inner) noexcept {
    return outer.min.x <= inner.min.x && outer.min.y <= inner.min.y &&
           outer.max.x >= inner.max.x && outer.max.y >= inner.max.y;
}

ShadowCoverageConfig testConfig() noexcept {
    ShadowCoverageConfig config;
    config.referenceAspect = kAspect;
    config.shrinkFraction = 0.25f;
    return config;
}

} // namespace

TEST(ShadowCoverageTest, AspectAndOrientationShareCoverage) {
    ShadowCoverageInput landscape = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u);
    ShadowCoverageInput portrait = makeInput(9.0f / 16.0f, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u);

    ShadowCoverageResult const a =
            ShadowCoverage::computeStateless(landscape, testConfig());
    ShadowCoverageResult const b =
            ShadowCoverage::computeStateless(portrait, testConfig());

    ASSERT_TRUE(a.valid);
    ASSERT_TRUE(b.valid);
    ASSERT_TRUE(finite(a.lightSpaceBounds));
    ASSERT_TRUE(finite(b.lightSpaceBounds));

    // Portrait must not receive a narrower world-space shadow coverage than landscape.
    EXPECT_GT(b.aspectScale, 1.0f);
    EXPECT_NEAR(width(a.lightSpaceBounds), width(b.lightSpaceBounds),
            std::max(1.0e-3f, width(a.lightSpaceBounds) * 1.0e-4f));
    EXPECT_NEAR(height(a.lightSpaceBounds), height(b.lightSpaceBounds),
            std::max(1.0e-3f, height(a.lightSpaceBounds) * 1.0e-4f));
}

TEST(ShadowCoverageTest, MobileAndDesktopMapSizesShareCoverage) {
    ShadowCoverageInput phone = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 512u);
    ShadowCoverageInput desktop = phone;
    desktop.shadowMapDimension = 2048u;

    ShadowCoverageResult const a =
            ShadowCoverage::computeStateless(phone, testConfig());
    ShadowCoverageResult const b =
            ShadowCoverage::computeStateless(desktop, testConfig());

    ASSERT_TRUE(a.valid);
    ASSERT_TRUE(b.valid);
    EXPECT_EQ(a.lightSpaceBounds.min.x, b.lightSpaceBounds.min.x);
    EXPECT_EQ(a.lightSpaceBounds.min.y, b.lightSpaceBounds.min.y);
    EXPECT_EQ(a.lightSpaceBounds.max.x, b.lightSpaceBounds.max.x);
    EXPECT_EQ(a.lightSpaceBounds.max.y, b.lightSpaceBounds.max.y);
}

TEST(ShadowCoverageTest, GrazingViewKeepsAUsableRectangle) {
    ShadowCoverageInput edge = makeInput(9.0f / 16.0f, { 9.0f, 0.8f, 9.0f },
            { -9.0f, 0.0f, -9.0f }, 0.1f, 100.0f, 256u);
    edge.receivers = Aabb{
        .min = { -10.0f, -0.05f, -10.0f },
        .max = {  10.0f,  0.05f,  10.0f },
    };

    ShadowCoverageResult const result =
            ShadowCoverage::computeStateless(edge, testConfig());
    ASSERT_TRUE(result.valid);
    ASSERT_TRUE(finite(result.lightSpaceBounds));
    EXPECT_GT(width(result.lightSpaceBounds), testConfig().minCoverageWorld);
    EXPECT_GT(height(result.lightSpaceBounds), testConfig().minCoverageWorld);
}

TEST(ShadowCoverageTest, ExtremeFrustumIsClampedAndFinite) {
    ShadowCoverageInput input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 1.0e-4f, 1.0e30f, 1024u);
    input.projection = mat4f::perspective(179.0f, kAspect, 1.0e-4f, 1.0e30f,
            mat4f::Fov::VERTICAL);

    ShadowCoverageResult const result =
            ShadowCoverage::computeStateless(input, testConfig());
    EXPECT_TRUE(result.valid);
    EXPECT_TRUE(result.has(ShadowCoverageStatus::CLAMPED_FAR));
    EXPECT_TRUE(finite(result.lightSpaceBounds));
    EXPECT_TRUE(std::isfinite(result.nearPlane));
    EXPECT_TRUE(std::isfinite(result.farPlane));
    EXPECT_LT(result.nearPlane, result.farPlane);
}

TEST(ShadowCoverageTest, ZeroSizedShadowMapDoesNotDivideByZero) {
    for (uint16_t const dimension : { 0u, 1u, 2u }) {
        ShadowCoverageInput input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
                { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, dimension);
        ShadowCoverageResult const result =
                ShadowCoverage::computeStateless(input, testConfig());
        EXPECT_TRUE(result.valid);
        EXPECT_TRUE(result.has(ShadowCoverageStatus::ZERO_SHADOW_MAP));
        EXPECT_TRUE(finite(result.lightSpaceBounds));
        EXPECT_TRUE(std::isfinite(result.texelWorldSize));
    }
}

TEST(ShadowCoverageTest, ExtremeClipDistancesAreSanitized) {
    ShadowCoverageInput input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 1.0e20f, 1.0e21f, 1024u);
    input.projection = mat4f::perspective(179.0f, kAspect, 1.0e20f, 1.0e21f,
            mat4f::Fov::VERTICAL);

    ShadowCoverageResult const result =
            ShadowCoverage::computeStateless(input, testConfig());
    EXPECT_TRUE(result.valid);
    EXPECT_TRUE(result.has(ShadowCoverageStatus::CLAMPED_FAR));
    EXPECT_TRUE(finite(result.lightSpaceBounds));
    EXPECT_TRUE(std::isfinite(result.nearPlane));
    EXPECT_TRUE(std::isfinite(result.farPlane));
    EXPECT_LT(result.nearPlane, result.farPlane);
}

TEST(ShadowCoverageTest, NaNMatricesDegradeObservablyAndStayFinite) {
    ShadowCoverageInput input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u);
    input.view[0][0] = std::numeric_limits<float>::quiet_NaN();
    input.projection[1][1] = std::numeric_limits<float>::infinity();

    ShadowCoverageResult const result =
            ShadowCoverage::computeStateless(input, testConfig());
    EXPECT_TRUE(result.valid);
    EXPECT_TRUE(result.has(ShadowCoverageStatus::INVALID_VIEW));
    EXPECT_TRUE(result.has(ShadowCoverageStatus::INVALID_PROJECTION));
    EXPECT_TRUE(result.has(ShadowCoverageStatus::USED_FALLBACK));
    EXPECT_TRUE(finite(result.worldBounds));
    EXPECT_TRUE(finite(result.lightSpaceBounds));
}

TEST(ShadowCoverageTest, EmptySceneFallsBackWithoutCrash) {
    ShadowCoverageInput input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u);
    input.receivers = Aabb{};
    input.casters = Aabb{};

    ShadowCoverageResult const result =
            ShadowCoverage::computeStateless(input, testConfig());
    EXPECT_TRUE(result.valid);
    EXPECT_TRUE(result.has(ShadowCoverageStatus::EMPTY_RECEIVERS));
    EXPECT_TRUE(result.has(ShadowCoverageStatus::EMPTY_CASTERS));
    EXPECT_TRUE(finite(result.lightSpaceBounds));
}

TEST(ShadowCoverageTest, HistoryPreventsPoppingWhenCameraMoves) {
    ShadowCoverage estimator(testConfig());

    ShadowCoverageInput input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u, 0u, 1u);
    ShadowCoverageResult previous = estimator.compute(input);
    ASSERT_TRUE(previous.valid);

    // Move the camera along the screen plane and shrink the far distance. The raw coverage
    // changes every frame, but the published coverage must always contain it.
    for (uint64_t frame = 2u; frame <= 32u; frame++) {
        float const x = -20.0f + float(frame) * 1.25f;
        input = makeInput(kAspect, { x, 3.0f, 25.0f }, { x, 0.0f, 0.0f },
                0.1f, 20.0f, 1024u, 0u, frame);
        ShadowCoverageResult const raw =
                ShadowCoverage::computeStateless(input, testConfig());
        ShadowCoverageResult const smoothed = estimator.compute(input);
        ASSERT_TRUE(raw.valid);
        ASSERT_TRUE(smoothed.valid);
        ASSERT_TRUE(finite(smoothed.lightSpaceBounds));
        EXPECT_TRUE(contains(smoothed.lightSpaceBounds, raw.lightSpaceBounds))
                << "frame " << frame;
    }

    // A transient invalid frame replays the last valid coverage instead of making shadows vanish.
    ShadowCoverageInput invalid = input;
    invalid.frame = 33u;
    invalid.view[0][0] = std::numeric_limits<float>::quiet_NaN();
    ShadowCoverageResult const recovered = estimator.compute(invalid);
    EXPECT_TRUE(recovered.valid);
    EXPECT_TRUE(recovered.has(ShadowCoverageStatus::RECOVERED_FROM_HISTORY));
    EXPECT_TRUE(finite(recovered.lightSpaceBounds));
}

TEST(ShadowCoverageTest, HistoryConvergesAfterShrink) {
    ShadowCoverage estimator(testConfig());
    ShadowCoverageInput large = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u, 0u, 1u);
    ShadowCoverageResult const first = estimator.compute(large);
    ASSERT_TRUE(first.valid);

    ShadowCoverageInput small = large;
    small.farPlane = 10.0f;
    small.projection = mat4f::perspective(45.0f, kAspect, 0.1f, 10.0f,
            mat4f::Fov::VERTICAL);
    ShadowCoverageResult last{};
    for (uint64_t frame = 2u; frame <= 40u; frame++) {
        small.frame = frame;
        last = estimator.compute(small);
    }
    ShadowCoverageResult const raw =
            ShadowCoverage::computeStateless(small, testConfig());
    ASSERT_TRUE(last.valid);
    ASSERT_TRUE(raw.valid);
    EXPECT_NEAR(width(last.lightSpaceBounds), width(raw.lightSpaceBounds),
            std::max(1.0e-3f, width(raw.lightSpaceBounds) * 2.0e-3f));
    EXPECT_NEAR(height(last.lightSpaceBounds), height(raw.lightSpaceBounds),
            std::max(1.0e-3f, height(raw.lightSpaceBounds) * 2.0e-3f));
}

TEST(ShadowCoverageTest, ConcurrentComputeAndSnapshotHaveNoRaces) {
    ShadowCoverage shared(testConfig());
    ShadowCoverageConfig const config = testConfig();
    std::atomic<bool> failed{ false };
    constexpr uint32_t kThreads = 8u;
    constexpr uint32_t kIterations = 200u;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (uint32_t threadIndex = 0; threadIndex < kThreads; threadIndex++) {
        threads.emplace_back([&, threadIndex] {
            for (uint32_t i = 0; i < kIterations; i++) {
                ShadowCoverageInput input = makeInput(kAspect,
                        { float(threadIndex) - 4.0f, 3.0f, 25.0f },
                        { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u,
                        threadIndex % ShadowCoverage::MAX_HISTORY_SLOTS,
                        uint64_t(threadIndex) * kIterations + i);
                ShadowCoverageResult const computed = shared.compute(input);
                ShadowCoverageResult const stateless =
                        ShadowCoverage::computeStateless(input, config);
                ShadowCoverageResult const snapshot =
                        shared.getLastResult(threadIndex % ShadowCoverage::MAX_HISTORY_SLOTS);
                if (!computed.valid || !stateless.valid || !finite(computed.lightSpaceBounds) ||
                        !finite(stateless.lightSpaceBounds) ||
                        (snapshot.valid && !finite(snapshot.lightSpaceBounds))) {
                    failed = true;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    EXPECT_FALSE(failed.load());
    ShadowCoverage::Stats const stats = shared.getStats();
    EXPECT_EQ(stats.calls, uint64_t(kThreads) * kIterations);
    EXPECT_LE(stats.historySlotsUsed, ShadowCoverage::MAX_HISTORY_SLOTS);
}

TEST(ShadowCoverageTest, FixedStorageBudgetIsEnforced) {
    static_assert(sizeof(ShadowCoverage) <= ShadowCoverage::MAX_BYTES);
    ShadowCoverage estimator(testConfig());
    ShadowCoverage::Stats const stats = estimator.getStats();
    EXPECT_EQ(stats.historySlotsUsed, 0u);
    EXPECT_LE(ShadowCoverage::MAX_HISTORY_SLOTS, 8u);

    ShadowCoverageInput input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u);
    for (uint32_t slot = 0; slot < 128u; ++slot) {
        input.historySlot = slot;
        ShadowCoverageResult const result = estimator.compute(input);
        ShadowCoverageResult const cached = estimator.getLastResult(slot);
        EXPECT_TRUE(result.valid) << "slot " << slot;
        EXPECT_TRUE(cached.valid) << "slot " << slot;
        EXPECT_TRUE(finite(cached.lightSpaceBounds));
    }
    EXPECT_LE(estimator.getStats().historySlotsUsed, ShadowCoverage::MAX_HISTORY_SLOTS);
}

TEST(ShadowCoverageTest, PerFrameCostStaysBelowShadowPassBudget) {
    ShadowCoverageConfig const config = testConfig();
    ShadowCoverageInput const input = makeInput(kAspect, { 0.0f, 3.0f, 25.0f },
            { 0.0f, 0.0f, 0.0f }, 0.1f, 100.0f, 1024u);

    for (uint32_t i = 0; i < 200u; i++) {
        ShadowCoverage::computeStateless(input, config);
    }

    constexpr uint32_t kSamples = 2000u;
    double bestUs = std::numeric_limits<double>::infinity();
    double sumUs = 0.0;
    for (uint32_t i = 0; i < kSamples; i++) {
        auto const start = std::chrono::steady_clock::now();
        ShadowCoverage::computeStateless(input, config);
        auto const end = std::chrono::steady_clock::now();
        double const us = std::chrono::duration<double, std::micro>(end - start).count();
        bestUs = std::min(bestUs, us);
        sumUs += us;
    }
    double const avgUs = sumUs / kSamples;

    printf("[ShadowCoverage] per-cascade compute: best=%.3f us avg=%.3f us "
           "(absolute gate 200 us, component is called once per cascade)\n", bestUs, avgUs);
    RecordProperty("shadow_coverage_best_us", bestUs);
    RecordProperty("shadow_coverage_avg_us", avgUs);

    EXPECT_LT(bestUs, 200.0);
    EXPECT_LT(avgUs, 200.0);
}
