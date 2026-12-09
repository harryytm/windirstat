// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "HashCache.h"
#include "HelpersInterface.h"
#include "HelpersTasks.h"
#include "Item.h"
#include "Options.h"
#include "SmartPointer.h"

#include <array>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace
{
    constexpr uint32_t CacheMagic = 0x43484457u; // "WDHC"
    constexpr uint32_t CacheVersion = 1u;
    constexpr uint32_t PageSize = 4096u;
    constexpr uint32_t BaseBuckets = 256u;         // 1 MiB initial data
    constexpr uint32_t MaxGrowStepBuckets = 2048u; // +8 MiB max step
    constexpr uint32_t MaxBuckets = 32768u;        // 128 MiB cap
    constexpr uint32_t MaxStaleEpochs = 30u;
    constexpr uint16_t MaxStaleDays = 90u;
    constexpr ULONGLONG RacyWindow100Ns = 30'000'000ull; // 3 seconds
    constexpr ULONGLONG Epoch2000FileTime = 125'911'584'000'000'000ull;
    constexpr ULONGLONG TicksPerDay = 864'000'000'000ull;

    struct CacheHeader
    {
        uint32_t magic = CacheMagic;
        uint32_t version = CacheVersion;
        uint32_t baseBuckets = BaseBuckets;
        uint32_t growStepBuckets = MaxGrowStepBuckets;
        uint32_t bucketCount = BaseBuckets;
        uint32_t level = 0;
        uint32_t splitPtr = 0;
        uint32_t scanEpoch = 1;
        uint64_t headerChecksum = 0;
        uint8_t padding[PageSize - 40]{};
    };
    static_assert(sizeof(CacheHeader) == PageSize);

    struct CacheSlot
    {
        uint64_t keyHi = 0;
        uint64_t keyLo = 0;
        uint64_t fileSize = 0;
        uint64_t lastWriteTime = 0;
        uint8_t digest[16]{};
        uint32_t lastSeenEpoch = 0;
        uint16_t lastSeenDay = 0;
        uint8_t digestLen = 0;
        uint8_t reserved = 0;
        uint64_t checksum = 0;
    };
    static_assert(sizeof(CacheSlot) == 64);

    constexpr uint32_t SlotsPerBucket = PageSize / sizeof(CacheSlot);
    using CacheBucket = std::array<CacheSlot, SlotsPerBucket>;
    static_assert(sizeof(CacheBucket) == PageSize);

    using FileHandle = decltype(SmartPointer(CloseHandle, HANDLE{}));

    struct VolumeInfo
    {
        DWORD serial = 0;
        bool persistentFileId = false;
    };

    std::atomic<bool> g_stateAlive{ false };

    struct CacheState
    {
        std::shared_mutex tableMutex;
        std::array<SRWLOCK, 256> bucketLocks{};
        FileHandle file{ CloseHandle, HANDLE{} };
        CacheHeader header{};
        bool openAttempted = false;
        std::atomic<bool> bypassLookup{ false };

        std::mutex volumeMutex;
        std::unordered_map<const CItem*, VolumeInfo> volumes;

        std::mutex activityMutex;
        std::unordered_map<DWORD, CHashCache::ThreadActivity> threads;
        uint64_t totalDiskHashes = 0;
        uint64_t totalCacheHits = 0;

        CacheState()
        {
            for (SRWLOCK& lock : bucketLocks) InitializeSRWLock(&lock);
            g_stateAlive.store(true, std::memory_order_release);
        }
        ~CacheState()
        {
            g_stateAlive.store(false, std::memory_order_release);
        }
    };

    CacheState& State()
    {
        static CacheState instance;
        return instance;
    }

    void RegisterThreadExitHook(const DWORD tid)
    {
        struct ExitHook
        {
            DWORD threadId = 0;
            ~ExitHook()
            {
                if (threadId == 0 || !g_stateAlive.load(std::memory_order_acquire)) return;
                CacheState& s = State();
                std::scoped_lock activityLock(s.activityMutex);
                if (const auto it = s.threads.find(threadId); it != s.threads.end())
                {
                    it->second.active = false;
                    it->second.exited = true;
                    it->second.status = L"Exited";
                    it->second.filePath.clear();
                    it->second.fileSize = 0;
                }
            }
        };
        thread_local ExitHook hook;
        hook.threadId = tid;
    }

    struct ScopedSrwExclusive
    {
        SRWLOCK& lock;
        explicit ScopedSrwExclusive(SRWLOCK& l) : lock(l) { AcquireSRWLockExclusive(&lock); }
        ~ScopedSrwExclusive() { ReleaseSRWLockExclusive(&lock); }
        ScopedSrwExclusive(const ScopedSrwExclusive&) = delete;
        ScopedSrwExclusive& operator=(const ScopedSrwExclusive&) = delete;
    };

    std::wstring CacheFilePath()
    {
        return GetAppFolder() + L"\\cache.db";
    }

    uint64_t ComputeChecksum(const void* data, const size_t bytes) noexcept
    {
        return XXH3_64bits(data, bytes);
    }

    void StampHeader(CacheHeader& h) noexcept
    {
        h.headerChecksum = ComputeChecksum(&h, offsetof(CacheHeader, headerChecksum));
    }

    bool IsValidHeader(const CacheHeader& h) noexcept
    {
        return h.magic == CacheMagic &&
            h.version == CacheVersion &&
            h.baseBuckets == BaseBuckets &&
            h.growStepBuckets == MaxGrowStepBuckets &&
            h.bucketCount >= BaseBuckets &&
            h.bucketCount <= MaxBuckets &&
            h.headerChecksum == ComputeChecksum(&h, offsetof(CacheHeader, headerChecksum));
    }

    void StampSlot(CacheSlot& s) noexcept
    {
        s.checksum = ComputeChecksum(&s, offsetof(CacheSlot, checksum));
    }

    bool IsValidSlot(const CacheSlot& s) noexcept
    {
        return s.digestLen > 0 &&
            s.digestLen <= sizeof(s.digest) &&
            s.checksum == ComputeChecksum(&s, offsetof(CacheSlot, checksum));
    }

    bool IsEmptySlot(const CacheSlot& s) noexcept
    {
        return s.digestLen == 0;
    }

    bool IsExpired(const CacheSlot& s, const uint32_t scanEpoch, const uint16_t today) noexcept
    {
        return (scanEpoch > s.lastSeenEpoch && scanEpoch - s.lastSeenEpoch > MaxStaleEpochs) ||
            (today > s.lastSeenDay && today - s.lastSeenDay > MaxStaleDays);
    }

    uint64_t CurrentUtcFileTime() noexcept
    {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        return std::bit_cast<uint64_t>(ft);
    }

    uint16_t CurrentDayIndex() noexcept
    {
        const uint64_t now = CurrentUtcFileTime();
        if (now <= Epoch2000FileTime) return 0;
        const uint64_t days = (now - Epoch2000FileTime) / TicksPerDay;
        return static_cast<uint16_t>(std::min<uint64_t>(days, std::numeric_limits<uint16_t>::max()));
    }

    bool IsRacyTimestamp(const uint64_t lastWriteTime) noexcept
    {
        const uint64_t now = CurrentUtcFileTime();
        return lastWriteTime > now || (now - lastWriteTime) < RacyWindow100Ns;
    }

    uint32_t BucketForKey(const uint64_t keyLo, const CacheHeader& h) noexcept
    {
        const uint32_t mask = (h.baseBuckets << h.level) - 1u;
        uint32_t bucket = static_cast<uint32_t>(keyLo) & mask;
        if (bucket < h.splitPtr)
        {
            const uint32_t nextMask = (h.baseBuckets << (h.level + 1u)) - 1u;
            bucket = static_cast<uint32_t>(keyLo) & nextMask;
        }
        return bucket;
    }

    uint32_t NextGrowStep(const uint32_t currentBuckets) noexcept
    {
        return std::min(currentBuckets, MaxGrowStepBuckets);
    }

    void LinearStateForBucketCount(const uint32_t buckets, uint32_t& level, uint32_t& splitPtr) noexcept
    {
        level = 0;
        while ((BaseBuckets << (level + 1u)) <= buckets) ++level;
        splitPtr = buckets - (BaseBuckets << level);
    }

    bool ReadAt(HANDLE file, const uint64_t offset, void* dst, const DWORD bytes) noexcept
    {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFull);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD read = 0;
        return ReadFile(file, dst, bytes, &read, &ov) && read == bytes;
    }

    bool WriteAt(HANDLE file, const uint64_t offset, const void* src, const DWORD bytes) noexcept
    {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFull);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD written = 0;
        return WriteFile(file, src, bytes, &written, &ov) && written == bytes;
    }

    uint64_t BucketOffset(const uint32_t bucketIdx) noexcept
    {
        return (1ull + bucketIdx) * PageSize;
    }

    bool ReadBucket(HANDLE file, const uint32_t bucketIdx, CacheBucket& out) noexcept
    {
        return ReadAt(file, BucketOffset(bucketIdx), out.data(), PageSize);
    }

    bool WriteBucket(HANDLE file, const uint32_t bucketIdx, const CacheBucket& in) noexcept
    {
        return WriteAt(file, BucketOffset(bucketIdx), in.data(), PageSize);
    }

    bool SetFileLength(HANDLE file, const uint64_t bytes) noexcept
    {
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(bytes);
        return SetFilePointerEx(file, li, nullptr, FILE_BEGIN) && SetEndOfFile(file);
    }

    bool CreateEmptyCacheFile(const std::wstring& path, const CacheHeader& initialHeader,
        FileHandle& outHandle) noexcept
    {
        SmartPointer handle(CloseHandle, HANDLE{});
        handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE || !handle.IsValid()) return false;

        CacheHeader h = initialHeader;
        StampHeader(h);
        if (!SetFileLength(handle, (1ull + h.bucketCount) * PageSize) ||
            !WriteAt(handle, 0, &h, PageSize))
        {
            return false;
        }

        outHandle = std::move(handle);
        return true;
    }

    bool EnsureOpenLocked(CacheState& s) noexcept
    {
        if (s.file.IsValid() && s.file != INVALID_HANDLE_VALUE) return true;
        if (s.openAttempted) return false;
        s.openAttempted = true;

        const std::wstring path = CacheFilePath();
        SmartPointer existing(CloseHandle, HANDLE{});
        existing = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (existing != INVALID_HANDLE_VALUE && existing.IsValid())
        {
            CacheHeader h{};
            if (ReadAt(existing, 0, &h, PageSize) && IsValidHeader(h))
            {
                LARGE_INTEGER fileSize{};
                const uint64_t expectedSize = (1ull + h.bucketCount) * PageSize;
                if (GetFileSizeEx(existing, &fileSize) &&
                    static_cast<uint64_t>(fileSize.QuadPart) >= expectedSize)
                {
                    s.header = h;
                    s.file = std::move(existing);
                    return true;
                }
            }
            existing.Release();
        }

        CacheHeader fresh{};
        if (CreateEmptyCacheFile(path, fresh, s.file))
        {
            s.header = fresh;
            StampHeader(s.header);
            return true;
        }
        return false;
    }

    bool IsEligible(const CItem* item, const ULONGLONG hashSizeLimit, const bool write = false) noexcept
    {
        const auto algorithm = static_cast<HashAlgorithm>(COptions::FileHashAlgorithm.Obj());
        return (COptions::CacheFileHashes || (write && COptions::CacheFileHashesAlwaysStore)) &&
            (algorithm == HASH_XXHASH || algorithm == HASH_MD5) &&
            item != nullptr &&
            hashSizeLimit > 64ull * wds::Ki &&
            item->SupportsFilesystemApis() && item->SupportsDuplicateScan();
    }

    bool EnsureCacheOpen(CacheState& s)
    {
        std::shared_lock checkLock(s.tableMutex);
        if (s.file.IsValid()) return true;
        if (s.openAttempted) return false;
        checkLock.unlock();
        std::unique_lock openLock(s.tableMutex);
        return EnsureOpenLocked(s);
    }

    VolumeInfo ResolveVolumeInfo(CacheState& s, const CItem* vol)
    {
        if (vol == nullptr) return {};
        {
            std::scoped_lock lock(s.volumeMutex);
            if (const auto it = s.volumes.find(vol); it != s.volumes.end()) return it->second;
        }

        VolumeInfo info{};
        const std::wstring root = vol->GetPath();
        std::wstring rootWithSlash = root;
        if (!rootWithSlash.empty() && rootWithSlash.back() != L'\\') rootWithSlash.push_back(L'\\');

        WCHAR fsName[32]{};
        if (GetVolumeInformationW(rootWithSlash.c_str(), nullptr, 0, &info.serial,
            nullptr, nullptr, fsName, _countof(fsName)))
        {
            info.persistentFileId = _wcsicmp(fsName, L"NTFS") == 0 || _wcsicmp(fsName, L"ReFS") == 0;
        }

        std::scoped_lock lock(s.volumeMutex);
        s.volumes.try_emplace(vol, info);
        return info;
    }

    bool HasReparseAncestor(const CItem* item, const CItem* vol) noexcept
    {
        for (const CItem* p = item->GetParent(); p != nullptr && p != vol; p = p->GetParent())
        {
            if (p->IsTypeOrFlag(ITRP_JUNCTION, ITRP_SYMLINK)) return true;
        }
        return false;
    }

    std::pair<uint64_t, uint64_t> BuildKey(CacheState& s, const CItem* item,
        const ULONGLONG hashSizeLimit, const uint32_t sampleCount)
    {
        const CItem* vol = item->GetVolumeRoot();
        const VolumeInfo volInfo = ResolveVolumeInfo(s, vol);
        const ULONGLONG fileId = item->IsTypeOrFlag(ITF_WSL) ? 0 : item->GetIndex();
        const bool useFileId = volInfo.persistentFileId && fileId != 0 && !HasReparseAncestor(item, vol);
        const bool sampled = sampleCount > 0;
        // 0 = unsampled, 1 = default 4-sample (legacy-compatible), 2/3/5..64 = custom sample count.
        const uint8_t sampledKey = static_cast<uint8_t>(sampleCount == 4 ? 1 : sampleCount);

        struct KeyHeader
        {
            uint64_t volumeSerial;
            uint64_t fileId;
            uint64_t sizeLimit;
            uint32_t algorithm;
            uint8_t sampled;
            uint8_t byFileId;
            uint8_t pad[2]{};
        } hdr{
            volInfo.serial,
            useFileId ? fileId : 0ull,
            sampled ? 0ull : hashSizeLimit,
            static_cast<uint32_t>(COptions::FileHashAlgorithm.Obj()),
            sampledKey,
            static_cast<uint8_t>(useFileId ? 1 : 0)
        };

        if (useFileId)
        {
            const XXH128_hash_t h = XXH3_128bits(&hdr, sizeof(hdr));
            return { h.high64, h.low64 };
        }

        const std::wstring path = MakeLower(item->GetPath());
        const size_t pathBytes = path.size() * sizeof(wchar_t);
        std::vector<BYTE> buf(sizeof(hdr) + pathBytes);
        std::memcpy(buf.data(), &hdr, sizeof(hdr));
        if (pathBytes > 0) std::memcpy(buf.data() + sizeof(hdr), path.data(), pathBytes);
        const XXH128_hash_t h = XXH3_128bits(buf.data(), buf.size());
        return { h.high64, h.low64 };
    }

    bool GrowByStepLocked(CacheState& s) noexcept
    {
        const uint32_t step = NextGrowStep(s.header.bucketCount);
        if (!s.file.IsValid() || s.header.bucketCount + step > MaxBuckets) return false;

        const uint32_t newTotalBuckets = s.header.bucketCount + step;
        if (!SetFileLength(s.file, (1ull + newTotalBuckets) * PageSize)) return false;

        const uint32_t scanEpoch = s.header.scanEpoch;
        const uint16_t today = CurrentDayIndex();

        for (uint32_t i = 0; i < step; ++i)
        {
            const uint32_t srcIdx = s.header.splitPtr;
            const uint32_t dstIdx = s.header.bucketCount;
            const uint32_t nextMask = (s.header.baseBuckets << (s.header.level + 1u)) - 1u;

            CacheBucket srcBucket{};
            if (!ReadBucket(s.file, srcIdx, srcBucket)) return false;

            CacheBucket keepBucket{};
            CacheBucket moveBucket{};
            size_t keepCount = 0;
            size_t moveCount = 0;

            for (const CacheSlot& slot : srcBucket)
            {
                if (!IsValidSlot(slot) || IsExpired(slot, scanEpoch, today)) continue;
                const uint32_t target = static_cast<uint32_t>(slot.keyLo) & nextMask;
                if (target == dstIdx)
                {
                    if (moveCount < SlotsPerBucket) moveBucket[moveCount++] = slot;
                }
                else
                {
                    if (keepCount < SlotsPerBucket) keepBucket[keepCount++] = slot;
                }
            }

            if (!WriteBucket(s.file, srcIdx, keepBucket) || !WriteBucket(s.file, dstIdx, moveBucket))
            {
                return false;
            }

            ++s.header.bucketCount;
            ++s.header.splitPtr;
            if (s.header.splitPtr >= (s.header.baseBuckets << s.header.level))
            {
                ++s.header.level;
                s.header.splitPtr = 0;
            }
        }

        StampHeader(s.header);
        return WriteAt(s.file, 0, &s.header, PageSize);
    }

    bool HasReusableSlot(const CacheBucket& bucket, const uint64_t keyHi,
        const uint64_t keyLo, const uint32_t scanEpoch, const uint16_t today) noexcept
    {
        for (const CacheSlot& cur : bucket)
        {
            if (IsEmptySlot(cur) || !IsValidSlot(cur) ||
                (cur.keyHi == keyHi && cur.keyLo == keyLo) ||
                IsExpired(cur, scanEpoch, today))
            {
                return true;
            }
        }
        return false;
    }

    void InsertSlotIntoBucket(CacheBucket& bucket, const CacheSlot& entry,
        const uint32_t scanEpoch, const uint16_t today) noexcept
    {
        size_t targetIdx = SlotsPerBucket;
        uint32_t oldestEpoch = std::numeric_limits<uint32_t>::max();
        size_t oldestIdx = 0;

        for (size_t i = 0; i < SlotsPerBucket; ++i)
        {
            const CacheSlot& cur = bucket[i];
            if (!IsEmptySlot(cur) && cur.keyHi == entry.keyHi && cur.keyLo == entry.keyLo && IsValidSlot(cur))
            {
                targetIdx = i;
                break;
            }
            if (IsEmptySlot(cur) || !IsValidSlot(cur) || IsExpired(cur, scanEpoch, today))
            {
                if (targetIdx == SlotsPerBucket) targetIdx = i;
            }
            if (cur.lastSeenEpoch < oldestEpoch)
            {
                oldestEpoch = cur.lastSeenEpoch;
                oldestIdx = i;
            }
        }

        if (targetIdx == SlotsPerBucket) targetIdx = oldestIdx;
        bucket[targetIdx] = entry;
    }

    std::wstring StageLabel(const ULONGLONG hashSizeLimit, const uint32_t sampleCount)
    {
        if (sampleCount > 0) return std::format(L"Sampled ({})", sampleCount);
        if (hashSizeLimit <= 64ull * wds::Ki) return L"64 KiB";
        if (hashSizeLimit <= wds::Mi) return L"1 MiB";
        return L"Full";
    }
}

