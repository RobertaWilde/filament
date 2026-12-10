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

#include <utils/Hash.h>
#include <utils/ResourceLoadRecovery.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using utils::IResourceChunkSource;
using utils::ResourceRecoveryConfig;
using utils::ResourceRecoveryState;
using utils::ResourceRecoveryStatus;
using utils::ResourceLoadRecovery;
using utils::Slice;

uint32_t crc32Of(const std::vector<uint8_t>& data) {
    std::vector<uint32_t> table;
    utils::hash::crc32GenerateTable(table);
    return utils::hash::crc32Update(0, data.data(), data.size(), table);
}

std::vector<uint8_t> makePattern(size_t size, uint8_t seed) {
    std::vector<uint8_t> data(size);
    for (size_t i = 0; i < size; ++i) {
        const uint32_t value = static_cast<uint32_t>(seed) +
                static_cast<uint32_t>(i) * 31u + static_cast<uint32_t>(i >> 8);
        data[i] = static_cast<uint8_t>(value & 0xffu);
    }
    return data;
}

std::vector<uint8_t> chunkBytes(const std::vector<uint8_t>& data, uint32_t chunkSize,
        uint32_t index) {
    const size_t offset = static_cast<size_t>(index) * chunkSize;
    const size_t length = std::min<size_t>(chunkSize, data.size() - offset);
    return std::vector<uint8_t>(data.begin() + static_cast<ptrdiff_t>(offset),
            data.begin() + static_cast<ptrdiff_t>(offset + length));
}

class PatternChunkSource final : public IResourceChunkSource {
public:
    PatternChunkSource(std::vector<uint8_t> data, uint32_t chunkSize)
            : mData(std::move(data)), mChunkSize(chunkSize) {}

    bool readChunk(uint32_t index, std::vector<uint8_t>& destination,
            uint32_t& crc32) override {
        const size_t offset = static_cast<size_t>(index) * mChunkSize;
        if (offset >= mData.size()) {
            return false;
        }
        destination = chunkBytes(mData, mChunkSize, index);
        crc32 = crc32Of(destination);
        return true;
    }

private:
    std::vector<uint8_t> mData;
    uint32_t mChunkSize;
};

class TempRecoveryDirectory {
public:
    explicit TempRecoveryDirectory(std::string name) {
        static std::uint64_t counter = 0;
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        mPath = fs::temp_directory_path() /
                ("filament-resource-recovery-" + name + "-" + std::to_string(now) + "-" +
                        std::to_string(++counter));
        fs::create_directories(mPath);
    }

    ~TempRecoveryDirectory() {
        std::error_code error;
        fs::remove_all(mPath, error);
    }

    const fs::path& path() const noexcept {
        return mPath;
    }

    fs::path operator/(const std::string& child) const {
        return mPath / child;
    }

private:
    fs::path mPath;
};

void overwriteFile(const fs::path& path, const std::string& contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output.is_open());
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    ASSERT_TRUE(output.good());
}

uint64_t journalSequence(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::array<char, 20> header{};
    if (!input.read(header.data(), static_cast<std::streamsize>(header.size()))) {
        return 0;
    }
    uint64_t sequence = 0;
    std::memcpy(&sequence, header.data() + 12, sizeof(sequence));
    return sequence;
}

fs::path findLatestJournal(const fs::path& directory) {
    fs::path newest;
    uint64_t newestSequence = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory)) {
        const std::string filename = entry.path().filename().string();
        if (filename.rfind("journal.", 0) != 0 || !entry.is_regular_file()) {
            continue;
        }
        const uint64_t sequence = journalSequence(entry.path());
        if (newest.empty() || sequence > newestSequence) {
            newest = entry.path();
            newestSequence = sequence;
        }
    }
    return newest;
}

ResourceRecoveryConfig makeConfig(const std::vector<uint8_t>& payload, uint32_t chunkSize,
        uint64_t memoryLimit, std::string resourceId = "material-package") {
    ResourceRecoveryConfig config;
    config.resourceId = std::move(resourceId);
    config.totalSize = payload.size();
    config.chunkSize = chunkSize;
    config.expectedCrc32 = crc32Of(payload);
    config.memoryLimitBytes = memoryLimit;
    return config;
}

} // namespace

