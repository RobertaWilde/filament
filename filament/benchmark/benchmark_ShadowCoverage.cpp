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

#include <benchmark/benchmark.h>

#include <cstdint>

using namespace filament;
using namespace filament::math;

namespace {

ShadowCoverageInput makeInput(uint64_t const frame) noexcept {
    ShadowCoverageInput input;
    float3 const eye{ 0.0f, 3.0f, 25.0f };
    float3 const target{ 0.0f, 0.0f, 0.0f };
    input.view = inverse(mat4f::lookTo(normalize(target - eye), eye,
            float3{ 0.0f, 1.0f, 0.0f }));
    input.projection = mat4f::perspective(45.0f, 16.0f / 9.0f, 0.1f, 100.0f,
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
    input.nearPlane = 0.1f;
    input.farPlane = 100.0f;
    input.shadowMapDimension = 1024u;
    input.frame = frame;
    return input;
}

void BM_ShadowCoverageStateless(benchmark::State& state) {
    ShadowCoverageConfig const config;
    uint64_t frame = 1u;
    for (auto _ : state) {
        ShadowCoverageResult const result =
                ShadowCoverage::computeStateless(makeInput(frame++), config);
        benchmark::DoNotOptimize(result.lightSpaceBounds);
        benchmark::DoNotOptimize(result.coverageProjection);
    }
    state.SetLabel("one camera/cascade coverage, no history");
}

void BM_ShadowCoverageStateful(benchmark::State& state) {
    ShadowCoverage estimator;
    uint64_t frame = 1u;
    for (auto _ : state) {
        ShadowCoverageResult const result = estimator.compute(makeInput(frame++));
        benchmark::DoNotOptimize(result.lightSpaceBounds);
        benchmark::DoNotOptimize(result.coverageProjection);
    }
    state.SetLabel("one camera/cascade coverage, with hysteresis history");
}

void BM_ShadowCoverageFourCascades(benchmark::State& state) {
    ShadowCoverage estimator;
    uint64_t frame = 1u;
    for (auto _ : state) {
        for (uint32_t cascade = 0; cascade < 4u; cascade++) {
            ShadowCoverageInput input = makeInput(frame);
            input.historySlot = cascade;
            ShadowCoverageResult const result = estimator.compute(input);
            benchmark::DoNotOptimize(result.lightSpaceBounds);
        }
        frame++;
    }
    state.SetItemsProcessed(state.iterations() * 4u);
    state.SetLabel("four directional cascades per frame");
}

} // namespace

BENCHMARK(BM_ShadowCoverageStateless)->MinTime(0.5);
BENCHMARK(BM_ShadowCoverageStateful)->MinTime(0.5);
BENCHMARK(BM_ShadowCoverageFourCascades)->MinTime(0.5);