std::vector<BYTE> CHashCache::Lookup(const CItem* item, const ULONGLONG hashSizeLimit, const uint32_t sampleCount)
{
    if (!IsEligible(item, hashSizeLimit)) return {};

    CacheState& s = State();
    if (s.bypassLookup.load(std::memory_order_relaxed)) return {};
    if (!EnsureCacheOpen(s)) return {};

    const auto [keyHi, keyLo] = BuildKey(s, item, hashSizeLimit, sampleCount);
    if (keyHi == 0 && keyLo == 0) return {};

    const ULONGLONG fileSize = item->GetSizeLogical();
    const uint64_t lastWriteTime = std::bit_cast<uint64_t>(item->GetLastChange());
    const uint16_t today = CurrentDayIndex();

    std::shared_lock tableLock(s.tableMutex);
    if (!s.file.IsValid()) return {};

    const uint32_t bucketIdx = BucketForKey(keyLo, s.header);
    const uint32_t scanEpoch = s.header.scanEpoch;
    ScopedSrwExclusive bucketLock(s.bucketLocks[bucketIdx % s.bucketLocks.size()]);

    CacheBucket bucket{};
    if (!ReadBucket(s.file, bucketIdx, bucket)) return {};

    for (CacheSlot& slot : bucket)
    {
        if (IsEmptySlot(slot) || slot.keyHi != keyHi || slot.keyLo != keyLo) continue;
        if (!IsValidSlot(slot)) return {};
        if (slot.fileSize != fileSize || slot.lastWriteTime != lastWriteTime) return {};

        std::vector<BYTE> digest(slot.digest, slot.digest + slot.digestLen);
        if ((scanEpoch > slot.lastSeenEpoch && scanEpoch - slot.lastSeenEpoch >= 2u) ||
            slot.lastSeenDay != today)
        {
            slot.lastSeenEpoch = scanEpoch;
            slot.lastSeenDay = today;
            StampSlot(slot);
            WriteBucket(s.file, bucketIdx, bucket);
        }
        {
            const DWORD tid = GetCurrentThreadId();
            RegisterThreadExitHook(tid);
            std::scoped_lock activityLock(s.activityMutex);
            ++s.totalCacheHits;
            auto& entry = s.threads[tid];
            entry.threadId = tid;
            entry.exited = false;
            ++entry.cacheHits;
            entry.lastUpdate = std::chrono::steady_clock::now();
            if (!entry.active) entry.status = std::format(L"Cache Hit ({})", StageLabel(hashSizeLimit, sampleCount));
        }
        return digest;
    }

    return {};
}

