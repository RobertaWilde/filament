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

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <system_error>
#include <utility>

namespace utils {

namespace {

namespace fs = std::filesystem;

constexpr std::array<char, 8> kJournalMagic = {'F', 'I', 'L', 'R', 'E', 'C', '1', '\0'};
constexpr uint32_t kJournalVersion = 1;
constexpr size_t kCrcTableEntries = 256;

struct CheckpointRecord {
    uint64_t sequence = 0;
    ResourceRecoveryConfig config;
    std::vector<uint8_t> bitmap;
    std::vector<uint32_t> chunkCrcs;
};

class CheckpointWriter {
public:
    void writeU32(uint32_t value) {
        writeBytes(&value, sizeof(value));
    }

    void writeU64(uint64_t value) {
        writeBytes(&value, sizeof(value));
    }

    void writeBytes(const void* data, size_t size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        mBytes.insert(mBytes.end(), bytes, bytes + size);
    }

    void writeBytes(const std::vector<uint8_t>& bytes) {
        mBytes.insert(mBytes.end(), bytes.begin(), bytes.end());
    }

    std::vector<uint8_t> take() && {
        return std::move(mBytes);
    }

    const std::vector<uint8_t>& bytes() const noexcept {
        return mBytes;
    }

private:
    std::vector<uint8_t> mBytes;
};

class CheckpointReader {
public:
    explicit CheckpointReader(const std::vector<uint8_t>& bytes) : mBytes(bytes) {}

    bool readU32(uint32_t& value) {
        return readBytes(&value, sizeof(value));
    }

    bool readU64(uint64_t& value) {
        return readBytes(&value, sizeof(value));
    }

    bool readBytes(void* destination, size_t size) {
        if (size > mBytes.size() - mPosition) {
            return false;
        }
        std::memcpy(destination, mBytes.data() + mPosition, size);
        mPosition += size;
        return true;
    }

    bool readByteVector(std::vector<uint8_t>& destination) {
        uint32_t size = 0;
        if (!readU32(size) || size > mBytes.size() - mPosition) {
            return false;
        }
        destination.resize(size);
        if (size == 0) {
            return true;
        }
        return readBytes(destination.data(), size);
    }

    bool readCrcVector(std::vector<uint32_t>& destination, uint32_t count) {
        destination.resize(count);
        if (count == 0) {
            return true;
        }
        return readBytes(destination.data(), count * sizeof(uint32_t));
    }

