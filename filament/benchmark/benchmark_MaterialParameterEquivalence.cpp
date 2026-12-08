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

#include "../src/details/MaterialParameterEquivalence.h"

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <vector>

using namespace filament;

namespace {

constexpr size_t kMaterialCount = 1000;
constexpr double kReferenceFrameBudgetMs = 1000.0 / 60.0;

struct BatchCases {
    std::vector<uint8_t> codes;
    std::vector<MaterialParameterEquivalence::PairInput> cases;
};

BatchCases makeThousandMaterialCases() {
    BatchCases storage;
    storage.codes.resize(kMaterialCount);
    storage.cases.resize(kMaterialCount);

    for (size_t i = 0; i < kMaterialCount; ++i) {
        float const value = static_cast<float>(i) / static_cast<float>(kMaterialCount - 1);
        storage.codes[i] = MaterialParameterEquivalence::quantizeUnit8(value);

        auto& input = storage.cases[i];
        input.constantValue = value;
        input.pixels = &storage.codes[i];
        input.pixelByteCount = sizeof(uint8_t);
        input.width = 1;
        input.height = 1;
        input.componentsPerTexel = 1;
        input.channel = MaterialParameterEquivalence::TextureChannel::RED;
        input.transfer = MaterialParameterEquivalence::TransferFunction::LINEAR;
    }
    return storage;
}

} // namespace

static void BM_MaterialParameterEquivalence_Batch1000(benchmark::State& state) {
    BatchCases const storage = makeThousandMaterialCases();

    for (auto _ : state) {
        MaterialParameterEquivalence::BatchReport const report =
                MaterialParameterEquivalence::evaluateBatch(
                        storage.cases.data(), storage.cases.size());
        benchmark::DoNotOptimize(report);
        benchmark::ClobberMemory();

        state.counters["materials"] = static_cast<double>(report.materialCount);
        state.counters["equivalent"] = static_cast<double>(report.equivalentCount);
        state.counters["maximum_error_codes"] =
                static_cast<double>(report.maximumAbsoluteError) * 255.0;
        state.counters["all_equivalent"] = report.allEquivalent ? 1.0 : 0.0;
        state.counters["reference_frame_budget_ms"] = kReferenceFrameBudgetMs;
    }
    state.SetItemsProcessed(state.iterations() * kMaterialCount);
}

BENCHMARK(BM_MaterialParameterEquivalence_Batch1000)->Unit(benchmark::kMicrosecond);