TEST(ResourceLoadRecoveryTest, ResumesInterruptedOutOfOrderLoadAndVerifiesPackage) {
    constexpr uint32_t kChunkSize = 4096;
    constexpr uint64_t kMemoryLimit = 512ull * 1024;
    const std::vector<uint8_t> payload = makePattern(100000, 0x37);
    const ResourceRecoveryConfig config = makeConfig(payload, kChunkSize, kMemoryLimit);
    const uint32_t chunkCount = static_cast<uint32_t>(
            (payload.size() + kChunkSize - 1) / kChunkSize);

    std::unique_ptr<ResourceLoadRecovery> recovery =
            ResourceLoadRecovery::createInMemory(config);
    ASSERT_NE(recovery, nullptr);
    ASSERT_EQ(recovery->start(), ResourceRecoveryStatus::OK);
    EXPECT_EQ(recovery->chunkCount(), chunkCount);

    std::vector<uint32_t> order = {6, 2, 0, 5, 1, 4, 3};
    for (uint32_t index : order) {
        const std::vector<uint8_t> chunk = chunkBytes(payload, kChunkSize, index);
        ASSERT_EQ(recovery->acceptChunk(index, Slice<const uint8_t>(chunk)),
                ResourceRecoveryStatus::OK);
    }

    const std::vector<uint8_t> duplicate = chunkBytes(payload, kChunkSize, 3);
    ASSERT_EQ(recovery->acceptChunk(3, Slice<const uint8_t>(duplicate)),
            ResourceRecoveryStatus::OK);

    ASSERT_EQ(recovery->interrupt(), ResourceRecoveryStatus::OK);
    EXPECT_EQ(recovery->state(), ResourceRecoveryState::INTERRUPTED);
    EXPECT_EQ(recovery->report().completedChunks, order.size());
    EXPECT_LE(recovery->memoryUsageBytes(), config.memoryLimitBytes);
    EXPECT_FALSE(recovery->report().missingChunks.empty());

    ASSERT_EQ(recovery->resume(), ResourceRecoveryStatus::OK);
    PatternChunkSource source(payload, kChunkSize);
    ASSERT_EQ(recovery->recoverFrom(source), ResourceRecoveryStatus::OK);
    ASSERT_EQ(recovery->finalize(), ResourceRecoveryStatus::OK);

    EXPECT_EQ(recovery->state(), ResourceRecoveryState::COMPLETE);
    EXPECT_TRUE(recovery->report().isConsistent());
    EXPECT_EQ(recovery->report().actualCrc32, config.expectedCrc32);
    EXPECT_EQ(recovery->package().size(), payload.size());
    EXPECT_TRUE(Slice<const uint8_t>(payload) == recovery->package());
    EXPECT_LE(recovery->memoryUsageBytes(), config.memoryLimitBytes);
    EXPECT_EQ(recovery->report().missingChunks.empty(), true);

    const std::vector<uint8_t> extra = chunkBytes(payload, kChunkSize, 0);
    EXPECT_EQ(recovery->acceptChunk(0, Slice<const uint8_t>(extra)),
            ResourceRecoveryStatus::ILLEGAL_STATE);
}

TEST(ResourceLoadRecoveryTest, BudgetRejectsOversizedPackageBeforeAllocation) {
    ResourceRecoveryConfig config;
    config.resourceId = "oversized-material";
    config.totalSize = 8ull * 1024ull * 1024ull;
    config.chunkSize = 64u * 1024u;
    config.memoryLimitBytes = 1ull * 1024ull * 1024ull;

    std::unique_ptr<ResourceLoadRecovery> recovery =
            ResourceLoadRecovery::createInMemory(config);
    ASSERT_NE(recovery, nullptr);
    EXPECT_EQ(recovery->start(), ResourceRecoveryStatus::MEMORY_LIMIT_EXCEEDED);
    EXPECT_EQ(recovery->state(), ResourceRecoveryState::FAILED);
    EXPECT_TRUE(recovery->package().empty());
    EXPECT_LE(recovery->memoryUsageBytes(), static_cast<size_t>(config.memoryLimitBytes));
}

