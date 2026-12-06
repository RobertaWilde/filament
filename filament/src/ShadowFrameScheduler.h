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

#ifndef TNT_FILAMENT_SHADOWFRAMESCHEDULER_H
#define TNT_FILAMENT_SHADOWFRAMESCHEDULER_H

#include <utils/Entity.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace filament {

/**
 * Per-frame budget for multi-light shadow updates.
 *
 * The budget is expressed in abstract shadow-render cost units:
 * `resolution^2 * mapCount`, where `mapCount` is the number of shadow maps a light
 * produces in one update (1 for a spotlight, 6 for a point light, and the number of
 * cascades for a directional light). The allocator walks lights in importance order and
 * picks the largest power-of-two resolution tier whose cost fits the remaining budget.
 *
 * A zero budget field means "unlimited" for that dimension, which preserves the historical
 * behavior of refreshing every shadow-casting light at its requested resolution every frame.
 */
struct ShadowBudgetConfig {
    // Total texel-squared cost allowed for shadow updates in one frame. 0 = unlimited.
    uint64_t texelBudget = 0;

    // Maximum number of distinct lights refreshed in one frame (frame slicing count cap).
    // 0 = no count limit.
    uint32_t maxUpdatesPerFrame = 0;

    // Smallest/largest power-of-two resolution (texels) the allocator may assign.
    uint32_t minResolution = 64;
    uint32_t maxResolution = 2048;

    // A light deferred for at least this many frames becomes "urgent" and is served before
    // non-urgent lights. This guarantees round-robin fairness and prevents starvation of
    // low-importance lights under a tight budget.
    uint32_t starvationFrames = 4;
};

/**
 * One row of the shadow scheduling table.
 *
 * The five mandatory columns are:
 *   light              - the light source identity (`utils::Entity`)
 *   importance         - scheduling weight (higher is served first)
 *   lastUpdatedFrame  - frame number of the last successful shadow refresh (0 = never)
 *   resolution         - shadow resolution (texels) assigned/used by the last or planned update
 *   staleness          - consecutive frames without a refresh (`NEVER_STALE` if never updated)
 *
 * The remaining fields carry the per-light inputs needed by the allocator.
 */
struct ShadowLightEntry {
    utils::Entity light;
    float importance = 1.0f;
    uint64_t lastUpdatedFrame = 0;
    uint32_t resolution = 0;
    uint32_t staleness = 0;

    // Desired `LightManager::ShadowOptions::mapSize` (a power of two).
    uint32_t requestedResolution = 1024;

    // Number of shadow maps rendered for this light in a single update
    // (spot = 1, point = 6, directional = shadowCascades).
    uint32_t mapCount = 1;

    // Set on insertion (light just entered the view / became shadow-casting).
    bool newlyEntered = true;

    // Set when the light or its shadow parameters changed and the map should be refreshed.
    bool dirty = false;
};

/**
 * Immutable per-light input used to synchronize the table with the current frame's
 * visible shadow-casting lights.
 */
struct ShadowLightDescriptor {
    utils::Entity light;
    float importance = 1.0f;
    uint32_t requestedResolution = 1024;
    uint32_t mapCount = 1;
};

/**
 * The allocation decision for a single light for one frame.
 */
struct ShadowUpdateDecision {
    utils::Entity light;
    uint32_t tableIndex = 0;
    // Service order within the frame (0-based); DEFERRED_ORDER when not updated.
    uint32_t order = 0;
    bool update = false;             // True when the light's shadow maps are refreshed this frame.
    bool urgent = false;             // Served as newly-entered, dirty, or starved.
    uint32_t resolution = 0;        // Budget-assigned resolution when `update` is true.
    uint32_t stalenessBefore = 0;    // Table staleness at the start of the allocation.
    uint64_t cost = 0;               // Cost consumed by this update (`resolution^2 * mapCount`).
};

/**
 * Result of one `ShadowFrameScheduler::allocate()` call.
 * `decisions` has one entry per table row, in table order; `order` gives the
 * importance/round-robin service sequence for the scheduled lights.
 */
struct ShadowFramePlan {
    uint64_t frame = 0;
    std::vector<ShadowUpdateDecision> decisions;
    uint64_t texelBudget = 0;
    uint64_t budgetUsed = 0;
    uint64_t budgetRemaining = 0;
    uint32_t updatedCount = 0;
    uint32_t deferredCount = 0;
    uint32_t urgentCount = 0;

