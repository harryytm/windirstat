// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

struct InflateSource
{
    void* context = nullptr;
    bool (*readByte)(void* context, uint8_t& out) = nullptr;
};

struct InflateCancel
{
    void* context = nullptr;
    void (*check)(void* context) = nullptr;
};

// Standalone streaming RFC 1951 (raw DEFLATE) decompressor with zero WinDirStat dependencies.
class InflateStream final
{
public:
    static constexpr size_t WindowSize = 32768;

    InflateStream(InflateSource src, uint64_t compressedLimit,
        InflateCancel cancel = {}, uint64_t maxOutputBytes = UINT64_MAX) noexcept;

    bool Read(uint8_t* out, size_t maxBytes, size_t& outRead, bool& eof);
    bool Skip(uint64_t bytes, uint64_t& outSkipped);
    uint64_t ConsumedInputBytes() const noexcept;

private:
    enum class State : uint8_t { BlockHeader, StoredBlock, HuffmanLoop, CopyMatch, Finished, Error };

    struct HuffTable
    {
        std::array<uint16_t, 16> counts{};
        std::array<uint16_t, 288> symbols{};
        int maxBits = 0;
    };

    static bool BuildTable(std::span<const uint8_t> lengths, HuffTable& table) noexcept;
    bool EnsureBits(int needed);
    bool ReadBits(int n, uint32_t& out);
    bool ReadRawByte(uint8_t& out);
    void AlignToByte() noexcept;
    bool DecodeSymbol(const HuffTable& table, int& outSym);
    bool BeginBlock();
    bool ReadDynamicTables();
    bool StepHuffman(uint8_t* out, size_t maxBytes, size_t& outRead);
    bool EmitByte(uint8_t b, uint8_t* out, size_t& outRead) noexcept;

    InflateSource m_src;
    uint64_t m_compressedLimit = 0;
    uint64_t m_srcConsumed = 0;
    InflateCancel m_cancel;
    uint64_t m_maxOutputBytes = UINT64_MAX;

    uint64_t m_bitBuf = 0;
    int m_bitCount = 0;
    State m_state = State::BlockHeader;
    bool m_finalBlock = false;
    size_t m_storedRemaining = 0;
    size_t m_matchLen = 0;
    size_t m_matchDist = 0;
    HuffTable m_litTable;
    HuffTable m_distTable;
    std::array<uint8_t, WindowSize> m_window{};
    size_t m_winPos = 0;
    uint64_t m_totalOut = 0;
};

bool InflateToBuffer(InflateSource src, uint64_t compressedLimit,
    std::vector<std::byte>& out, uint64_t maxOut, InflateCancel cancel = {});
