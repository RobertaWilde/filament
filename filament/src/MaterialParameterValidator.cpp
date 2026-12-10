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

#include "MaterialParameterValidator.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace filament {

namespace {

uint32_t hashBytes(void const* const data, size_t const size, uint32_t hash) noexcept {
    auto const* bytes = static_cast<uint8_t const*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= UINT32_C(0x01000193);
    }
    return hash;
}

bool isBoolType(MaterialParameterValidator::ValueType const type) noexcept {
    return type == MaterialParameterValidator::ValueType::Bool ||
           type == MaterialParameterValidator::ValueType::Bool2 ||
           type == MaterialParameterValidator::ValueType::Bool3 ||
           type == MaterialParameterValidator::ValueType::Bool4;
}

bool isUIntType(MaterialParameterValidator::ValueType const type) noexcept {
    return type == MaterialParameterValidator::ValueType::UInt ||
           type == MaterialParameterValidator::ValueType::UInt2 ||
           type == MaterialParameterValidator::ValueType::UInt3 ||
           type == MaterialParameterValidator::ValueType::UInt4;
}

bool isFloatType(MaterialParameterValidator::ValueType const type) noexcept {
    return type == MaterialParameterValidator::ValueType::Float ||
           type == MaterialParameterValidator::ValueType::Float2 ||
           type == MaterialParameterValidator::ValueType::Float3 ||
           type == MaterialParameterValidator::ValueType::Float4 ||
           type == MaterialParameterValidator::ValueType::Mat3 ||
           type == MaterialParameterValidator::ValueType::Mat4;
}

MaterialParameterValidator::Range defaultRange(
        MaterialParameterValidator::ValueType const type) noexcept {
    if (isBoolType(type)) {
        return { 0.0, 1.0 };
    }
    return {};
}

double readComponent(MaterialParameterValidator::ValueType const type,
        char const* const element, size_t const component) noexcept {
    switch (type) {
        case MaterialParameterValidator::ValueType::Bool:
        case MaterialParameterValidator::ValueType::Bool2:
        case MaterialParameterValidator::ValueType::Bool3:
        case MaterialParameterValidator::ValueType::Bool4:
            return static_cast<double>(static_cast<uint8_t>(element[component]));

        case MaterialParameterValidator::ValueType::Int:
        case MaterialParameterValidator::ValueType::Int2:
        case MaterialParameterValidator::ValueType::Int3:
        case MaterialParameterValidator::ValueType::Int4:
            return static_cast<double>(
                    reinterpret_cast<int32_t const*>(element)[component]);

        case MaterialParameterValidator::ValueType::UInt:
        case MaterialParameterValidator::ValueType::UInt2:
        case MaterialParameterValidator::ValueType::UInt3:
        case MaterialParameterValidator::ValueType::UInt4:
            return static_cast<double>(
                    reinterpret_cast<uint32_t const*>(element)[component]);

        case MaterialParameterValidator::ValueType::Float:
        case MaterialParameterValidator::ValueType::Float2:
        case MaterialParameterValidator::ValueType::Float3:
        case MaterialParameterValidator::ValueType::Float4:
        case MaterialParameterValidator::ValueType::Mat3:
        case MaterialParameterValidator::ValueType::Mat4:
            return static_cast<double>(
                    reinterpret_cast<float const*>(element)[component]);

        case MaterialParameterValidator::ValueType::Unknown:
            break;
    }
    return 0.0;
}

MaterialParameterValidator::Report makeReport(
        MaterialParameterValidator::Status const status, size_t const ruleIndex,
        size_t const elementIndex = SIZE_MAX, size_t const componentIndex = SIZE_MAX,
        double const observed = 0.0) noexcept {
    return { status, ruleIndex, elementIndex, componentIndex, observed };
}

