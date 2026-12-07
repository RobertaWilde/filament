/*
 * Copyright (C) 2025 The Android Open Source Project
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

#include "details/DoubleSidedCloth.h"

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstddef>
#include <vector>

using namespace filament;

namespace {

// Full HD fragment count. The GPU shader runs the same per-fragment table, so
// the host benchmark sizes the work to one 1080p frame of double-sided cloth.
constexpr size_t PIXELS_1080P = 1920u * 1080u;

// Performance budget mandated for a single 1080p frame of double-sided cloth.
constexpr double FRAME_BUDGET_SECONDS = 2.0e-3;

} // namespace

// Measures the per-pixel cost of the material / double-sided flag / normal
// direction / transmission decision table, including the degenerate-normal
// sanitization path. The work is sized to one 1080p frame so the reported
// frame time maps directly onto the 2 ms performance budget.
static void BM_DoubleSidedClothTablePerPixel(benchmark::State& state) {
    math::float3 const view{0.0f, 0.0f, 1.0f};
    math::float3 const backNormal{0.0f, 0.0f, -1.0f};
    std::vector<math::float3> normals(PIXELS_1080P);
    for (size_t i = 0; i < normals.size(); ++i) {
        // Inject a degenerate normal every 256th fragment to exercise the
        // fallback branch instead of measuring only the fast path.
        normals[i] = (i & 0xFFu) == 0u ? math::float3{} : backNormal;
    }
    std::vector<math::float3> results(PIXELS_1080P);
    auto frameStart = std::chrono::steady_clock::now();
    for (auto _ : state) {
        for (size_t i = 0; i < PIXELS_1080P; ++i) {
            math::float3 shadingNormal;
            DoubleSidedCloth::TableEntry const entry = DoubleSidedCloth::evaluate(
                    Shading::CLOTH, true, true,
                    DoubleSidedCloth::FaceOrientation::BACK,
                    0.35f, normals[i], view, shadingNormal);
            results[i] = shadingNormal * entry.transmission;
        }
    }
    auto const frameEnd = std::chrono::steady_clock::now();
    benchmark::DoNotOptimize(results);

    // Report the throughput in pixels per second. On a GPU the same table is a
    // straight-line sequence of scalar ALU ops inlined into the cloth shader,
    // so this host figure is a conservative upper bound, not the GPU cost.
    state.counters["pixels_per_second"] = benchmark::Counter(
            static_cast<double>(state.iterations()) * PIXELS_1080P,
            benchmark::Counter::kIsRate);
    state.counters["frame_budget_ms"] = FRAME_BUDGET_SECONDS * 1.0e3;

    // Mean wall time for one 1080p frame on this host CPU. The production path
    // runs on the GPU as inlined scalar ops, which is substantially cheaper;
    // this number is the conservative CPU reference for the 2 ms budget.
    double const elapsedMs =
            std::chrono::duration<double, std::milli>(frameEnd - frameStart).count();
    double const frameMs = elapsedMs / static_cast<double>(state.iterations());
    state.counters["frame_time_ms"] = frameMs;
    state.counters["ns_per_pixel_cpu"] =
            (frameMs * 1.0e6) / static_cast<double>(PIXELS_1080P);
}

BENCHMARK(BM_DoubleSidedClothTablePerPixel);
