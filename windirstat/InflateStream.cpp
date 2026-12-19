// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "InflateStream.h"

#include <algorithm>
#include <cstring>

namespace
{
    enum class BlockType : uint8_t { Stored = 0, FixedHuffman = 1, DynamicHuffman = 2 };

    constexpr size_t WindowMask = InflateStream::WindowSize - 1;
    constexpr int EndOfBlockSymbol = 256;
    constexpr int MaxLiteralLengthSymbol = 285;
    constexpr int RepeatPrevLenSymbol = 16;
    constexpr int RepeatZeroShortSymbol = 17;
    constexpr uint64_t CancelCheckIntervalMask = 0xFFFFull;
}

InflateStream::InflateStream(const InflateSource src, const uint64_t compressedLimit,
    const InflateCancel cancel, const uint64_t maxOutputBytes) noexcept
    : m_src(src), m_compressedLimit(compressedLimit), m_cancel(cancel), m_maxOutputBytes(maxOutputBytes)
{
    m_window.fill(0);
}

bool InflateStream::Read(uint8_t* out, const size_t maxBytes, size_t& outRead, bool& eof)
{
    outRead = 0;
    eof = false;

    while (outRead < maxBytes)
    {
        if (m_state == State::Finished)
        {
            eof = true;
            return true;
        }
        if (m_state == State::Error) return false;

        if (m_cancel.check != nullptr && (m_totalOut & CancelCheckIntervalMask) == 0)
        {
            m_cancel.check(m_cancel.context);
        }

        switch (m_state)
        {
        case State::BlockHeader:
            if (!BeginBlock()) { m_state = State::Error; return false; }
            break;

        case State::StoredBlock:
            while (m_storedRemaining > 0 && outRead < maxBytes)
            {
                uint8_t b = 0;
                if (!ReadRawByte(b) || !EmitByte(b, out, outRead)) { m_state = State::Error; return false; }
                --m_storedRemaining;
            }
            if (m_storedRemaining == 0) m_state = m_finalBlock ? State::Finished : State::BlockHeader;
            break;

        case State::HuffmanLoop:
            if (!StepHuffman(out, maxBytes, outRead)) { m_state = State::Error; return false; }
            break;

        case State::CopyMatch:
            while (m_matchLen > 0 && outRead < maxBytes)
            {
                const uint8_t b = m_window[(m_winPos - m_matchDist) & WindowMask];
                if (!EmitByte(b, out, outRead)) { m_state = State::Error; return false; }
                --m_matchLen;
            }
            if (m_matchLen == 0) m_state = State::HuffmanLoop;
            break;

        case State::Finished:
        case State::Error:
            break;
        }
    }
    return true;
}

bool InflateStream::Skip(const uint64_t bytes, uint64_t& outSkipped)
{
    std::array<uint8_t, 4096> scratch{};
    outSkipped = 0;
    while (outSkipped < bytes)
    {
        const size_t chunk = static_cast<size_t>(std::min<uint64_t>(scratch.size(), bytes - outSkipped));
        size_t got = 0;
        bool eof = false;
        if (!Read(scratch.data(), chunk, got, eof)) return false;
        outSkipped += got;
        if (eof) break;
    }
    return true;
}

// Subtract whole bytes still buffered in m_bitBuf so callers can seek directly to a GZIP trailer.
uint64_t InflateStream::ConsumedInputBytes() const noexcept
{
    return m_srcConsumed - static_cast<uint64_t>(m_bitCount / 8);
}

// Build canonical Huffman table sorted by code length (RFC 1951 §3.2.2).
bool InflateStream::BuildTable(const std::span<const uint8_t> lengths, HuffTable& table) noexcept
{
    table.counts.fill(0);
    table.maxBits = 0;

    for (const uint8_t len : lengths)
    {
        if (len > 15) return false;
        if (len > 0)
        {
            ++table.counts[len];
            if (len > table.maxBits) table.maxBits = len;
        }
    }

    if (table.maxBits == 0) return true;

    int left = 1;
    for (int bits = 1; bits <= 15; ++bits)
    {
        left <<= 1;
        left -= table.counts[bits];
        if (left < 0) return false;
    }

    std::array<uint16_t, 16> offsets{};
    uint16_t sum = 0;
    for (int bits = 1; bits <= 15; ++bits)
    {
        offsets[bits] = sum;
        sum = static_cast<uint16_t>(sum + table.counts[bits]);
    }

    for (size_t sym = 0; sym < lengths.size(); ++sym)
    {
        const uint8_t len = lengths[sym];
        if (len != 0) table.symbols[offsets[len]++] = static_cast<uint16_t>(sym);
    }
    return true;
}