    size_t position() const noexcept {
        return mPosition;
    }

private:
    const std::vector<uint8_t>& mBytes;
    size_t mPosition = 0;
};

uint32_t computeCrc32(const void* data, size_t size, std::vector<uint32_t>& table) {
    if (table.empty()) {
        hash::crc32GenerateTable(table);
    }
    return hash::crc32Update(0, data, size, table);
}

uint32_t computeCrc32(const std::vector<uint8_t>& bytes, std::vector<uint32_t>& table) {
    return computeCrc32(bytes.data(), bytes.size(), table);
}

size_t bitmapByteCount(uint32_t chunkCount) {
    return (static_cast<size_t>(chunkCount) + 7u) / 8u;
}

uint64_t chunkLength(const ResourceRecoveryConfig& config, uint32_t index) {
    const uint64_t offset = static_cast<uint64_t>(index) * config.chunkSize;
    return std::min<uint64_t>(config.chunkSize, config.totalSize - offset);
}

bool encodeCheckpoint(const CheckpointRecord& record, std::vector<uint8_t>& output) {
    if (record.config.resourceId.size() > std::numeric_limits<uint32_t>::max() ||
        record.bitmap.size() > std::numeric_limits<uint32_t>::max() ||
        record.chunkCrcs.size() > std::numeric_limits<uint32_t>::max()) {
        return false;
    }

    std::vector<uint32_t> crcTable;
    CheckpointWriter writer;
    writer.writeBytes(kJournalMagic.data(), kJournalMagic.size());
    writer.writeU32(kJournalVersion);
    writer.writeU64(record.sequence);
    writer.writeU64(record.config.totalSize);
    writer.writeU32(record.config.chunkSize);
    writer.writeU32(static_cast<uint32_t>(record.chunkCrcs.size()));
    writer.writeU32(record.config.expectedCrc32);
    writer.writeU64(record.config.memoryLimitBytes);
    writer.writeU32(record.config.maxChunkCount);
    writer.writeU32(static_cast<uint32_t>(record.config.resourceId.size()));
    writer.writeBytes(record.config.resourceId.data(), record.config.resourceId.size());
    writer.writeU32(static_cast<uint32_t>(record.bitmap.size()));
    writer.writeBytes(record.bitmap);
    writer.writeU32(static_cast<uint32_t>(record.chunkCrcs.size()));
    for (uint32_t crc : record.chunkCrcs) {
        writer.writeU32(crc);
    }

    const std::vector<uint8_t>& body = writer.bytes();
    const uint32_t checksum = computeCrc32(body.data(), body.size(), crcTable);
    writer.writeU32(checksum);
    output = std::move(writer).take();
    return true;
}

bool decodeCheckpoint(const std::vector<uint8_t>& input, CheckpointRecord& record) {
    if (input.size() < kJournalMagic.size() + sizeof(uint32_t) + sizeof(uint32_t)) {
        return false;
    }

    std::vector<uint32_t> crcTable;
    const size_t bodySize = input.size() - sizeof(uint32_t);
    uint32_t storedCrc = 0;
    std::memcpy(&storedCrc, input.data() + bodySize, sizeof(storedCrc));
    if (computeCrc32(input.data(), bodySize, crcTable) != storedCrc) {
        return false;
    }

    CheckpointReader reader(input);
    std::array<char, 8> magic{};
    if (!reader.readBytes(magic.data(), magic.size()) || magic != kJournalMagic) {
        return false;
    }

    uint32_t version = 0;
    if (!reader.readU32(version) || version != kJournalVersion) {
        return false;
    }

    CheckpointRecord decoded;
    uint32_t manifestChunkCount = 0;
    if (!reader.readU64(decoded.sequence) ||
        !reader.readU64(decoded.config.totalSize) ||
        !reader.readU32(decoded.config.chunkSize) ||
        !reader.readU32(manifestChunkCount) ||
        !reader.readU32(decoded.config.expectedCrc32) ||
        !reader.readU64(decoded.config.memoryLimitBytes) ||
        !reader.readU32(decoded.config.maxChunkCount)) {
        return false;
    }

    uint32_t resourceIdLength = 0;
    if (!reader.readU32(resourceIdLength) ||
        resourceIdLength > input.size() - reader.position()) {
        return false;
    }
    decoded.config.resourceId.resize(resourceIdLength);
    if (!reader.readBytes(decoded.config.resourceId.data(), resourceIdLength)) {
        return false;
    }

    if (!reader.readByteVector(decoded.bitmap)) {
        return false;
    }

    uint32_t crcCount = 0;
    if (!reader.readU32(crcCount) || !reader.readCrcVector(decoded.chunkCrcs, crcCount)) {
        return false;
    }

    if (reader.position() != bodySize) {
        return false;
    }
    if (decoded.config.chunkSize == 0 || decoded.config.totalSize == 0 ||
        manifestChunkCount != crcCount || decoded.chunkCrcs.size() != crcCount ||
        decoded.bitmap.size() != bitmapByteCount(crcCount)) {
        return false;
    }

    record = std::move(decoded);
    return true;
}

bool matchesConfig(const ResourceRecoveryConfig& lhs, const ResourceRecoveryConfig& rhs) {
    return lhs.resourceId == rhs.resourceId && lhs.totalSize == rhs.totalSize &&
           lhs.chunkSize == rhs.chunkSize && lhs.expectedCrc32 == rhs.expectedCrc32 &&
           lhs.memoryLimitBytes == rhs.memoryLimitBytes &&
           lhs.maxChunkCount == rhs.maxChunkCount;
}

uint64_t checkpointSequence(const std::vector<uint8_t>& record) {
    if (record.size() < 20) {
        return 0;
    }
    uint64_t sequence = 0;
    std::memcpy(&sequence, record.data() + kJournalMagic.size() + sizeof(uint32_t),
            sizeof(sequence));
    return sequence;
}

class FileCheckpointStore final : public IResourceCheckpointStore {
public:
    explicit FileCheckpointStore(fs::path directory) : mDirectory(std::move(directory)) {}