void CHashCache::Store(const CItem* item, const ULONGLONG hashSizeLimit,
    const uint32_t sampleCount, const std::span<const BYTE> hash)
{
    if (!IsEligible(item, hashSizeLimit, true) || hash.empty() || hash.size() > 16) return;

    const uint64_t lastWriteTime = std::bit_cast<uint64_t>(item->GetLastChange());
    if (IsRacyTimestamp(lastWriteTime)) return;

    CacheState& s = State();
    if (!EnsureCacheOpen(s)) return;
    const auto [keyHi, keyLo] = BuildKey(s, item, hashSizeLimit, sampleCount);
    if (keyHi == 0 && keyLo == 0) return;

    const uint16_t today = CurrentDayIndex();
    CacheSlot newSlot{};
    newSlot.keyHi = keyHi;
    newSlot.keyLo = keyLo;
    newSlot.fileSize = item->GetSizeLogical();
    newSlot.lastWriteTime = lastWriteTime;
    std::memcpy(newSlot.digest, hash.data(), hash.size());
    newSlot.lastSeenDay = today;
    newSlot.digestLen = static_cast<uint8_t>(hash.size());

    bool needGrow = false;
    {
        std::shared_lock tableLock(s.tableMutex);
        if (!s.file.IsValid()) return;

        const uint32_t bucketIdx = BucketForKey(keyLo, s.header);
        const uint32_t scanEpoch = s.header.scanEpoch;
        newSlot.lastSeenEpoch = scanEpoch;
        StampSlot(newSlot);

        ScopedSrwExclusive bucketLock(s.bucketLocks[bucketIdx % s.bucketLocks.size()]);
        CacheBucket bucket{};
        if (!ReadBucket(s.file, bucketIdx, bucket)) return;

        const bool hasReusable = HasReusableSlot(bucket, keyHi, keyLo, scanEpoch, today);

        if (!hasReusable && s.header.bucketCount + NextGrowStep(s.header.bucketCount) <= MaxBuckets)
        {
            needGrow = true;
        }
        else
        {
            InsertSlotIntoBucket(bucket, newSlot, scanEpoch, today);
            WriteBucket(s.file, bucketIdx, bucket);
            return;
        }
    }

    if (needGrow)
    {
        std::unique_lock tableLock(s.tableMutex);
        if (!s.file.IsValid()) return;

        uint32_t bucketIdx = BucketForKey(keyLo, s.header);
        uint32_t scanEpoch = s.header.scanEpoch;
        CacheBucket bucket{};
        if (!ReadBucket(s.file, bucketIdx, bucket)) return;

        const bool stillFull = !HasReusableSlot(bucket, keyHi, keyLo, scanEpoch, today);

        if (stillFull && s.header.bucketCount + NextGrowStep(s.header.bucketCount) <= MaxBuckets)
        {
            GrowByStepLocked(s);
            bucketIdx = BucketForKey(keyLo, s.header);
            scanEpoch = s.header.scanEpoch;
            if (!ReadBucket(s.file, bucketIdx, bucket)) return;
        }

        newSlot.lastSeenEpoch = scanEpoch;
        StampSlot(newSlot);
        InsertSlotIntoBucket(bucket, newSlot, scanEpoch, today);
        WriteBucket(s.file, bucketIdx, bucket);
    }
}