TEST(ResourceLoadRecoveryTest, ValidatesManifestAndChunkBoundaries) {
    ResourceRecoveryConfig invalidChunkSize = makeConfig(makePattern(16, 1), 4, 1024);
    invalidChunkSize.chunkSize = 0;
    std::unique_ptr<ResourceLoadRecovery> recovery =
            ResourceLoadRecovery::createInMemory(invalidChunkSize);
    EXPECT_EQ(recovery->start(), ResourceRecoveryStatus::INVALID_ARGUMENT);

    const std::vector<uint8_t> payload = makePattern(10, 2);
    const ResourceRecoveryConfig config = makeConfig(payload, 4, 4096);
    recovery = ResourceLoadRecovery::createInMemory(config);
    ASSERT_EQ(recovery->start(), ResourceRecoveryStatus::OK);

    const std::vector<uint8_t> tooLong(5, 0xaa);
    EXPECT_EQ(recovery->acceptChunk(0, Slice<const uint8_t>(tooLong)),
            ResourceRecoveryStatus::CHUNK_SIZE_MISMATCH);
    EXPECT_FALSE(recovery->isChunkComplete(0));

    const std::vector<uint8_t> chunk0 = chunkBytes(payload, 4, 0);
    EXPECT_EQ(recovery->acceptChunk(99, Slice<const uint8_t>(chunk0)),
            ResourceRecoveryStatus::CHUNK_OUT_OF_RANGE);

    EXPECT_EQ(recovery->acceptChunk(0, Slice<const uint8_t>(chunk0), 0xdeadbeefu),
            ResourceRecoveryStatus::CHECKSUM_MISMATCH);
    EXPECT_FALSE(recovery->isChunkComplete(0));
}

TEST(ResourceLoadRecoveryTest, FinalChecksumRejectsTamperedPackage) {
    constexpr uint32_t kChunkSize = 1000;
    std::vector<uint8_t> payload = makePattern(5000, 0x51);
    const ResourceRecoveryConfig config = makeConfig(payload, kChunkSize, 64ull * 1024);

    std::vector<uint8_t> tampered = payload;
    tampered[123] ^= 0xffu;

    std::unique_ptr<ResourceLoadRecovery> recovery =
            ResourceLoadRecovery::createInMemory(config);
    ASSERT_EQ(recovery->start(), ResourceRecoveryStatus::OK);
    PatternChunkSource source(tampered, kChunkSize);
    ASSERT_EQ(recovery->recoverFrom(source), ResourceRecoveryStatus::OK);

    EXPECT_EQ(recovery->finalize(), ResourceRecoveryStatus::CHECKSUM_MISMATCH);
    EXPECT_EQ(recovery->state(), ResourceRecoveryState::FAILED);
    EXPECT_NE(recovery->report().actualCrc32, config.expectedCrc32);
    EXPECT_FALSE(recovery->report().isConsistent());
}