    bool saveCheckpoint(const std::vector<uint8_t>& record) override {
        const uint64_t sequence = checkpointSequence(record);
        const int slot = static_cast<int>(sequence & 1u);
        const fs::path target = slotPath(slot);
        fs::path temporary = target;
        temporary += ".tmp";

        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output.is_open()) {
                return false;
            }
            output.write(reinterpret_cast<const char*>(record.data()),
                    static_cast<std::streamsize>(record.size()));
            output.flush();
            if (!output.good()) {
                output.close();
                std::error_code ignored;
                fs::remove(temporary, ignored);
                return false;
            }
        }

        std::error_code error;
        fs::rename(temporary, target, error);
        if (error) {
            std::error_code ignored;
            fs::remove(temporary, ignored);
            return false;
        }
        return true;
    }

    bool loadCheckpoints(std::vector<std::vector<uint8_t>>& records) override {
        bool foundFile = false;
        for (int slot = 0; slot < 2; ++slot) {
            const fs::path path = slotPath(slot);
            std::error_code error;
            if (!fs::is_regular_file(path, error)) {
                continue;
            }
            foundFile = true;
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (!input.is_open()) {
                continue;
            }
            const std::streampos end = input.tellg();
            if (end < 0) {
                continue;
            }
            std::vector<uint8_t> record(static_cast<size_t>(end));
            input.seekg(0, std::ios::beg);
            if (record.size() > 0 &&
                !input.read(reinterpret_cast<char*>(record.data()),
                        static_cast<std::streamsize>(record.size()))) {
                continue;
            }
            records.push_back(std::move(record));
        }
        return foundFile;
    }

    bool clear() override {
        for (int slot = 0; slot < 2; ++slot) {
            std::error_code error;
            fs::remove(slotPath(slot), error);
            fs::path temporary = slotPath(slot);
            temporary += ".tmp";
            fs::remove(temporary, error);
        }
        return true;
    }

private:
    fs::path slotPath(int slot) const {
        return mDirectory / ("journal." + std::to_string(slot));
    }

    fs::path mDirectory;
};

class FileChunkStore final : public IResourceChunkStore {
public:
    explicit FileChunkStore(fs::path directory) : mDirectory(std::move(directory)) {}

    bool writeChunk(uint32_t index, Slice<const uint8_t> bytes) override {
        const fs::path target = chunkPath(index);
        const fs::path temporary = target.string() + ".tmp";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output.is_open()) {
                return false;
            }
            output.write(reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
            output.flush();
            if (!output.good()) {
                output.close();
                std::error_code ignored;
                fs::remove(temporary, ignored);
                return false;
            }
        }

        std::error_code error;
        fs::rename(temporary, target, error);
        if (error) {
            std::error_code ignored;
            fs::remove(temporary, ignored);
            return false;
        }
        return true;
    }

    bool readChunk(uint32_t index, Slice<uint8_t> destination, size_t& actualSize) override {
        actualSize = 0;
        std::ifstream input(chunkPath(index), std::ios::binary | std::ios::ate);
        if (!input.is_open()) {
            return false;
        }
        const std::streampos end = input.tellg();
        if (end < 0) {
            return false;
        }
        const size_t fileSize = static_cast<size_t>(end);
        if (fileSize != destination.size()) {
            return false;
        }
        input.seekg(0, std::ios::beg);
        if (destination.size() > 0 &&
            !input.read(reinterpret_cast<char*>(destination.data()),
                    static_cast<std::streamsize>(destination.size()))) {
            return false;
        }
        actualSize = static_cast<size_t>(input.gcount());
        return actualSize == destination.size();
    }

    bool clear() override {
        std::error_code error;
        fs::remove_all(mDirectory, error);
        return !error;
    }

private:
    fs::path chunkPath(uint32_t index) const {
        char name[32];
        std::snprintf(name, sizeof(name), "chunk-%08u.bin", index);
        return mDirectory / name;
    }

    fs::path mDirectory;
};

} // namespace

