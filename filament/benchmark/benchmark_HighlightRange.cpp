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

#include "../src/details/HighlightRange.h"

#include <benchmark/benchmark.h>

using namespace filament::details;

static void softClipHdrBenchmark(benchmark::State& state) {
    constexpr size_t PIXEL_COUNT = 1u << 20u;
    float const radiance = 1024.0f;
    float sum = 0.0f;
    for (auto _ : state) {
        for (size_t i = 0; i < PIXEL_COUNT; ++i) {
            sum += softClipHdr(radiance + float(i));
        }
        benchmark::DoNotOptimize(sum);
    }
    state.SetItemsProcessed(state.iterations() * PIXEL_COUNT);
}

BENCHMARK(softClipHdrBenchmark);
