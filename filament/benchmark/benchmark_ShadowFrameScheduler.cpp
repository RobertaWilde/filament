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

#include "ShadowFrameScheduler.h"

#include <utils/Entity.h>

#include <benchmark/benchmark.h>

#include <cstdint>

using namespace filament;
using utils::Entity;

namespace {

Entity benchmarkEntity(uint32_t const id) {
    return Entity::import(static_cast<int32_t>(id));
}

// Measures one frame's budget allocation for 200 shadow-casting lights, matching the
// performance gate (allocation must stay under 0.2 ms per frame).
void BM_ShadowFrameAllocate_200Lights(benchmark::State& state) {
    constexpr uint32_t kLightCount = 200;
    ShadowFrameScheduler scheduler;
    for (uint32_t i = 0; i < kLightCount; ++i) {
        float const importance = 1.0f + static_cast<float>(i % 10) * 0.7f;
        uint32_t const resolution = (i % 3 == 0) ? 1024u : ((i % 3 == 1) ? 512u : 2048u);
        uint32_t const mapCount = (i % 7 == 0) ? 6u : 1u;
        scheduler.upsertLight(benchmarkEntity(1000u + i), importance, resolution, mapCount);
    }

    uint64_t frame = 1;
    for (auto _ : state) {
        ShadowFramePlan const& plan = scheduler.allocate(frame);
        for (ShadowUpdateDecision const& decision : plan.decisions) {
            scheduler.commitUpdate(decision.light, frame, decision.resolution);
        }
        benchmark::ClobberMemory();
        ++frame;
    }
    state.SetItemsProcessed(state.iterations() * kLightCount);
    state.SetLabel("200 lights per allocation");
}

BENCHMARK(BM_ShadowFrameAllocate_200Lights)->MinTime(0.5);

// Same workload but with a tight texel budget, exercising tier reduction and deferral.
void BM_ShadowFrameAllocate_200Lights_Budgeted(benchmark::State& state) {
    constexpr uint32_t kLightCount = 200;
    ShadowBudgetConfig config;
    config.texelBudget = uint64_t(1024) * 1024 * 16; // ~16 full-res maps worth of cost
    config.maxUpdatesPerFrame = 32;
    ShadowFrameScheduler scheduler(config);
    for (uint32_t i = 0; i < kLightCount; ++i) {
        float const importance = 1.0f + static_cast<float>(i % 10) * 0.7f;
        uint32_t const resolution = (i % 3 == 0) ? 1024u : ((i % 3 == 1) ? 512u : 2048u);
        uint32_t const mapCount = (i % 7 == 0) ? 6u : 1u;
        scheduler.upsertLight(benchmarkEntity(1000u + i), importance, resolution, mapCount);
    }

    uint64_t frame = 1;
    for (auto _ : state) {
        ShadowFramePlan const& plan = scheduler.allocate(frame);
        for (ShadowUpdateDecision const& decision : plan.decisions) {
            if (decision.update) {
                scheduler.commitUpdate(decision.light, frame, decision.resolution);
            }
        }
        benchmark::ClobberMemory();
        ++frame;
    }
    state.SetItemsProcessed(state.iterations() * kLightCount);
    state.SetLabel("200 lights, tight budget");
}

BENCHMARK(BM_ShadowFrameAllocate_200Lights_Budgeted)->MinTime(0.5);

} // namespace