struct ResourceLoadRecovery::Impl {
    explicit Impl(ResourceRecoveryConfig configValue,
            std::unique_ptr<IResourceChunkStore> chunkStoreValue = nullptr,
            std::unique_ptr<IResourceCheckpointStore> checkpointStoreValue = nullptr)
            : config(std::move(configValue)),
              chunkStore(std::move(chunkStoreValue)),
              checkpointStore(std::move(checkpointStoreValue)) {
        report.resourceId = this->config.resourceId;
        report.memoryLimitBytes = this->config.memoryLimitBytes;
    }

    ResourceRecoveryStatus fail(ResourceRecoveryStatus status, std::string diagnostic) {
        report.status = status;
        report.diagnostic = std::move(diagnostic);
        if (status == ResourceRecoveryStatus::JOURNAL_CORRUPT ||
            status == ResourceRecoveryStatus::CHECKSUM_MISMATCH ||
            status == ResourceRecoveryStatus::MEMORY_LIMIT_EXCEEDED ||
            status == ResourceRecoveryStatus::INVALID_ARGUMENT) {
            state = ResourceRecoveryState::FAILED;
            report.state = state;
        }
        return status;
    }

    ResourceRecoveryStatus validateConfig(uint32_t& computedChunkCount) const {
        if (config.resourceId.empty() || config.totalSize == 0 || config.chunkSize == 0 ||
            config.memoryLimitBytes == 0 || config.maxChunkCount == 0) {
            return ResourceRecoveryStatus::INVALID_ARGUMENT;
        }
        if (config.totalSize > std::numeric_limits<size_t>::max()) {
            return ResourceRecoveryStatus::INVALID_ARGUMENT;
        }
        const uint64_t count = config.totalSize / config.chunkSize +
                (config.totalSize % config.chunkSize != 0 ? 1u : 0u);
        if (count > config.maxChunkCount || count > std::numeric_limits<uint32_t>::max()) {
            return ResourceRecoveryStatus::INVALID_ARGUMENT;
        }
        computedChunkCount = static_cast<uint32_t>(count);

        const size_t metadataBytes = bitmapByteCount(computedChunkCount) +
                static_cast<size_t>(computedChunkCount) * sizeof(uint32_t) +
                kCrcTableEntries * sizeof(uint32_t) +
                static_cast<size_t>(computedChunkCount) * sizeof(uint32_t) +
                config.resourceId.size() + static_cast<size_t>(config.chunkSize);
        if (metadataBytes > config.memoryLimitBytes ||
                config.totalSize > config.memoryLimitBytes - metadataBytes) {
            return ResourceRecoveryStatus::MEMORY_LIMIT_EXCEEDED;
        }
        return ResourceRecoveryStatus::OK;
    }

    bool hasChunk(uint32_t index) const {
        return (bitmap[index >> 3] & (uint8_t(1) << (index & 7u))) != 0;
    }

    void setChunk(uint32_t index) {
        bitmap[index >> 3] |= static_cast<uint8_t>(1u << (index & 7u));
    }

    void clearChunk(uint32_t index) {
        bitmap[index >> 3] &= static_cast<uint8_t>(~(uint8_t(1) << (index & 7u)));
    }

    std::vector<uint32_t> missingChunks() const {
        std::vector<uint32_t> missing;
        for (uint32_t index = 0; index < chunkCount; ++index) {
            if (!hasChunk(index)) {
                missing.push_back(index);
            }
        }
        return missing;
    }

    size_t memoryUsageBytes() const {
        size_t usage = package.capacity() + bitmap.capacity() +
                chunkCrcs.capacity() * sizeof(uint32_t) + crcTable.capacity() * sizeof(uint32_t) +
                report.missingChunks.capacity() * sizeof(uint32_t) +
                config.resourceId.capacity();
        return usage;
    }

    void refreshReport() {
        report.resourceId = config.resourceId;
        report.state = state;
        report.chunkCount = chunkCount;
        report.completedChunks = 0;
        report.committedBytes = 0;
        for (uint32_t index = 0; index < chunkCount; ++index) {
            if (hasChunk(index)) {
                ++report.completedChunks;
                report.committedBytes += static_cast<uint64_t>(chunkLength(config, index));
            }
        }
        report.memoryUsedBytes = memoryUsageBytes();
        report.memoryLimitBytes = config.memoryLimitBytes;
        report.expectedCrc32 = config.expectedCrc32;
        report.missingChunks = missingChunks();
    }