bool InflateStream::EnsureBits(const int needed)
{
    while (m_bitCount < needed)
    {
        uint8_t b = 0;
        if (!ReadRawByte(b)) return false;
        m_bitBuf |= static_cast<uint64_t>(b) << m_bitCount;
        m_bitCount += 8;
    }
    return true;
}

bool InflateStream::ReadBits(const int n, uint32_t& out)
{
    if (n == 0) { out = 0; return true; }
    if (!EnsureBits(n)) return false;
    out = static_cast<uint32_t>(m_bitBuf & ((1ull << n) - 1ull));
    m_bitBuf >>= n;
    m_bitCount -= n;
    return true;
}

bool InflateStream::ReadRawByte(uint8_t& out)
{
    if (m_srcConsumed >= m_compressedLimit || m_src.readByte == nullptr) return false;
    if (!m_src.readByte(m_src.context, out)) return false;
    ++m_srcConsumed;
    return true;
}

void InflateStream::AlignToByte() noexcept
{
    const int drop = m_bitCount & 7;
    m_bitBuf >>= drop;
    m_bitCount -= drop;
}

// Bit-by-bit canonical decode without a lookup table (keeps state small and auditable).
bool InflateStream::DecodeSymbol(const HuffTable& table, int& outSym)
{
    if (table.maxBits == 0) return false;
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= table.maxBits; ++len)
    {
        uint32_t bit = 0;
        if (!ReadBits(1, bit)) return false;
        code |= static_cast<int>(bit);
        const int count = table.counts[len];
        if (code - count < first)
        {
            outSym = table.symbols[static_cast<size_t>(index + (code - first))];
            return true;
        }
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return false;
}

// Read 3-bit RFC 1951 block header: BFINAL (bit 0) and BTYPE (bits 1-2).
bool InflateStream::BeginBlock()
{
    if (m_cancel.check != nullptr) m_cancel.check(m_cancel.context);

    uint32_t hdr = 0;
    if (!ReadBits(3, hdr)) return false;
    m_finalBlock = (hdr & 1u) != 0;
    const auto btype = static_cast<BlockType>(hdr >> 1);

    if (btype == BlockType::Stored)
    {
        AlignToByte();
        uint8_t lenBytes[4]{};
        for (uint8_t& b : lenBytes)
        {
            if (m_bitCount >= 8)
            {
                b = static_cast<uint8_t>(m_bitBuf & 0xFFu);
                m_bitBuf >>= 8;
                m_bitCount -= 8;
            }
            else if (!ReadRawByte(b)) return false;
        }
        uint16_t len = 0;
        uint16_t nlen = 0;
        std::memcpy(&len, lenBytes, sizeof(len));
        std::memcpy(&nlen, lenBytes + 2, sizeof(nlen));
        if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) return false;
        m_storedRemaining = len;
        m_state = len == 0 ? (m_finalBlock ? State::Finished : State::BlockHeader) : State::StoredBlock;
        return true;
    }

    if (btype == BlockType::FixedHuffman)
    {
        std::array<uint8_t, 288> litLen{};
        for (size_t i = 0; i <= 143; ++i) litLen[i] = 8;
        for (size_t i = 144; i <= 255; ++i) litLen[i] = 9;
        for (size_t i = 256; i <= 279; ++i) litLen[i] = 7;
        for (size_t i = 280; i <= 287; ++i) litLen[i] = 8;
        std::array<uint8_t, 32> distLen{};
        distLen.fill(5);
        if (!BuildTable(litLen, m_litTable) || !BuildTable(distLen, m_distTable)) return false;
        m_state = State::HuffmanLoop;
        return true;
    }

    if (btype == BlockType::DynamicHuffman) return ReadDynamicTables();
    return false;
}

