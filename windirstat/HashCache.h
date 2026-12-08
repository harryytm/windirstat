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
        uint64_t allocatedBytes = 0;
        bool succeeded = false;
    };

    static std::vector<BYTE> Lookup(const CItem* item, ULONGLONG hashSizeLimit, uint32_t sampleCount);
    static void Store(const CItem* item, ULONGLONG hashSizeLimit, uint32_t sampleCount, std::span<const BYTE> hash);
    static void SetBypassLookup(bool bypass) noexcept;
    static void AdvanceScanEpoch();
    static OptimizeResult Optimize();
    static bool Clear();
};