    bool persistCheckpoint() {
        if (!checkpointStore) {
            return true;
        }
        CheckpointRecord record;
        record.sequence = ++sequence;
        record.config = config;
        record.bitmap = bitmap;
        record.chunkCrcs = chunkCrcs;
        std::vector<uint8_t> encoded;
        if (!encodeCheckpoint(record, encoded)) {
            return false;
        }
        return checkpointStore->saveCheckpoint(encoded);
    }

    ResourceRecoveryStatus reconcileJournal() {
        if (!checkpointStore) {
            return ResourceRecoveryStatus::OK;
        }

        std::vector<std::vector<uint8_t>> records;
        const bool foundJournal = checkpointStore->loadCheckpoints(records);
        if (!foundJournal || records.empty()) {
            return ResourceRecoveryStatus::OK;
        }

        CheckpointRecord best;
        bool hasRecord = false;
        for (const auto& recordBytes : records) {
            CheckpointRecord candidate;
            if (!decodeCheckpoint(recordBytes, candidate) ||
                !matchesConfig(candidate.config, config) ||
                candidate.chunkCrcs.size() != chunkCount ||
                candidate.bitmap.size() != bitmapByteCount(chunkCount)) {
                continue;
            }
            if (!hasRecord || candidate.sequence > best.sequence) {
                best = std::move(candidate);
                hasRecord = true;
            }
        }

        if (!hasRecord) {
            return fail(ResourceRecoveryStatus::JOURNAL_CORRUPT,
                    "No valid recovery checkpoint matches the resource manifest.");
        }

        sequence = best.sequence;
        bitmap = std::move(best.bitmap);
        chunkCrcs = std::move(best.chunkCrcs);

        for (uint32_t index = 0; index < chunkCount; ++index) {
            if (!hasChunk(index)) {
                continue;
            }
            const size_t length = static_cast<size_t>(chunkLength(config, index));
            std::vector<uint8_t> chunk(length);
            size_t actualSize = 0;
            bool readable = chunkStore &&
                    chunkStore->readChunk(index, Slice<uint8_t>(chunk), actualSize) &&
                    actualSize == length;
            uint32_t actualCrc = 0;
            if (readable) {
                actualCrc = computeCrc32(chunk, crcTable);
                if (chunkCrcs[index] != 0 && chunkCrcs[index] != actualCrc) {
                    readable = false;
                }
            }
            if (!readable) {
                clearChunk(index);
                chunkCrcs[index] = 0;
                continue;
            }
            std::memcpy(package.data() + static_cast<uint64_t>(index) * config.chunkSize,
                    chunk.data(), length);
            chunkCrcs[index] = actualCrc;
        }
        return ResourceRecoveryStatus::OK;
    }

    ResourceRecoveryConfig config;
    std::unique_ptr<IResourceChunkStore> chunkStore;
    std::unique_ptr<IResourceCheckpointStore> checkpointStore;

    ResourceRecoveryState state = ResourceRecoveryState::EMPTY;
    ResourceRecoveryReport report;
    std::vector<uint8_t> package;
    std::vector<uint8_t> bitmap;
    std::vector<uint32_t> chunkCrcs;
    std::vector<uint32_t> crcTable;
    uint32_t chunkCount = 0;
    uint64_t sequence = 0;
    uint32_t actualCrc32 = 0;
};

ResourceLoadRecovery::ResourceLoadRecovery(ResourceRecoveryConfig config)
        : ResourceLoadRecovery(std::move(config), nullptr, nullptr) {}

ResourceLoadRecovery::ResourceLoadRecovery(ResourceRecoveryConfig config,
        std::unique_ptr<IResourceChunkStore> chunkStore,
        std::unique_ptr<IResourceCheckpointStore> checkpointStore)
        : mImpl(std::make_unique<Impl>(std::move(config), std::move(chunkStore),
                  std::move(checkpointStore))) {}