// Decode dynamic literal/length and distance Huffman tables (RFC 1951 §3.2.7).
bool InflateStream::ReadDynamicTables()
{
    static constexpr std::array<uint8_t, 19> clOrder{
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    uint32_t hlit = 0, hdist = 0, hclen = 0;
    if (!ReadBits(5, hlit) || !ReadBits(5, hdist) || !ReadBits(4, hclen)) return false;
    const size_t nLit = hlit + 257;
    const size_t nDist = hdist + 1;
    const size_t nCode = hclen + 4;
    if (nLit > 286 || nDist > 30) return false;

    std::array<uint8_t, 19> clLengths{};
    for (size_t i = 0; i < nCode; ++i)
    {
        uint32_t v = 0;
        if (!ReadBits(3, v)) return false;
        clLengths[clOrder[i]] = static_cast<uint8_t>(v);
    }

    HuffTable clTable;
    if (!BuildTable(clLengths, clTable)) return false;

    std::array<uint8_t, 286 + 30> lengths{};
    const size_t total = nLit + nDist;
    size_t idx = 0;
    while (idx < total)
    {
        int sym = 0;
        if (!DecodeSymbol(clTable, sym)) return false;
        if (sym < RepeatPrevLenSymbol)
        {
            lengths[idx++] = static_cast<uint8_t>(sym);
        }
        else
        {
            uint8_t val = 0;
            size_t repeat = 0;
            uint32_t extra = 0;
            if (sym == RepeatPrevLenSymbol)
            {
                if (idx == 0 || !ReadBits(2, extra)) return false;
                val = lengths[idx - 1];
                repeat = 3 + extra;
            }
            else if (sym == RepeatZeroShortSymbol)
            {
                if (!ReadBits(3, extra)) return false;
                repeat = 3 + extra;
            }
            else
            {
                if (!ReadBits(7, extra)) return false;
                repeat = 11 + extra;
            }
            if (idx + repeat > total) return false;
            while (repeat-- > 0) lengths[idx++] = val;
        }
    }

    if (lengths[EndOfBlockSymbol] == 0) return false;
    if (!BuildTable(std::span(lengths.data(), nLit), m_litTable)) return false;
    if (!BuildTable(std::span(lengths.data() + nLit, nDist), m_distTable)) return false;
    m_state = State::HuffmanLoop;
    return true;
}

bool InflateStream::StepHuffman(uint8_t* out, const size_t maxBytes, size_t& outRead)
{
    static constexpr std::array<uint16_t, 29> lenBase{
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr std::array<uint8_t, 29> lenExtra{
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr std::array<uint16_t, 30> distBase{
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr std::array<uint8_t, 30> distExtra{
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    while (outRead < maxBytes)
    {
        int sym = 0;
        if (!DecodeSymbol(m_litTable, sym)) return false;

        if (sym < EndOfBlockSymbol)
        {
            if (!EmitByte(static_cast<uint8_t>(sym), out, outRead)) return false;
            continue;
        }
        if (sym == EndOfBlockSymbol)
        {
            m_state = m_finalBlock ? State::Finished : State::BlockHeader;
            return true;
        }
        if (sym > MaxLiteralLengthSymbol) return false;

        const size_t lenIdx = static_cast<size_t>(sym - 257);
        uint32_t extra = 0;
        if (!ReadBits(lenExtra[lenIdx], extra)) return false;
        m_matchLen = lenBase[lenIdx] + extra;

        int distSym = 0;
        if (!DecodeSymbol(m_distTable, distSym) || distSym >= 30) return false;
        uint32_t distBits = 0;
        if (!ReadBits(distExtra[distSym], distBits)) return false;
        m_matchDist = distBase[distSym] + distBits;

        if (m_matchDist == 0 || m_matchDist > WindowSize || m_matchDist > m_totalOut) return false;
        m_state = State::CopyMatch;
        return true;
    }
    return true;
}

bool InflateStream::EmitByte(const uint8_t b, uint8_t* out, size_t& outRead) noexcept
{
    if (m_totalOut >= m_maxOutputBytes) return false;
    m_window[m_winPos] = b;
    m_winPos = (m_winPos + 1) & WindowMask;
    ++m_totalOut;
    out[outRead++] = b;
    return true;
}

bool InflateToBuffer(const InflateSource src, const uint64_t compressedLimit,
    std::vector<std::byte>& out, const uint64_t maxOut, const InflateCancel cancel)
{
    out.clear();
    InflateStream inflate(src, compressedLimit, cancel, maxOut);
    std::array<uint8_t, 32 * wds::Ki> chunk{};
    for (;;)
    {
        size_t got = 0;
        bool eof = false;
        if (!inflate.Read(chunk.data(), chunk.size(), got, eof)) return false;
        if (got > maxOut - out.size()) return false;
        const auto* bytes = reinterpret_cast<const std::byte*>(chunk.data());
        out.insert(out.end(), bytes, bytes + got);
        if (eof) return true;
    }
}