MaterialParameterValidator::Report validateValueComponents(
        MaterialParameterValidator::Value const& value,
        MaterialParameterValidator::ValueType const expectedType,
        MaterialParameterValidator::Range const& range,
        bool const allowMaterialRepresentation) noexcept {
    using ValueType = MaterialParameterValidator::ValueType;
    using Status = MaterialParameterValidator::Status;

    if (value.data == nullptr) {
        return makeReport(Status::MissingValue, 0);
    }
    if (value.type == ValueType::Unknown) {
        return makeReport(Status::TypeMismatch, 0);
    }

    size_t const components = MaterialParameterValidator::componentsPerValue(value.type);
    size_t const componentBytes = MaterialParameterValidator::componentSize(value.type);
    if (components == 0 || componentBytes == 0) {
        return makeReport(Status::TypeMismatch, 0);
    }
    if (value.count == 0) {
        return makeReport(Status::Accepted, 0);
    }
    if (value.elementSize != components * componentBytes) {
        return makeReport(Status::TypeMismatch, 0);
    }
    if (value.count > std::numeric_limits<size_t>::max() / components) {
        return makeReport(Status::InvalidTable, 0);
    }

    bool compatible = value.type == expectedType;
    if (!compatible && allowMaterialRepresentation) {
        if (isBoolType(expectedType) && isUIntType(value.type) &&
                MaterialParameterValidator::componentsPerValue(expectedType) == components) {
            compatible = true;
        }
        if (expectedType == ValueType::Mat3 && value.type == ValueType::Float3) {
            compatible = true;
        }
    }
    if (!compatible) {
        return makeReport(Status::TypeMismatch, 0, 0, 0,
                static_cast<double>(static_cast<uint32_t>(value.type)));
    }

    for (size_t elementIndex = 0; elementIndex < value.count; ++elementIndex) {
        char const* const element =
                static_cast<char const*>(value.data) + elementIndex * value.elementSize;
        for (size_t componentIndex = 0; componentIndex < components; ++componentIndex) {
            double const observed = readComponent(value.type, element, componentIndex);
            if (isFloatType(value.type) && !std::isfinite(observed)) {
                return makeReport(Status::NonFiniteValue, 0, elementIndex,
                        componentIndex, observed);
            }
            if (!range.contains(observed)) {
                return makeReport(Status::OutOfRange, 0, elementIndex, componentIndex, observed);
            }
        }
    }

    return makeReport(Status::Accepted, 0);
}

} // anonymous namespace

MaterialParameterValidator::MaterialParameterValidator() noexcept {
    mRules.reserve(MAX_RULES);
}

MaterialParameterValidator::MaterialParameterValidator(
        BufferInterfaceBlock const& block) noexcept
        : MaterialParameterValidator() {
    for (BufferInterfaceBlock::FieldInfo const& field : block.getFieldInfoList()) {
        ValueType const type = typeFromUniformType(field.type);
        if (type == ValueType::Unknown) {
            continue;
        }

        Rule rule{};
        rule.expectedType = type;
        rule.componentCount = static_cast<uint8_t>(componentsPerValue(type));
        rule.elementCount = static_cast<uint16_t>(std::min<uint32_t>(
                std::max<uint32_t>(1u, field.size),
                std::numeric_limits<uint16_t>::max()));
        rule.range = defaultRange(type);

        size_t const nameLength = std::min<size_t>(field.name.size(), MAX_NAME_LENGTH);
        std::memcpy(rule.name, field.name.data(), nameLength);
        rule.nameLength = static_cast<uint16_t>(nameLength);

        addRule(rule);
    }
}

MaterialParameterValidator::MaterialParameterValidator(
        Rule const* const rules, size_t const count) noexcept
        : MaterialParameterValidator() {
    size_t const acceptedCount = std::min(count, MAX_RULES);
    for (size_t i = 0; i < acceptedCount; ++i) {
        addRule(rules[i]);
    }
    if (count > MAX_RULES) {
        mCapacityExceeded = true;
    }
}