    // True when at least one candidate could not be served because even the minimum
    // resolution tier did not fit the remaining texel budget.
    bool budgetInsufficient = false;
};

/**
 * Frame-sliced multi-light shadow update scheduler.
 *
 * The scheduler owns the "light / importance / last-updated-frame / resolution / staleness"
 * table and performs a deterministic, allocation-free-after-warmup budget allocation once
 * per frame. It is engine-independent (it only knows `utils::Entity` and plain data) so the
 * allocation policy can be unit-tested without a GPU or `FEngine`.
 *
 * Threading: intended for single-threaded use on the frame/render thread, like the rest of
 * `ShadowMapManager`.
 */
class ShadowFrameScheduler {
public:
    // Sentinel staleness for a light that has never been refreshed.
    static constexpr uint32_t NEVER_STALE = std::numeric_limits<uint32_t>::max();
    static constexpr uint32_t DEFERRED_ORDER = std::numeric_limits<uint32_t>::max();

    explicit ShadowFrameScheduler(ShadowBudgetConfig config = {}) noexcept;

    void setConfig(ShadowBudgetConfig config) noexcept;
    ShadowBudgetConfig const& getConfig() const noexcept { return mConfig; }

    /**
     * Reconcile the table with the frame's current shadow-casting lights.
     * Existing rows keep their scheduling state (last update frame, staleness); new lights
     * are inserted with `newlyEntered = true`; rows absent from `lights` are removed
     * (light deleted from the scene or no longer visible/casting).
     */
    void sync(std::vector<ShadowLightDescriptor> const& lights) noexcept;

    // Insert a light or refresh its importance/resolution/cost inputs. Returns true if inserted.
    bool upsertLight(utils::Entity light, float importance,
            uint32_t requestedResolution, uint32_t mapCount = 1) noexcept;

    // Remove a light by identity (deletion / out of view). Returns true if the row existed.
    bool removeLight(utils::Entity light) noexcept;

    void setImportance(utils::Entity light, float importance) noexcept;
    void markDirty(utils::Entity light) noexcept;
    void clear() noexcept;

    /**
     * Advance to `frame` and allocate the frame budget. The returned plan is owned by the
     * scheduler and remains valid until the next `allocate()` call.
     */
    ShadowFramePlan const& allocate(uint64_t frame) noexcept;

    // Record that a scheduled light's shadow maps were actually rendered this frame.
    void commitUpdate(utils::Entity light, uint64_t frame, uint32_t resolution) noexcept;

    // Commit every light marked update in the most recent plan in a single O(n) pass.
    void commitFrame(uint64_t frame) noexcept;

    // Read-only access to the five-column table.
    size_t size() const noexcept { return mRows.size(); }
    std::vector<ShadowLightEntry> const& entries() const noexcept { return mRows; }
    ShadowLightEntry const* find(utils::Entity light) const noexcept;

    // Queries over the most recent plan (valid after `allocate()`).
    ShadowFramePlan const& lastPlan() const noexcept { return mLastPlan; }
    bool isScheduled(utils::Entity light) const noexcept;
    ShadowUpdateDecision const* decisionFor(utils::Entity light) const noexcept;

    struct Stats {
        uint64_t framesAllocated = 0;
        uint64_t updatesScheduled = 0;
        uint64_t updatesDeferred = 0;
        uint64_t budgetInsufficientFrames = 0;
    };
    Stats const& getStats() const noexcept { return mStats; }

    // Pure policy helpers.
    static uint32_t roundDownToPowerOfTwo(uint32_t value) noexcept;
    static uint32_t clampResolutionTier(uint32_t resolution,
            uint32_t minResolution, uint32_t maxResolution) noexcept;
    static uint64_t updateCost(uint32_t resolution, uint32_t mapCount) noexcept;

private:
    ShadowLightEntry* findMutable(utils::Entity light) noexcept;
    bool isUrgent(ShadowLightEntry const& entry) const noexcept;
    uint32_t stalenessAt(ShadowLightEntry const& entry, uint64_t frame) const noexcept;
    uint32_t affordableResolution(ShadowLightEntry const& entry,
            uint64_t remainingBudget) const noexcept;
    void normalizeConfig() noexcept;

    ShadowBudgetConfig mConfig;
    std::vector<ShadowLightEntry> mRows;
    std::vector<uint32_t> mOrderScratch;
    ShadowFramePlan mLastPlan;
    Stats mStats;
};

} // namespace filament

#endif // TNT_FILAMENT_SHADOWFRAMESCHEDULER_H
