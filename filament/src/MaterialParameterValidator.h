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

#ifndef TNT_FILAMENT_MATERIAL_PARAMETER_VALIDATOR_H
#define TNT_FILAMENT_MATERIAL_PARAMETER_VALIDATOR_H

#include <private/filament/BufferInterfaceBlock.h>

#include <backend/DriverEnums.h>

#include <tsl/robin_map.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

namespace filament {

// Bounded, immutable-after-construction validation table for material uniform parameters.
//
// The table stores its names inline and has a fixed rule count. Validation never dereferences
// caller-owned name pointers or value pointers beyond the described value size. A corrupted
// stored rule is rejected as InvalidTable instead of being used to index or read memory.
class MaterialParameterValidator {
public:
    static constexpr size_t MAX_RULES = 1024;
    static constexpr size_t MAX_NAME_LENGTH = 96;
    static constexpr uint32_t RULE_MAGIC = UINT32_C(0x52505631);

    enum class Status : uint8_t {
        Accepted = 0,
        MissingParameter,
        MissingValue,
        TypeMismatch,
        OutOfRange,
        NonFiniteValue,
        InvalidRule,
        InvalidTable,
        TableFull
    };

    enum class ValueType : uint8_t {
        Unknown = 0,
        Bool,
        Bool2,
        Bool3,
        Bool4,
        Float,
        Float2,
        Float3,
        Float4,
        Int,
        Int2,
        Int3,
        Int4,
        UInt,
        UInt2,
        UInt3,
        UInt4,
        Mat3,
        Mat4
    };

    struct Range {
        double min = -std::numeric_limits<double>::infinity();
        double max = std::numeric_limits<double>::infinity();

        constexpr bool isValid() const noexcept {
            return !std::isnan(min) && !std::isnan(max) && min <= max;
        }

        bool contains(double value) const noexcept {
            return !std::isnan(value) && value >= min && value <= max;
        }
    };

    struct Rule {
        Range range{};
        uint32_t magic = RULE_MAGIC;
        uint32_t checksum = 0;
        uint16_t nameLength = 0;
        uint16_t elementCount = 1;
        ValueType expectedType = ValueType::Unknown;
        uint8_t componentCount = 1;
        uint8_t reserved = 0;
        char name[MAX_NAME_LENGTH + 1]{};
    };

    struct Value {
        ValueType type = ValueType::Unknown;
        void const* data = nullptr;
        size_t count = 1;
        size_t elementSize = 0;
    };

    struct Report {
        Status status = Status::InvalidTable;
        size_t ruleIndex = SIZE_MAX;
        size_t elementIndex = SIZE_MAX;
        size_t componentIndex = SIZE_MAX;
        double observed = 0.0;

        bool accepted() const noexcept {
            return status == Status::Accepted;
        }
    };

    MaterialParameterValidator() noexcept;
    explicit MaterialParameterValidator(BufferInterfaceBlock const& block) noexcept;
    MaterialParameterValidator(Rule const* rules, size_t count) noexcept;

    Status addRule(Rule rule) noexcept;

    size_t size() const noexcept {
        return mRules.size();
    }

    bool isCapacityExceeded() const noexcept {
        return mCapacityExceeded;
    }

    Rule const& rule(size_t index) const noexcept {
        return mRules[index];
    }

    uint64_t rejectedCount() const noexcept {
        return mRejected.load(std::memory_order_relaxed);
    }

    Report validate(std::string_view name, Value const& value) const noexcept;
    Report validate(size_t ruleIndex, Value const& value) const noexcept;
    Report validateField(BufferInterfaceBlock::FieldInfo const& field,
            Value const& value) const noexcept;

    static bool isRuleValid(Rule const& rule) noexcept;
    static size_t componentsPerValue(ValueType type) noexcept;
    static size_t componentSize(ValueType type) noexcept;
    static ValueType typeFromUniformType(backend::UniformType type) noexcept;
    static char const* toString(Status status) noexcept;

private:
    Report validateRule(Rule const& rule, Value const& value,
            bool allowMaterialRepresentation) const noexcept;
    Report validateStoredRule(size_t ruleIndex, Value const& value) const noexcept;
    void indexRule(size_t index) noexcept;
    static uint32_t computeChecksum(Rule const& rule) noexcept;

    std::vector<Rule> mRules;
    tsl::robin_map<std::string_view, size_t> mIndex;
    mutable std::atomic<uint64_t> mRejected{ 0 };
    bool mCapacityExceeded = false;
};

} // namespace filament

#endif // TNT_FILAMENT_MATERIAL_PARAMETER_VALIDATOR_H