ResourceLoadRecovery::~ResourceLoadRecovery() = default;

std::unique_ptr<ResourceLoadRecovery> ResourceLoadRecovery::createInMemory(
        ResourceRecoveryConfig config) {
    return std::make_unique<ResourceLoadRecovery>(std::move(config));
}

std::unique_ptr<ResourceLoadRecovery> ResourceLoadRecovery::createFileBacked(
        ResourceRecoveryConfig config, std::string_view directory) {
    if (directory.empty()) {
        return nullptr;
    }
    std::error_code error;
    const fs::path root(directory);
    fs::create_directories(root, error);
    if (error) {
        return nullptr;
    }
    const fs::path chunkDirectory = root / "chunks";
    fs::create_directories(chunkDirectory, error);
    if (error) {
        return nullptr;
    }

    auto chunkStore = std::make_unique<FileChunkStore>(chunkDirectory);
    auto checkpointStore = std::make_unique<FileCheckpointStore>(root);
    return std::make_unique<ResourceLoadRecovery>(std::move(config), std::move(chunkStore),
            std::move(checkpointStore));
}

ResourceRecoveryStatus ResourceLoadRecovery::start() {
    Impl& impl = *mImpl;
    if (impl.state != ResourceRecoveryState::EMPTY) {
        return impl.fail(ResourceRecoveryStatus::ILLEGAL_STATE,
                "start() was called on an already started recovery transaction.");
    }

    uint32_t computedChunkCount = 0;
    const ResourceRecoveryStatus validationStatus = impl.validateConfig(computedChunkCount);
    if (validationStatus != ResourceRecoveryStatus::OK) {
        return impl.fail(validationStatus,
                validationStatus == ResourceRecoveryStatus::MEMORY_LIMIT_EXCEEDED
                        ? "The manifest exceeds the recovery memory budget."
                        : "Invalid recovery manifest.");
    }
    impl.chunkCount = computedChunkCount;

    try {
        impl.package.resize(static_cast<size_t>(impl.config.totalSize));
        impl.bitmap.assign(bitmapByteCount(impl.chunkCount), 0);
        impl.chunkCrcs.assign(impl.chunkCount, 0);
        impl.crcTable.resize(kCrcTableEntries);
        hash::crc32GenerateTable(impl.crcTable);
    } catch (const std::bad_alloc&) {
        impl.package.clear();
        impl.bitmap.clear();
        impl.chunkCrcs.clear();
        return impl.fail(ResourceRecoveryStatus::MEMORY_LIMIT_EXCEEDED,
                "The bounded recovery buffer could not be allocated.");
    }

    impl.state = ResourceRecoveryState::LOADING;
    const ResourceRecoveryStatus journalStatus = impl.reconcileJournal();
    if (journalStatus != ResourceRecoveryStatus::OK) {
        impl.refreshReport();
        return journalStatus;
    }

    impl.report.status = ResourceRecoveryStatus::OK;
    impl.report.diagnostic.clear();
    impl.refreshReport();
    return ResourceRecoveryStatus::OK;
}

