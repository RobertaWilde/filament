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

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace filament;
using utils::Entity;

namespace {

Entity entityOf(uint32_t const id) {
    return Entity::import(static_cast<int32_t>(id));
}

ShadowUpdateDecision const* decisionFor(ShadowFrameScheduler const& scheduler, uint32_t const id) {
    return scheduler.decisionFor(entityOf(id));
}

ShadowUpdateDecision allocateOne(uint32_t const requestedResolution, uint64_t const texelBudget,
        uint32_t const mapCount = 1, uint32_t const minResolution = 64,
        uint32_t const maxResolution = 2048) {
    ShadowBudgetConfig config;
    config.texelBudget = texelBudget;
    config.minResolution = minResolution;
    config.maxResolution = maxResolution;
    ShadowFrameScheduler scheduler(config);
    scheduler.upsertLight(entityOf(1), 1.0f, requestedResolution, mapCount);
    ShadowFramePlan const& plan = scheduler.allocate(1);
    return plan.decisions[0];
}

void commitAll(ShadowFrameScheduler& scheduler, ShadowFramePlan const& plan, uint64_t const frame) {
    for (ShadowUpdateDecision const& decision : plan.decisions) {
        if (decision.update) {
            scheduler.commitUpdate(decision.light, frame, decision.resolution);
        }
    }
}

} // namespace

// The table must expose the five mandated columns: light, importance, last-updated frame,
// shadow resolution and staleness.
TEST(ShadowFrameSchedulerTest, TableRecordsLightImportanceFrameResolutionStaleness) {
    ShadowFrameScheduler scheduler;
    Entity const light = entityOf(7);

    EXPECT_TRUE(scheduler.upsertLight(light, 2.5f, 1024, 1));
    EXPECT_FALSE(scheduler.upsertLight(light, 3.0f, 512, 6));

    ShadowLightEntry const* entry = scheduler.find(light);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->light, light);
    EXPECT_FLOAT_EQ(entry->importance, 3.0f);
    EXPECT_EQ(entry->requestedResolution, 512u);
    EXPECT_EQ(entry->mapCount, 6u);
    EXPECT_EQ(entry->lastUpdatedFrame, 0u);
    EXPECT_EQ(entry->resolution, 0u);
    EXPECT_TRUE(entry->newlyEntered);

    scheduler.allocate(1);
    entry = scheduler.find(light);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->staleness, ShadowFrameScheduler::NEVER_STALE);

    scheduler.commitUpdate(light, 7, 512);
    entry = scheduler.find(light);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->lastUpdatedFrame, 7u);
    EXPECT_EQ(entry->resolution, 512u);
    EXPECT_EQ(entry->staleness, 0u);
    EXPECT_FALSE(entry->newlyEntered);

    scheduler.allocate(8);
    EXPECT_EQ(scheduler.find(light)->staleness, 1u);
}

// With an unlimited budget every light is updated every frame at its requested tier, and the
// service order follows importance with the staleness and entity tie-breaks.
TEST(ShadowFrameSchedulerTest, UnlimitedBudgetSchedulesAllAtRequestedResolution) {
    ShadowFrameScheduler scheduler;
    scheduler.upsertLight(entityOf(1), 1.0f, 1024, 1);
    scheduler.upsertLight(entityOf(2), 5.0f, 512, 6);
    scheduler.upsertLight(entityOf(3), 2.0f, 2048, 1);

    ShadowFramePlan const& plan = scheduler.allocate(1);
    EXPECT_EQ(plan.updatedCount, 3u);
    EXPECT_EQ(plan.deferredCount, 0u);
    EXPECT_FALSE(plan.budgetInsufficient);

    EXPECT_TRUE(decisionFor(scheduler, 1)->update);
    EXPECT_TRUE(decisionFor(scheduler, 2)->update);
    EXPECT_TRUE(decisionFor(scheduler, 3)->update);

    EXPECT_EQ(decisionFor(scheduler, 1)->resolution, 1024u);
    EXPECT_EQ(decisionFor(scheduler, 2)->resolution, 512u);
    EXPECT_EQ(decisionFor(scheduler, 3)->resolution, 2048u);

    EXPECT_EQ(decisionFor(scheduler, 2)->order, 0u);
    EXPECT_EQ(decisionFor(scheduler, 3)->order, 1u);
    EXPECT_EQ(decisionFor(scheduler, 1)->order, 2u);

    commitAll(scheduler, plan, 1);
    for (ShadowLightEntry const& entry : scheduler.entries()) {
        EXPECT_EQ(entry.staleness, 0u);
        EXPECT_EQ(entry.lastUpdatedFrame, 1u);
    }
}