CHashCache::ScopedHashActivity::ScopedHashActivity(
    const CItem* item, const ULONGLONG hashSizeLimit, const uint32_t sampleCount)
{
    if (item == nullptr) return;
    m_threadId = GetCurrentThreadId();
    RegisterThreadExitHook(m_threadId);
    std::wstring path = item->GetPath();
    const ULONGLONG fileSize = item->GetSizeLogical();

    CacheState& s = State();
    std::scoped_lock activityLock(s.activityMutex);
    ++s.totalDiskHashes;
    auto& entry = s.threads[m_threadId];
    entry.threadId = m_threadId;
    entry.active = true;
    entry.exited = false;
    entry.status = std::format(L"Hashing ({})", StageLabel(hashSizeLimit, sampleCount));
    entry.filePath = std::move(path);
    entry.fileSize = fileSize;
    ++entry.diskHashes;
}

CHashCache::ScopedHashActivity::~ScopedHashActivity()
{
    if (m_threadId == 0) return;
    CacheState& s = State();
    std::scoped_lock activityLock(s.activityMutex);
    if (const auto it = s.threads.find(m_threadId); it != s.threads.end())
    {
        it->second.active = false;
        it->second.status = L"Idle";
        it->second.filePath.clear();
        it->second.fileSize = 0;
    }
}