ResourceRecoveryStatus ResourceLoadRecovery::acceptChunk(uint32_t index,
        Slice<const uint8_t> bytes, uint32_t suppliedCrc32) {
    Impl& impl = *mImpl;
    if (impl.state != ResourceRecoveryState::LOADING) {
        return impl.fail(ResourceRecoveryStatus::ILLEGAL_STATE,
                "The recovery transaction is not accepting chunks in the loading state.");
    }
    if (index >= impl.chunkCount) {
        return impl.fail(ResourceRecoveryStatus::CHUNK_OUT_OF_RANGE,
                "Chunk index is outside the manifest.");
    }

    const size_t expectedSize = static_cast<size_t>(chunkLength(impl.config, index));
    if (bytes.size() != expectedSize || (expectedSize > 0 && bytes.data() == nullptr)) {
        return impl.fail(ResourceRecoveryStatus::CHUNK_SIZE_MISMATCH,
                "Chunk byte count does not match the manifest.");
    }

    const uint32_t actualCrc = computeCrc32(bytes.data(), bytes.size(), impl.crcTable);
    if (suppliedCrc32 != 0 && suppliedCrc32 != actualCrc) {
        return impl.fail(ResourceRecoveryStatus::CHECKSUM_MISMATCH,
                "Chunk CRC32 does not match the supplied checksum.");
    }

    if (impl.hasChunk(index)) {
        if (impl.chunkCrcs[index] != actualCrc) {
            return impl.fail(ResourceRecoveryStatus::CHECKSUM_MISMATCH,
                    "A repeated chunk conflicts with the previously accepted chunk.");
        }
        impl.report.status = ResourceRecoveryStatus::OK;
        impl.report.diagnostic.clear();
        impl.refreshReport();
        return ResourceRecoveryStatus::OK;
    }

    if (impl.chunkStore && !impl.chunkStore->writeChunk(index, bytes)) {
        return impl.fail(ResourceRecoveryStatus::STORAGE_ERROR,
                "The chunk could not be persisted to the recovery store.");
    }

    const uint64_t offset = static_cast<uint64_t>(index) * impl.config.chunkSize;
    std::memcpy(impl.package.data() + offset, bytes.data(), expectedSize);
    impl.setChunk(index);
    impl.chunkCrcs[index] = actualCrc;

    if (!impl.persistCheckpoint()) {
        impl.refreshReport();
        return impl.fail(ResourceRecoveryStatus::STORAGE_ERROR,
                "The recovery checkpoint could not be persisted.");
    }

    impl.report.status = ResourceRecoveryStatus::OK;
    impl.report.diagnostic.clear();
    impl.refreshReport();
    return ResourceRecoveryStatus::OK;
}

ResourceRecoveryStatus ResourceLoadRecovery::recoverFrom(IResourceChunkSource& source) {
    Impl& impl = *mImpl;
    if (impl.state == ResourceRecoveryState::EMPTY) {
        return impl.fail(ResourceRecoveryStatus::ILLEGAL_STATE, "Call start() before recovery.");
    }
    if (impl.state == ResourceRecoveryState::INTERRUPTED) {
        const ResourceRecoveryStatus resumeStatus = resume();
        if (resumeStatus != ResourceRecoveryStatus::OK) {
            return resumeStatus;
        }
    }
    if (impl.state == ResourceRecoveryState::COMPLETE) {
        return ResourceRecoveryStatus::OK;
    }

    std::vector<uint32_t> missing = impl.missingChunks();
    for (uint32_t index : missing) {
        std::vector<uint8_t> chunk;
        uint32_t crc = 0;
        if (!source.readChunk(index, chunk, crc)) {
            return impl.fail(ResourceRecoveryStatus::NOT_READY,
                    "The chunk source could not supply a missing chunk.");
        }
        const ResourceRecoveryStatus status = acceptChunk(index, Slice<const uint8_t>(chunk), crc);
        if (status != ResourceRecoveryStatus::OK) {
            return status;
        }
    }
    return ResourceRecoveryStatus::OK;
}

ResourceRecoveryStatus ResourceLoadRecovery::interrupt() {
    Impl& impl = *mImpl;
    if (impl.state == ResourceRecoveryState::EMPTY) {
        return impl.fail(ResourceRecoveryStatus::ILLEGAL_STATE,
                "Cannot interrupt a recovery transaction that has not started.");
    }
    if (impl.state == ResourceRecoveryState::FAILED) {
        return impl.fail(ResourceRecoveryStatus::ILLEGAL_STATE,
                "A failed recovery transaction must be reset before another attempt.");
    }
    if (impl.state == ResourceRecoveryState::COMPLETE) {
        return ResourceRecoveryStatus::OK;
    }

    impl.state = ResourceRecoveryState::INTERRUPTED;
    if (!impl.persistCheckpoint()) {
        impl.refreshReport();
        return impl.fail(ResourceRecoveryStatus::STORAGE_ERROR,
                "The interrupted checkpoint could not be persisted.");
    }
    impl.report.status = ResourceRecoveryStatus::OK;
    impl.report.diagnostic.clear();
    impl.refreshReport();
    return ResourceRecoveryStatus::OK;
}

