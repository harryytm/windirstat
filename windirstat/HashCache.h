// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"

class CItem;

class CHashCache final
{
public:
    struct OptimizeResult
    {
        uint64_t kept = 0;
        uint64_t capacity = 0;
        uint64_t droppedCorrupt = 0;
        uint64_t droppedStale = 0;
        uint64_t oldBytes = 0;
        uint64_t newBytes = 0;
        bool succeeded = false;
    };

    struct ThreadActivity
    {
        DWORD threadId = 0;
        std::wstring status;
        std::wstring filePath;
        ULONGLONG fileSize = 0;
        uint64_t diskHashes = 0;
        uint64_t cacheHits = 0;
        std::chrono::steady_clock::time_point lastUpdate{};
        bool active = false;
        bool exited = false;
    };

    struct ActivitySnapshot
    {
        std::vector<ThreadActivity> threads;
        uint64_t totalDiskHashes = 0;
        uint64_t totalCacheHits = 0;
    };

    class ScopedHashActivity final
    {
    public:
        ScopedHashActivity(const CItem* item, ULONGLONG hashSizeLimit, uint32_t sampleCount);
        ~ScopedHashActivity();
        ScopedHashActivity(const ScopedHashActivity&) = delete;
        ScopedHashActivity& operator=(const ScopedHashActivity&) = delete;

    private:
        DWORD m_threadId = 0;
    };

    static std::vector<BYTE> Lookup(const CItem* item, ULONGLONG hashSizeLimit, uint32_t sampleCount);
    static void Store(const CItem* item, ULONGLONG hashSizeLimit, uint32_t sampleCount, std::span<const BYTE> hash);
    static void SetBypassLookup(bool bypass) noexcept;
    static void AdvanceScanEpoch();
    static OptimizeResult Optimize();
    static bool Clear();
    static ActivitySnapshot GetActivitySnapshot();
};