CHashCache::ActivitySnapshot CHashCache::GetActivitySnapshot()
{
    ActivitySnapshot snapshot;
    const auto now = std::chrono::steady_clock::now();
    CacheState& s = State();
    {
        std::scoped_lock activityLock(s.activityMutex);
        snapshot.totalDiskHashes = s.totalDiskHashes;
        snapshot.totalCacheHits = s.totalCacheHits;
        snapshot.threads.reserve(s.threads.size());
        for (const auto& entry : s.threads | std::views::values)
        {
            ThreadActivity copy = entry;
            if (!copy.active && !copy.exited && (now - copy.lastUpdate) > std::chrono::milliseconds(500))
            {
                copy.status = L"Idle";
            }
            snapshot.threads.push_back(std::move(copy));
        }
    }
    std::ranges::sort(snapshot.threads, std::less{}, &ThreadActivity::threadId);
    return snapshot;
}

void CHashCache::SetBypassLookup(const bool bypass) noexcept
{
    State().bypassLookup.store(bypass, std::memory_order_relaxed);
}

void CHashCache::AdvanceScanEpoch()
{
    CacheState& s = State();
    {
        std::scoped_lock volLock(s.volumeMutex);
        s.volumes.clear();
    }
    {
        std::scoped_lock activityLock(s.activityMutex);
        s.threads.clear();
        s.totalDiskHashes = 0;
        s.totalCacheHits = 0;
    }
    if (!COptions::CacheFileHashes && !COptions::CacheFileHashesAlwaysStore) return;

    bool shouldAutoOptimize = false;
    {
        std::unique_lock tableLock(s.tableMutex);
        if (!EnsureOpenLocked(s)) return;
        ++s.header.scanEpoch;
        StampHeader(s.header);
        WriteAt(s.file, 0, &s.header, PageSize);
        shouldAutoOptimize = (s.header.scanEpoch % MaxStaleEpochs) == 0 && s.header.bucketCount > BaseBuckets;
    }

    if (shouldAutoOptimize) Optimize();
}