ResourceRecoveryStatus ResourceLoadRecovery::resume() {
    Impl& impl = *mImpl;
    if (impl.state == ResourceRecoveryState::LOADING ||
        impl.state == ResourceRecoveryState::INTERRUPTED) {
        impl.state = ResourceRecoveryState::LOADING;
        impl.report.status = ResourceRecoveryStatus::OK;
        impl.report.diagnostic.clear();
        impl.refreshReport();
        return ResourceRecoveryStatus::OK;
    }
    if (impl.state == ResourceRecoveryState::COMPLETE) {
        return ResourceRecoveryStatus::OK;
    }
    return impl.fail(ResourceRecoveryStatus::ILLEGAL_STATE,
            "A failed recovery transaction cannot be resumed without resetting it.");
}

ResourceRecoveryStatus ResourceLoadRecovery::finalize() {
    Impl& impl = *mImpl;
    if (impl.state != ResourceRecoveryState::LOADING &&
        impl.state != ResourceRecoveryState::INTERRUPTED) {
        return impl.fail(ResourceRecoveryStatus::ILLEGAL_STATE,
                "The recovery transaction is not ready for finalization.");
    }
    if (impl.state == ResourceRecoveryState::INTERRUPTED) {
        impl.state = ResourceRecoveryState::LOADING;
    }

    std::vector<uint32_t> missing = impl.missingChunks();
    if (!missing.empty()) {
        impl.refreshReport();
        return impl.fail(ResourceRecoveryStatus::NOT_READY,
                "Not all chunks have been accepted.");
    }

    impl.actualCrc32 = computeCrc32(impl.package, impl.crcTable);
    if (impl.config.expectedCrc32 != 0 &&
        impl.actualCrc32 != impl.config.expectedCrc32) {
        impl.report.actualCrc32 = impl.actualCrc32;
        impl.refreshReport();
        return impl.fail(ResourceRecoveryStatus::CHECKSUM_MISMATCH,
                "The assembled package CRC32 does not match the manifest.");
    }

    impl.state = ResourceRecoveryState::COMPLETE;
    impl.report.actualCrc32 = impl.actualCrc32;
    impl.report.status = ResourceRecoveryStatus::OK;
    impl.report.diagnostic.clear();
    impl.refreshReport();
    return ResourceRecoveryStatus::OK;
}

void ResourceLoadRecovery::clearDurableState() {
    Impl& impl = *mImpl;
    if (impl.chunkStore) {
        impl.chunkStore->clear();
    }
    if (impl.checkpointStore) {
        impl.checkpointStore->clear();
    }
}

void ResourceLoadRecovery::reset() {
    clearDurableState();
    Impl& impl = *mImpl;
    std::vector<uint8_t>().swap(impl.package);
    std::vector<uint8_t>().swap(impl.bitmap);
    std::vector<uint32_t>().swap(impl.chunkCrcs);
    std::vector<uint32_t>().swap(impl.crcTable);
    impl.state = ResourceRecoveryState::EMPTY;
    impl.report = ResourceRecoveryReport{};
    impl.report.resourceId = impl.config.resourceId;
    impl.report.memoryLimitBytes = impl.config.memoryLimitBytes;
    impl.chunkCount = 0;
    impl.sequence = 0;
    impl.actualCrc32 = 0;
}

ResourceRecoveryState ResourceLoadRecovery::state() const noexcept {
    return mImpl->state;
}

const ResourceRecoveryReport& ResourceLoadRecovery::report() const noexcept {
    return mImpl->report;
}

Slice<const uint8_t> ResourceLoadRecovery::package() const noexcept {
    const Impl& impl = *mImpl;
    return Slice<const uint8_t>(impl.package.data(), impl.package.size());
}

size_t ResourceLoadRecovery::memoryUsageBytes() const noexcept {
    return mImpl->memoryUsageBytes();
}

uint32_t ResourceLoadRecovery::chunkCount() const noexcept {
    return mImpl->chunkCount;
}

bool ResourceLoadRecovery::isChunkComplete(uint32_t index) const noexcept {
    const Impl& impl = *mImpl;
    return index < impl.chunkCount && impl.hasChunk(index);
}

} // namespace utils