MaterialParameterValidator::Status MaterialParameterValidator::addRule(Rule rule) noexcept {
    if (mRules.size() >= MAX_RULES) {
        mCapacityExceeded = true;
        return Status::TableFull;
    }
    if (rule.nameLength == 0 || rule.nameLength > MAX_NAME_LENGTH) {
        return Status::InvalidRule;
    }

    rule.magic = RULE_MAGIC;
    rule.checksum = 0;
    rule.checksum = computeChecksum(rule);
    if (!isRuleValid(rule)) {
        return Status::InvalidRule;
    }

    mRules.push_back(rule);
    indexRule(mRules.size() - 1);
    return Status::Accepted;
}

bool MaterialParameterValidator::isRuleValid(Rule const& rule) noexcept {
    if (rule.magic != RULE_MAGIC) {
        return false;
    }
    if (rule.nameLength == 0 || rule.nameLength > MAX_NAME_LENGTH) {
        return false;
    }
    if (rule.elementCount == 0) {
        return false;
    }
    if (!rule.range.isValid()) {
        return false;
    }

    size_t const expectedComponents = componentsPerValue(rule.expectedType);
    if (expectedComponents == 0 || rule.componentCount != expectedComponents) {
        return false;
    }
    if (rule.checksum != computeChecksum(rule)) {
        return false;
    }
    return true;
}

size_t MaterialParameterValidator::componentsPerValue(ValueType const type) noexcept {
    switch (type) {
        case ValueType::Bool:
        case ValueType::Float:
        case ValueType::Int:
        case ValueType::UInt:
            return 1;
        case ValueType::Bool2:
        case ValueType::Float2:
        case ValueType::Int2:
        case ValueType::UInt2:
            return 2;
        case ValueType::Bool3:
        case ValueType::Float3:
        case ValueType::Int3:
        case ValueType::UInt3:
            return 3;
        case ValueType::Bool4:
        case ValueType::Float4:
        case ValueType::Int4:
        case ValueType::UInt4:
            return 4;
        case ValueType::Mat3:
            return 9;
        case ValueType::Mat4:
            return 16;
        case ValueType::Unknown:
            return 0;
    }
    return 0;
}

size_t MaterialParameterValidator::componentSize(ValueType const type) noexcept {
    return isBoolType(type) ? 1 : 4;
}

MaterialParameterValidator::ValueType MaterialParameterValidator::typeFromUniformType(
        backend::UniformType const type) noexcept {
    switch (type) {
        case backend::UniformType::BOOL: return ValueType::Bool;
        case backend::UniformType::BOOL2: return ValueType::Bool2;
        case backend::UniformType::BOOL3: return ValueType::Bool3;
        case backend::UniformType::BOOL4: return ValueType::Bool4;
        case backend::UniformType::FLOAT: return ValueType::Float;
        case backend::UniformType::FLOAT2: return ValueType::Float2;
        case backend::UniformType::FLOAT3: return ValueType::Float3;
        case backend::UniformType::FLOAT4: return ValueType::Float4;
        case backend::UniformType::INT: return ValueType::Int;
        case backend::UniformType::INT2: return ValueType::Int2;
        case backend::UniformType::INT3: return ValueType::Int3;
        case backend::UniformType::INT4: return ValueType::Int4;
        case backend::UniformType::UINT: return ValueType::UInt;
        case backend::UniformType::UINT2: return ValueType::UInt2;
        case backend::UniformType::UINT3: return ValueType::UInt3;
        case backend::UniformType::UINT4: return ValueType::UInt4;
        case backend::UniformType::MAT3: return ValueType::Mat3;
        case backend::UniformType::MAT4: return ValueType::Mat4;
        case backend::UniformType::STRUCT: break;
    }
    return ValueType::Unknown;
}