CHashCache::OptimizeResult CHashCache::Optimize()
{
    OptimizeResult result{};
    CacheState& s = State();
    std::unique_lock tableLock(s.tableMutex);
    if (!EnsureOpenLocked(s)) return result;

    result.oldBytes = (1ull + s.header.bucketCount) * PageSize;
    const uint32_t scanEpoch = s.header.scanEpoch;
    const uint16_t today = CurrentDayIndex();

    std::vector<CacheSlot> liveSlots;
    CacheBucket bucket{};
    for (uint32_t b = 0; b < s.header.bucketCount; ++b)
    {
        if (!ReadBucket(s.file, b, bucket)) return result;
        for (const CacheSlot& slot : bucket)
        {
            if (IsEmptySlot(slot)) continue;
            if (!IsValidSlot(slot))
            {
                ++result.droppedCorrupt;
                continue;
            }
            if (IsExpired(slot, scanEpoch, today))
            {
                ++result.droppedStale;
                continue;
            }
            liveSlots.push_back(slot);
        }
    }

    result.kept = liveSlots.size();

    // Choose the smallest valid bucket count (1 -> 2 -> 4 -> 8 -> 16 -> 24... MiB) targeting <= ~60% load factor.
    const uint64_t desiredSlots = (liveSlots.size() * 10ull + 5ull) / 6ull;
    const uint32_t neededBuckets = static_cast<uint32_t>((desiredSlots + SlotsPerBucket - 1) / SlotsPerBucket);
    uint32_t targetBuckets = BaseBuckets;
    while (targetBuckets < neededBuckets)
    {
        const uint32_t step = NextGrowStep(targetBuckets);
        if (targetBuckets + step > MaxBuckets) break;
        targetBuckets += step;
    }

    CacheHeader nextHeader = s.header;
    nextHeader.bucketCount = targetBuckets;
    LinearStateForBucketCount(targetBuckets, nextHeader.level, nextHeader.splitPtr);
    StampHeader(nextHeader);

    const std::wstring path = CacheFilePath();
    const std::wstring tmpPath = path + L".tmp";
    SmartPointer tmpHandle(CloseHandle, HANDLE{});
    if (!CreateEmptyCacheFile(tmpPath, nextHeader, tmpHandle)) return result;

    std::vector<CacheBucket> newBuckets(targetBuckets);
    for (const CacheSlot& slot : liveSlots)
    {
        const uint32_t b = BucketForKey(slot.keyLo, nextHeader);
        InsertSlotIntoBucket(newBuckets[b], slot, scanEpoch, today);
    }

    for (uint32_t b = 0; b < targetBuckets; ++b)
    {
        if (!WriteBucket(tmpHandle, b, newBuckets[b])) return result;
    }
    FlushFileBuffers(tmpHandle);
    tmpHandle.Release();
    s.file.Release();

    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        DeleteFileW(tmpPath.c_str());
        s.openAttempted = false;
        return result;
    }

    s.openAttempted = false;
    EnsureOpenLocked(s);
    result.capacity = static_cast<uint64_t>(targetBuckets) * SlotsPerBucket;
    result.newBytes = (1ull + targetBuckets) * PageSize;
    result.succeeded = true;
    return result;
}

bool CHashCache::Clear()
{
    CacheState& s = State();
    std::unique_lock tableLock(s.tableMutex);
    s.file.Release();
    s.openAttempted = false;
    const std::wstring path = CacheFilePath();
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return true;
    return DeleteFileW(path.c_str()) != 0;
}