TEST(ResourceLoadRecoveryTest, FileBackedRecoveryFallsBackAndRepairsHalfWrittenState) {
    constexpr uint32_t kChunkSize = 16384;
    constexpr uint64_t kMemoryLimit = 2ull * 1024ull * 1024ull;
    const std::vector<uint8_t> payload = makePattern(120000, 0x6b);
    const ResourceRecoveryConfig config = makeConfig(payload, kChunkSize, kMemoryLimit,
            "filament-material-package");

    TempRecoveryDirectory directory("file-backed");
    {
        std::unique_ptr<ResourceLoadRecovery> first =
                ResourceLoadRecovery::createFileBacked(config, directory.path().string());
        ASSERT_NE(first, nullptr);
        ASSERT_EQ(first->start(), ResourceRecoveryStatus::OK);
        for (uint32_t index = 0; index < 4; ++index) {
            const std::vector<uint8_t> chunk = chunkBytes(payload, kChunkSize, index);
            ASSERT_EQ(first->acceptChunk(index, Slice<const uint8_t>(chunk)),
                    ResourceRecoveryStatus::OK);
        }
        EXPECT_LE(first->memoryUsageBytes(), config.memoryLimitBytes);
        first.reset();
    }

    const fs::path latestJournalPath = findLatestJournal(directory.path());
    ASSERT_FALSE(latestJournalPath.empty());
    overwriteFile(latestJournalPath, std::string(128, 'x'));

    const fs::path corruptedChunk = directory / "chunks" / "chunk-00000001.bin";
    ASSERT_TRUE(fs::exists(corruptedChunk));
    overwriteFile(corruptedChunk, "broken-half-chunk");

    const fs::path partialTemporary = directory / "chunks" / "chunk-00000004.bin.tmp";
    overwriteFile(partialTemporary, "partial write from an interrupted process");

    std::unique_ptr<ResourceLoadRecovery> recovered =
            ResourceLoadRecovery::createFileBacked(config, directory.path().string());
    ASSERT_NE(recovered, nullptr);
    ASSERT_EQ(recovered->start(), ResourceRecoveryStatus::OK);
    EXPECT_EQ(recovered->report().completedChunks, 2u);
    EXPECT_TRUE(recovered->isChunkComplete(0));
    EXPECT_FALSE(recovered->isChunkComplete(1));
    EXPECT_TRUE(recovered->isChunkComplete(2));
    EXPECT_FALSE(recovered->isChunkComplete(3));
    EXPECT_LE(recovered->memoryUsageBytes(), config.memoryLimitBytes);

    const size_t chunk0Offset = 0;
    const size_t chunk0Length = kChunkSize;
    EXPECT_TRUE(std::equal(payload.begin() + chunk0Offset,
            payload.begin() + chunk0Offset + chunk0Length,
            recovered->package().begin() + chunk0Offset));

    PatternChunkSource source(payload, kChunkSize);
    ASSERT_EQ(recovered->recoverFrom(source), ResourceRecoveryStatus::OK);
    ASSERT_EQ(recovered->finalize(), ResourceRecoveryStatus::OK);
    EXPECT_TRUE(recovered->report().isConsistent());
    EXPECT_EQ(recovered->report().actualCrc32, config.expectedCrc32);
    EXPECT_TRUE(Slice<const uint8_t>(payload) == recovered->package());

    recovered->clearDurableState();
    EXPECT_FALSE(fs::exists(directory / "chunks"));
    EXPECT_EQ(fs::directory_iterator(directory.path()), fs::directory_iterator());
}

TEST(ResourceLoadRecoveryTest, CorruptAllJournalsIsRejected) {
    constexpr uint32_t kChunkSize = 4096;
    const std::vector<uint8_t> payload = makePattern(20000, 0x7d);
    const ResourceRecoveryConfig config = makeConfig(payload, kChunkSize, 512ull * 1024);
    TempRecoveryDirectory directory("corrupt-journals");

    {
        std::unique_ptr<ResourceLoadRecovery> first =
                ResourceLoadRecovery::createFileBacked(config, directory.path().string());
        ASSERT_NE(first, nullptr);
        ASSERT_EQ(first->start(), ResourceRecoveryStatus::OK);
        const std::vector<uint8_t> chunk = chunkBytes(payload, kChunkSize, 0);
        ASSERT_EQ(first->acceptChunk(0, Slice<const uint8_t>(chunk)),
                ResourceRecoveryStatus::OK);
    }

    for (const fs::directory_entry& entry : fs::directory_iterator(directory.path())) {
        if (entry.path().filename().string().rfind("journal.", 0) == 0) {
            overwriteFile(entry.path(), "not a checkpoint");
        }
    }

    std::unique_ptr<ResourceLoadRecovery> recovered =
            ResourceLoadRecovery::createFileBacked(config, directory.path().string());
    ASSERT_NE(recovered, nullptr);
    EXPECT_EQ(recovered->start(), ResourceRecoveryStatus::JOURNAL_CORRUPT);
    EXPECT_EQ(recovered->state(), ResourceRecoveryState::FAILED);
}
