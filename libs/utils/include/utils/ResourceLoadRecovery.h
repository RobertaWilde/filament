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

#ifndef TNT_UTILS_RESOURCELOADRECOVERY_H
#define TNT_UTILS_RESOURCELOADRECOVERY_H

#include <utils/compiler.h>
#include <utils/Slice.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace utils {

enum class ResourceRecoveryStatus : uint8_t {
    OK = 0,
    INVALID_ARGUMENT,
    MEMORY_LIMIT_EXCEEDED,
    CHECKSUM_MISMATCH,
    CHUNK_OUT_OF_RANGE,
    CHUNK_SIZE_MISMATCH,
    JOURNAL_CORRUPT,
    STORAGE_ERROR,
    NOT_READY,
    ILLEGAL_STATE,
};

enum class ResourceRecoveryState : uint8_t {
    EMPTY = 0,
    LOADING,
    INTERRUPTED,
    COMPLETE,
    FAILED,
};

struct UTILS_PUBLIC ResourceRecoveryConfig {
    std::string resourceId;
    uint64_t totalSize = 0;
    uint32_t chunkSize = 64u * 1024u;
    uint32_t expectedCrc32 = 0;
    uint64_t memoryLimitBytes = 64ull * 1024u * 1024u;
    uint32_t maxChunkCount = 65536;
};

struct UTILS_PUBLIC ResourceRecoveryReport {
    ResourceRecoveryStatus status = ResourceRecoveryStatus::OK;
    ResourceRecoveryState state = ResourceRecoveryState::EMPTY;
    std::string resourceId;
    uint32_t chunkCount = 0;
    uint32_t completedChunks = 0;
    uint64_t committedBytes = 0;
    uint64_t memoryUsedBytes = 0;
    uint64_t memoryLimitBytes = 0;
    uint32_t expectedCrc32 = 0;
    uint32_t actualCrc32 = 0;
    std::vector<uint32_t> missingChunks;
    std::string diagnostic;

    bool isConsistent() const noexcept {
        return status == ResourceRecoveryStatus::OK &&
               state == ResourceRecoveryState::COMPLETE && missingChunks.empty();
    }
};

class UTILS_PUBLIC IResourceChunkSource {
public:
    virtual ~IResourceChunkSource() = default;
    virtual bool readChunk(uint32_t index, std::vector<uint8_t>& destination,
            uint32_t& crc32) = 0;
};

class UTILS_PUBLIC IResourceCheckpointStore {
public:
    virtual ~IResourceCheckpointStore() = default;
    virtual bool saveCheckpoint(const std::vector<uint8_t>& record) = 0;
    virtual bool loadCheckpoints(std::vector<std::vector<uint8_t>>& records) = 0;
    virtual bool clear() = 0;
};

class UTILS_PUBLIC IResourceChunkStore {
public:
    virtual ~IResourceChunkStore() = default;
    virtual bool writeChunk(uint32_t index, Slice<const uint8_t> bytes) = 0;
    virtual bool readChunk(uint32_t index, Slice<uint8_t> destination,
            size_t& actualSize) = 0;
    virtual bool clear() = 0;
};

/**
 * Recovers a chunked material or resource package after a loading interruption.
 *
 * The transaction accepts fixed-size chunks in any order, verifies each chunk CRC32 and the
 * assembled package CRC32, and keeps all retained payload and metadata below the configured
 * memory budget. File-backed instances persist chunk bytes and atomic checkpoints so a new
 * process can reconcile a half-written staging directory and fetch only missing chunks.
 *
 * The class is intended for one loader thread. Callers that share it between threads must
 * provide external synchronization.
 */
class UTILS_PUBLIC ResourceLoadRecovery {
public:
    explicit ResourceLoadRecovery(ResourceRecoveryConfig config);
    ResourceLoadRecovery(ResourceRecoveryConfig config,
            std::unique_ptr<IResourceChunkStore> chunkStore,
            std::unique_ptr<IResourceCheckpointStore> checkpointStore);
    ~ResourceLoadRecovery();

    ResourceLoadRecovery(const ResourceLoadRecovery&) = delete;
    ResourceLoadRecovery& operator=(const ResourceLoadRecovery&) = delete;

    static std::unique_ptr<ResourceLoadRecovery> createInMemory(ResourceRecoveryConfig config);
    static std::unique_ptr<ResourceLoadRecovery> createFileBacked(ResourceRecoveryConfig config,
            std::string_view directory);

    ResourceRecoveryStatus start();
    ResourceRecoveryStatus acceptChunk(uint32_t index, Slice<const uint8_t> bytes,
            uint32_t suppliedCrc32 = 0);
    ResourceRecoveryStatus recoverFrom(IResourceChunkSource& source);
    ResourceRecoveryStatus interrupt();
    ResourceRecoveryStatus resume();
    ResourceRecoveryStatus finalize();
    void clearDurableState();
    void reset();

    ResourceRecoveryState state() const noexcept;
    const ResourceRecoveryReport& report() const noexcept;
    Slice<const uint8_t> package() const noexcept;
    size_t memoryUsageBytes() const noexcept;
    uint32_t chunkCount() const noexcept;
    bool isChunkComplete(uint32_t index) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace utils

#endif // TNT_UTILS_RESOURCELOADRECOVERY_H