// Resolution is chosen from the remaining budget by stepping down power-of-two tiers and
// multiplying by the number of shadow maps the light renders.
TEST(ShadowFrameSchedulerTest, BudgetDeterminesAssignedResolution) {
    EXPECT_EQ(allocateOne(2048, 0).resolution, 2048u);
    EXPECT_EQ(allocateOne(2048, uint64_t(2048) * 2048).resolution, 2048u);
    EXPECT_EQ(allocateOne(2048, 1'100'000).resolution, 1024u);
    EXPECT_EQ(allocateOne(2048, 500'000).resolution, 512u);
    EXPECT_EQ(allocateOne(1024, 65'536).resolution, 256u);
    EXPECT_EQ(allocateOne(1024, 40'000).resolution, 128u);

    ShadowUpdateDecision const point = allocateOne(1024, 1'600'000, 6);
    EXPECT_TRUE(point.update);
    EXPECT_EQ(point.resolution, 512u);
    EXPECT_EQ(point.cost, uint64_t(512) * 512 * 6);

    ShadowUpdateDecision const impossible = allocateOne(1024, 4095);
    EXPECT_FALSE(impossible.update);
    EXPECT_EQ(impossible.resolution, 0u);
}

// Edge: budget smaller than one minimum update defers everything; the table survives and the
// waiting lights are served once the budget is restored.
TEST(ShadowFrameSchedulerTest, InsufficientBudgetDefersAllAndRecovers) {
    ShadowBudgetConfig config;
    config.texelBudget = 100;
    ShadowFrameScheduler scheduler(config);
    scheduler.upsertLight(entityOf(10), 1.0f, 1024, 1);
    scheduler.upsertLight(entityOf(11), 1.0f, 1024, 1);
    scheduler.upsertLight(entityOf(12), 1.0f, 1024, 6);

    ShadowFramePlan const& first = scheduler.allocate(1);
    EXPECT_EQ(first.updatedCount, 0u);
    EXPECT_EQ(first.deferredCount, 3u);
    EXPECT_TRUE(first.budgetInsufficient);
    EXPECT_EQ(scheduler.getStats().budgetInsufficientFrames, 1u);
    EXPECT_FALSE(scheduler.isScheduled(entityOf(10)));
    EXPECT_EQ(scheduler.find(entityOf(10))->staleness, ShadowFrameScheduler::NEVER_STALE);

    // A count cap alone is a slicing decision, not a budget-shortfall flag.
    ShadowBudgetConfig countOnly;
    countOnly.maxUpdatesPerFrame = 1;
    ShadowFrameScheduler countScheduler(countOnly);
    countScheduler.upsertLight(entityOf(20), 1.0f, 1024);
    countScheduler.upsertLight(entityOf(21), 1.0f, 1024);
    ShadowFramePlan const& countPlan = countScheduler.allocate(1);
    EXPECT_EQ(countPlan.updatedCount, 1u);
    EXPECT_FALSE(countPlan.budgetInsufficient);

    scheduler.setConfig(ShadowBudgetConfig{});
    ShadowFramePlan const& recovered = scheduler.allocate(2);
    EXPECT_EQ(recovered.updatedCount, 3u);
    EXPECT_FALSE(recovered.budgetInsufficient);
    commitAll(scheduler, recovered, 2);
    for (uint32_t id : {10u, 11u, 12u}) {
        EXPECT_EQ(scheduler.find(entityOf(id))->lastUpdatedFrame, 2u);
        EXPECT_EQ(scheduler.find(entityOf(id))->staleness, 0u);
    }
}

// Edge: a light that just entered the view is served on the next frame even when the count
// budget is saturated by a higher-importance established light.
TEST(ShadowFrameSchedulerTest, NewLightEnteringViewIsServedImmediately) {
    ShadowBudgetConfig config;
    config.maxUpdatesPerFrame = 1;
    config.starvationFrames = 100;
    ShadowFrameScheduler scheduler(config);

    scheduler.upsertLight(entityOf(30), 100.0f, 1024, 1);
    scheduler.allocate(1);
    scheduler.commitUpdate(entityOf(30), 1, 1024);

    scheduler.upsertLight(entityOf(31), 0.1f, 1024, 1);
    ShadowFramePlan const& plan = scheduler.allocate(2);

    EXPECT_EQ(plan.updatedCount, 1u);
    ShadowUpdateDecision const* newcomer = decisionFor(scheduler, 31);
    ASSERT_NE(newcomer, nullptr);
    EXPECT_TRUE(newcomer->update);
    EXPECT_TRUE(newcomer->urgent);
    EXPECT_EQ(newcomer->order, 0u);
    EXPECT_FALSE(scheduler.isScheduled(entityOf(30)));

    scheduler.commitUpdate(entityOf(31), 2, newcomer->resolution);
    EXPECT_EQ(scheduler.find(entityOf(31))->lastUpdatedFrame, 2u);
    EXPECT_FALSE(scheduler.find(entityOf(31))->newlyEntered);

    // A newcomer under a tight texel budget still gets a slot at the minimum tier.
    ShadowBudgetConfig tight;
    tight.texelBudget = uint64_t(64) * 64;
    ShadowFrameScheduler tightScheduler(tight);
    tightScheduler.upsertLight(entityOf(32), 1.0f, 2048, 1);
    ShadowFramePlan const& tightPlan = tightScheduler.allocate(1);
    EXPECT_EQ(tightPlan.updatedCount, 1u);
    EXPECT_EQ(decisionFor(tightScheduler, 32)->resolution, 64u);
}

// Edge: a deleted light is purged from the table and never appears in later plans; sync()
// reconciles the table to exactly the frame's current light set while preserving state.
TEST(ShadowFrameSchedulerTest, DeletedLightIsPurgedFromTableAndPlan) {
    ShadowFrameScheduler scheduler;
    scheduler.upsertLight(entityOf(40), 1.0f, 1024);
    scheduler.upsertLight(entityOf(41), 1.0f, 1024);
    scheduler.upsertLight(entityOf(42), 1.0f, 1024);

    EXPECT_TRUE(scheduler.removeLight(entityOf(41)));
    EXPECT_FALSE(scheduler.removeLight(entityOf(41)));
    EXPECT_EQ(scheduler.size(), 2u);
    EXPECT_EQ(scheduler.find(entityOf(41)), nullptr);

    ShadowFramePlan const& plan = scheduler.allocate(1);
    EXPECT_EQ(plan.decisions.size(), 2u);
    EXPECT_EQ(decisionFor(scheduler, 41), nullptr);
    EXPECT_NE(decisionFor(scheduler, 40), nullptr);
    EXPECT_NE(decisionFor(scheduler, 42), nullptr);

    scheduler.commitUpdate(entityOf(40), 1, 1024);
    std::vector<ShadowLightDescriptor> current;
    current.push_back({entityOf(40), 7.0f, 2048, 1});
    current.push_back({entityOf(42), 1.0f, 1024, 1});
    scheduler.sync(current);
    EXPECT_EQ(scheduler.size(), 2u);
    EXPECT_EQ(scheduler.find(entityOf(41)), nullptr);
    ShadowLightEntry const* kept = scheduler.find(entityOf(40));
    ASSERT_NE(kept, nullptr);
    EXPECT_FLOAT_EQ(kept->importance, 7.0f);
    EXPECT_EQ(kept->requestedResolution, 2048u);
    EXPECT_EQ(kept->lastUpdatedFrame, 1u);

    scheduler.sync({});
    EXPECT_EQ(scheduler.size(), 0u);
    EXPECT_EQ(scheduler.allocate(2).updatedCount, 0u);

    scheduler.clear();
    EXPECT_EQ(scheduler.size(), 0u);
}

// Edge: the same low-importance light is deferred for several frames while a higher-importance
// light consumes the single slot; staleness promotion must rotate service to it once the
// starvation threshold is reached.
TEST(ShadowFrameSchedulerTest, RepeatedDeferralPromotesStarvedLight) {
    ShadowFrameScheduler scheduler;
    scheduler.upsertLight(entityOf(50), 100.0f, 1024);
    scheduler.upsertLight(entityOf(51), 1.0f, 1024);
    ShadowFramePlan const& seed = scheduler.allocate(1);
    EXPECT_EQ(seed.updatedCount, 2u);
    commitAll(scheduler, seed, 1);

    ShadowBudgetConfig config;
    config.maxUpdatesPerFrame = 1;
    config.starvationFrames = 3;
    scheduler.setConfig(config);

    bool servedAtFrame4 = false;
    for (uint64_t frame = 2; frame <= 6; ++frame) {
        ShadowFramePlan const& plan = scheduler.allocate(frame);
        bool const lowImportanceServed = scheduler.isScheduled(entityOf(51));
        if (frame == 2 || frame == 3) {
            EXPECT_FALSE(lowImportanceServed) << "frame " << frame;
            EXPECT_TRUE(scheduler.isScheduled(entityOf(50)));
        }
        if (frame == 4) {
            EXPECT_TRUE(lowImportanceServed);
            EXPECT_TRUE(decisionFor(scheduler, 51)->urgent);
            servedAtFrame4 = true;
        }
        commitAll(scheduler, plan, frame);
    }
    EXPECT_TRUE(servedAtFrame4);
    EXPECT_EQ(scheduler.find(entityOf(51))->lastUpdatedFrame, 4u);
    EXPECT_GE(scheduler.getStats().updatesScheduled, 6u);
}

// Equal-importance lights rotate fairly via longest-waiting tie-breaking instead of one light
// monopolizing the single per-frame slot.
TEST(ShadowFrameSchedulerTest, EqualImportanceLightsRoundRobin) {
    ShadowFrameScheduler scheduler;
    scheduler.upsertLight(entityOf(60), 1.0f, 1024);
    scheduler.upsertLight(entityOf(61), 1.0f, 1024);
    ShadowFramePlan const& seed = scheduler.allocate(1);
    EXPECT_EQ(seed.updatedCount, 2u);
    commitAll(scheduler, seed, 1);

    ShadowBudgetConfig config;
    config.maxUpdatesPerFrame = 1;
    config.starvationFrames = 100;
    scheduler.setConfig(config);

    std::vector<uint32_t> servedIds;
    for (uint64_t frame = 2; frame <= 5; ++frame) {
        ShadowFramePlan const& plan = scheduler.allocate(frame);
        ASSERT_EQ(plan.updatedCount, 1u);
        for (ShadowUpdateDecision const& decision : plan.decisions) {
            if (decision.update) {
                servedIds.push_back(decision.light.getId());
                scheduler.commitUpdate(decision.light, frame, decision.resolution);
            }
        }
    }
    ASSERT_EQ(servedIds.size(), 4u);
    EXPECT_NE(servedIds[0], servedIds[1]);
    EXPECT_EQ(servedIds[0], servedIds[2]);
    EXPECT_EQ(servedIds[1], servedIds[3]);
}

// Performance gate: one frame's allocation over 200 lights must stay under 0.2 ms. Only
// `allocate()` is timed; the measurement runs after warm-up and is valid in debug (-O0) and
// optimized builds.
TEST(ShadowFrameSchedulerTest, AllocationOf200LightsIsUnder0_2Milliseconds) {
    constexpr uint32_t kLightCount = 200;
    ShadowFrameScheduler scheduler;
    for (uint32_t i = 0; i < kLightCount; ++i) {
        float const importance = 1.0f + static_cast<float>(i % 10) * 0.7f;
        uint32_t const resolution = (i % 3 == 0) ? 1024u : ((i % 3 == 1) ? 512u : 2048u);
        uint32_t const mapCount = (i % 7 == 0) ? 6u : 1u;
        scheduler.upsertLight(entityOf(1000u + i), importance, resolution, mapCount);
    }

    auto runFrame = [&](uint64_t frame) {
        ShadowFramePlan const& plan = scheduler.allocate(frame);
        commitAll(scheduler, plan, frame);
    };
    for (uint64_t frame = 1; frame <= 50; ++frame) {
        runFrame(frame);
    }

    constexpr int kSamples = 1000;
    double bestUs = std::numeric_limits<double>::infinity();
    double sumUs = 0.0;
    double maxUs = 0.0;
    std::vector<double> samples;
    samples.reserve(kSamples);
    for (int i = 0; i < kSamples; ++i) {
        uint64_t const frame = 1000u + static_cast<uint64_t>(i);
        auto const start = std::chrono::steady_clock::now();
        ShadowFramePlan const& plan = scheduler.allocate(frame);
        auto const end = std::chrono::steady_clock::now();
        double const us = std::chrono::duration<double, std::micro>(end - start).count();
        samples.push_back(us);
        bestUs = std::min(bestUs, us);
        maxUs = std::max(maxUs, us);
        sumUs += us;
        commitAll(scheduler, plan, frame);
    }
    std::sort(samples.begin(), samples.end());
    double const p99Us = samples[static_cast<size_t>(kSamples) * 99 / 100];
    double const avgUs = sumUs / kSamples;

    printf("[ShadowFrameScheduler] 200 lights allocate: best=%.3f us avg=%.3f us "
           "p99=%.3f us max=%.3f us (limit 200 us)\n", bestUs, avgUs, p99Us, maxUs);
    RecordProperty("shadow_allocate_200_best_us", bestUs);
    RecordProperty("shadow_allocate_200_avg_us", avgUs);
    RecordProperty("shadow_allocate_200_p99_us", p99Us);

    EXPECT_LT(bestUs, 200.0);
    EXPECT_LT(avgUs, 200.0);
    EXPECT_LT(p99Us, 200.0);
}