char const* MaterialParameterValidator::toString(Status const status) noexcept {
    switch (status) {
        case Status::Accepted: return "accepted";
        case Status::MissingParameter: return "missing parameter";
        case Status::MissingValue: return "missing value";
        case Status::TypeMismatch: return "parameter type mismatch";
        case Status::OutOfRange: return "parameter value out of range";
        case Status::NonFiniteValue: return "parameter value is NaN or infinite";
        case Status::InvalidRule: return "invalid validation rule";
        case Status::InvalidTable: return "tampered or invalid validation table";
        case Status::TableFull: return "validation table capacity exhausted";
    }
    return "unknown validation status";
}

MaterialParameterValidator::Report MaterialParameterValidator::validate(
        std::string_view const name, Value const& value) const noexcept {
    auto const it = mIndex.find(name);
    if (it == mIndex.end()) {
        Report report = makeReport(Status::MissingParameter, SIZE_MAX);
        mRejected.fetch_add(1, std::memory_order_relaxed);
        return report;
    }
    return validateStoredRule(it->second, value);
}

MaterialParameterValidator::Report MaterialParameterValidator::validate(
        size_t const ruleIndex, Value const& value) const noexcept {
    return validateStoredRule(ruleIndex, value);
}

MaterialParameterValidator::Report MaterialParameterValidator::validateField(
        BufferInterfaceBlock::FieldInfo const& field, Value const& value) const noexcept {
    ValueType const expectedType = typeFromUniformType(field.type);
    if (expectedType == ValueType::Unknown) {
        return makeReport(Status::Accepted, SIZE_MAX);
    }

    Range const range = defaultRange(expectedType);
    Report report = validateValueComponents(value, expectedType, range, true);
    if (!report.accepted()) {
        mRejected.fetch_add(1, std::memory_order_relaxed);
    }
    return report;
}

MaterialParameterValidator::Report MaterialParameterValidator::validateStoredRule(
        size_t const ruleIndex, Value const& value) const noexcept {
    if (ruleIndex >= mRules.size()) {
        Report report = makeReport(Status::InvalidRule, ruleIndex);
        mRejected.fetch_add(1, std::memory_order_relaxed);
        return report;
    }

    Rule const& storedRule = mRules[ruleIndex];
    if (!isRuleValid(storedRule)) {
        Report report = makeReport(Status::InvalidTable, ruleIndex);
        mRejected.fetch_add(1, std::memory_order_relaxed);
        return report;
    }

    Report report = validateRule(storedRule, value, false);
    report.ruleIndex = ruleIndex;
    if (!report.accepted()) {
        mRejected.fetch_add(1, std::memory_order_relaxed);
    }
    return report;
}

MaterialParameterValidator::Report MaterialParameterValidator::validateRule(
        Rule const& rule, Value const& value,
        bool const allowMaterialRepresentation) const noexcept {
    return validateValueComponents(value, rule.expectedType, rule.range,
            allowMaterialRepresentation);
}

void MaterialParameterValidator::indexRule(size_t const index) noexcept {
    Rule const& rule = mRules[index];
    mIndex.emplace(std::string_view(rule.name, rule.nameLength), index);
}

uint32_t MaterialParameterValidator::computeChecksum(Rule const& rule) noexcept {
    uint32_t hash = UINT32_C(0x811c9dc5);
    hash = hashBytes(&rule.range.min, sizeof(rule.range.min), hash);
    hash = hashBytes(&rule.range.max, sizeof(rule.range.max), hash);
    hash = hashBytes(&rule.magic, sizeof(rule.magic), hash);
    hash = hashBytes(&rule.nameLength, sizeof(rule.nameLength), hash);
    hash = hashBytes(&rule.elementCount, sizeof(rule.elementCount), hash);
    hash = hashBytes(&rule.expectedType, sizeof(rule.expectedType), hash);
    hash = hashBytes(&rule.componentCount, sizeof(rule.componentCount), hash);
    hash = hashBytes(&rule.reserved, sizeof(rule.reserved), hash);
    hash = hashBytes(rule.name, rule.nameLength, hash);
    return hash;
}

} // namespace filament
