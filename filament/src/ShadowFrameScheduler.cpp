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

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace filament {

ShadowFrameScheduler::ShadowFrameScheduler(ShadowBudgetConfig config) noexcept
        : mConfig(config) {
    normalizeConfig();
}

void ShadowFrameScheduler::normalizeConfig() noexcept {
    // Resolution tiers are powers of two and shadow maps are at least 8 texels.
    mConfig.minResolution = std::max<uint32_t>(8u, roundDownToPowerOfTwo(mConfig.minResolution));
    mConfig.maxResolution = std::max(mConfig.minResolution,
            roundDownToPowerOfTwo(mConfig.maxResolution));
    if (mConfig.starvationFrames == 0) {
        mConfig.starvationFrames = 1;
    }
}

uint32_t ShadowFrameScheduler::roundDownToPowerOfTwo(uint32_t value) noexcept {
    if (value == 0) {
        return 0;
    }
    uint32_t result = 1u;
    while (result <= (value >> 1u)) {
        result <<= 1u;
    }
    return result;
}

uint32_t ShadowFrameScheduler::clampResolutionTier(uint32_t resolution,
        uint32_t const minResolution, uint32_t const maxResolution) noexcept {
    uint32_t tier = roundDownToPowerOfTwo(std::max(resolution, minResolution));
    tier = std::min(tier, maxResolution);
    tier = std::max(tier, minResolution);
    return tier;
}

uint64_t ShadowFrameScheduler::updateCost(uint32_t const resolution,
        uint32_t const mapCount) noexcept {
    return uint64_t(resolution) * uint64_t(resolution) * uint64_t(mapCount);
}

void ShadowFrameScheduler::setConfig(ShadowBudgetConfig config) noexcept {
    mConfig = config;
    normalizeConfig();
}

ShadowLightEntry* ShadowFrameScheduler::findMutable(utils::Entity const light) noexcept {
    for (ShadowLightEntry& entry : mRows) {
        if (entry.light == light) {
            return &entry;
        }
    }
    return nullptr;
}

ShadowLightEntry const* ShadowFrameScheduler::find(utils::Entity const light) const noexcept {
    for (ShadowLightEntry const& entry : mRows) {
        if (entry.light == light) {
            return &entry;
        }
    }
    return nullptr;
}

bool ShadowFrameScheduler::upsertLight(utils::Entity const light, float importance,
        uint32_t const requestedResolution, uint32_t const mapCount) noexcept {
    float const safeImportance = (importance >= 0.0f) ? importance : 0.0f;
    if (ShadowLightEntry* existing = findMutable(light)) {
        existing->importance = safeImportance;
        existing->requestedResolution = requestedResolution;
        existing->mapCount = std::max<uint32_t>(1u, mapCount);
        return false;
    }
    ShadowLightEntry entry;
    entry.light = light;
    entry.importance = safeImportance;
    entry.lastUpdatedFrame = 0;
    entry.resolution = 0;
    entry.staleness = NEVER_STALE;
    entry.requestedResolution = requestedResolution;
    entry.mapCount = std::max<uint32_t>(1u, mapCount);
    entry.newlyEntered = true;
    entry.dirty = false;
    mRows.push_back(entry);
    return true;
}

void ShadowFrameScheduler::sync(std::vector<ShadowLightDescriptor> const& lights) noexcept {
    for (ShadowLightDescriptor const& descriptor : lights) {
        upsertLight(descriptor.light, descriptor.importance,
                descriptor.requestedResolution, descriptor.mapCount);
    }

    // Remove rows for lights that are no longer part of the frame (deleted, hidden, or
    // no longer shadow-casting). The table stays compact and contiguous.
    mRows.erase(std::remove_if(mRows.begin(), mRows.end(),
            [&lights](ShadowLightEntry const& entry) noexcept {
                for (ShadowLightDescriptor const& descriptor : lights) {
                    if (descriptor.light == entry.light) {
                        return false;
                    }
                }
                return true;
            }), mRows.end());
}

bool ShadowFrameScheduler::removeLight(utils::Entity const light) noexcept {
    for (auto it = mRows.begin(); it != mRows.end(); ++it) {
        if (it->light == light) {
            mRows.erase(it);
            return true;
        }
    }
    return false;
}

void ShadowFrameScheduler::setImportance(utils::Entity const light, float importance) noexcept {
    if (ShadowLightEntry* entry = findMutable(light)) {
        entry->importance = (importance >= 0.0f) ? importance : 0.0f;
    }
}

void ShadowFrameScheduler::markDirty(utils::Entity const light) noexcept {
    if (ShadowLightEntry* entry = findMutable(light)) {
        entry->dirty = true;
    }
}

void ShadowFrameScheduler::clear() noexcept {
    mRows.clear();
    mOrderScratch.clear();
    mLastPlan = ShadowFramePlan{};
}

uint32_t ShadowFrameScheduler::stalenessAt(ShadowLightEntry const& entry,
        uint64_t const frame) const noexcept {
    if (entry.lastUpdatedFrame == 0) {
        return NEVER_STALE;
    }
    if (frame <= entry.lastUpdatedFrame) {
        return 0;
    }
    return static_cast<uint32_t>(frame - entry.lastUpdatedFrame);
}

bool ShadowFrameScheduler::isUrgent(ShadowLightEntry const& entry) const noexcept {
    return entry.newlyEntered || entry.dirty ||
            entry.lastUpdatedFrame == 0 ||
            entry.staleness >= mConfig.starvationFrames;
}

uint32_t ShadowFrameScheduler::affordableResolution(ShadowLightEntry const& entry,
        uint64_t const remainingBudget) const noexcept {
    uint32_t tier = clampResolutionTier(entry.requestedResolution,
            mConfig.minResolution, mConfig.maxResolution);
    while (true) {
        if (updateCost(tier, entry.mapCount) <= remainingBudget) {
            return tier;
        }
        if (tier <= mConfig.minResolution) {
            return 0; // Even the minimum tier does not fit.
        }
        tier >>= 1u;
        tier = std::max(tier, mConfig.minResolution);
    }
}

ShadowFramePlan const& ShadowFrameScheduler::allocate(uint64_t const frame) noexcept {
    mStats.framesAllocated++;

    ShadowFramePlan& plan = mLastPlan;
    plan.frame = frame;
    plan.texelBudget = mConfig.texelBudget;
    plan.budgetUsed = 0;
    plan.budgetRemaining = 0;
    plan.updatedCount = 0;
    plan.deferredCount = 0;
    plan.urgentCount = 0;
    plan.budgetInsufficient = false;

    size_t const rowCount = mRows.size();
    plan.decisions.clear();
    plan.decisions.resize(rowCount);

    for (uint32_t i = 0; i < rowCount; ++i) {
        ShadowLightEntry& entry = mRows[i];
        entry.staleness = stalenessAt(entry, frame);
        ShadowUpdateDecision& decision = plan.decisions[i];
        decision = ShadowUpdateDecision{};
        decision.light = entry.light;
        decision.tableIndex = i;
        decision.order = DEFERRED_ORDER;
        decision.stalenessBefore = entry.staleness;
    }

    // Candidate order: urgent (new / dirty / starved) first, then importance descending,
    // then longest-waiting (staleness / oldest last-update) for round-robin rotation,
    // with the entity id as a deterministic tie-break.
    mOrderScratch.resize(rowCount);
    for (uint32_t i = 0; i < rowCount; ++i) {
        mOrderScratch[i] = i;
    }
    std::sort(mOrderScratch.begin(), mOrderScratch.end(),
            [this](uint32_t const lhsIndex, uint32_t const rhsIndex) noexcept {
        ShadowLightEntry const& lhs = mRows[lhsIndex];
        ShadowLightEntry const& rhs = mRows[rhsIndex];
        bool const lhsUrgent = isUrgent(lhs);
        bool const rhsUrgent = isUrgent(rhs);
        if (lhsUrgent != rhsUrgent) {
            return lhsUrgent > rhsUrgent;
        }
        if (lhs.importance != rhs.importance) {
            return lhs.importance > rhs.importance;
        }
        if (lhs.staleness != rhs.staleness) {
            return lhs.staleness > rhs.staleness;
        }
        if (lhs.lastUpdatedFrame != rhs.lastUpdatedFrame) {
            return lhs.lastUpdatedFrame < rhs.lastUpdatedFrame;
        }
        return lhs.light.getId() < rhs.light.getId();
    });

    uint64_t remainingBudget = mConfig.texelBudget; // 0 means unlimited.
    uint32_t servedCount = 0;
    uint32_t serviceOrder = 0;
    bool budgetBlockedCandidate = false;

    for (uint32_t const rowIndex : mOrderScratch) {
        ShadowLightEntry& entry = mRows[rowIndex];
        ShadowUpdateDecision& decision = plan.decisions[rowIndex];
        decision.urgent = isUrgent(entry);

        bool const countBudgetLeft =
                mConfig.maxUpdatesPerFrame == 0 || servedCount < mConfig.maxUpdatesPerFrame;

        uint32_t assignedResolution = 0;
        uint64_t assignedCost = 0;

        if (countBudgetLeft) {
            if (mConfig.texelBudget == 0) {
                assignedResolution = clampResolutionTier(entry.requestedResolution,
                        mConfig.minResolution, mConfig.maxResolution);
            } else {
                assignedResolution = affordableResolution(entry, remainingBudget);
                if (assignedResolution != 0) {
                    assignedCost = updateCost(assignedResolution, entry.mapCount);
                    if (assignedCost > remainingBudget) {
                        // Defensive: affordableResolution already guarantees the fit.
                        assignedResolution = 0;
                    } else {
                        remainingBudget -= assignedCost;
                    }
                }
            }
        }

        if (assignedResolution != 0) {
            decision.update = true;
            decision.resolution = assignedResolution;
            decision.cost = assignedCost;
            decision.order = serviceOrder++;

            // The table's resolution column reports the tier assigned for this frame.
            entry.resolution = assignedResolution;

            ++servedCount;
            ++mStats.updatesScheduled;
            plan.budgetUsed += assignedCost;
            if (decision.urgent) {
                ++plan.urgentCount;
            }
        } else {
            decision.update = false;
            ++mStats.updatesDeferred;
            // A candidate that wanted to update but was blocked by the texel budget (not by
            // the per-frame count cap) is the "budget insufficient" edge case.
            if (countBudgetLeft && mConfig.texelBudget != 0) {
                budgetBlockedCandidate = true;
            }
        }
    }

    plan.updatedCount = servedCount;
    plan.deferredCount = static_cast<uint32_t>(rowCount - servedCount);
    plan.budgetRemaining = (mConfig.texelBudget == 0) ? 0 : remainingBudget;
    plan.budgetInsufficient = budgetBlockedCandidate;
    if (plan.budgetInsufficient) {
        ++mStats.budgetInsufficientFrames;
    }

    return plan;
}

void ShadowFrameScheduler::commitUpdate(utils::Entity const light,
        uint64_t const frame, uint32_t const resolution) noexcept {
    ShadowLightEntry* entry = findMutable(light);
    if (entry == nullptr) {
        return;
    }
    entry->lastUpdatedFrame = frame;
    if (resolution != 0) {
        entry->resolution = resolution;
    }
    entry->staleness = 0;
    entry->newlyEntered = false;
    entry->dirty = false;
}

void ShadowFrameScheduler::commitFrame(uint64_t const frame) noexcept {
    for (ShadowUpdateDecision const& decision : mLastPlan.decisions) {
        if (decision.update && decision.tableIndex < mRows.size()) {
            ShadowLightEntry& entry = mRows[decision.tableIndex];
            entry.lastUpdatedFrame = frame;
            if (decision.resolution != 0) {
                entry.resolution = decision.resolution;
            }
            entry.staleness = 0;
            entry.newlyEntered = false;
            entry.dirty = false;
        }
    }
}

ShadowUpdateDecision const* ShadowFrameScheduler::decisionFor(
        utils::Entity const light) const noexcept {
    for (ShadowUpdateDecision const& decision : mLastPlan.decisions) {
        if (decision.light == light) {
            return &decision;
        }
    }
    return nullptr;
}

bool ShadowFrameScheduler::isScheduled(utils::Entity const light) const noexcept {
    ShadowUpdateDecision const* decision = decisionFor(light);
    return decision != nullptr && decision->update;
}

} // namespace filament
