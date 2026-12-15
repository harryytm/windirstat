// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "FinderArchive.h"
#include <charconv>

namespace
{
    constexpr int MaxNestDepth = 4;
    constexpr ULONGLONG MaxNestedInflateBytes = 64ull * wds::Mi;
    constexpr size_t ReadBufferSize = 64 * wds::Ki;

    bool EndsWithIgnoreCase(const std::wstring_view s, const std::wstring_view suffix) noexcept
    {
        return s.size() > suffix.size() &&
            _wcsnicmp(s.data() + s.size() - suffix.size(), suffix.data(), suffix.size()) == 0;
    }

    template <typename T>
    T ReadLE(const uint8_t* p) noexcept
    {
        T v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }

    FILETIME UnixTimeToFileTime(const uint64_t unixSeconds) noexcept
    {
        if (unixSeconds == 0) return {};
        const ULONGLONG ticks = (unixSeconds + 11644473600ull) * 10000000ull;
        return FILETIME{ static_cast<DWORD>(ticks & 0xFFFFFFFFull), static_cast<DWORD>(ticks >> 32) };
    }

    FILETIME DosTimeToFileTime(const uint16_t dosDate, const uint16_t dosTime) noexcept
    {
        FILETIME localFt{};
        FILETIME utcFt{};
        if (dosDate == 0 && dosTime == 0) return {};
        if (!DosDateTimeToFileTime(dosDate, dosTime, &localFt)) return {};
        if (!LocalFileTimeToFileTime(&localFt, &utcFt)) return localFt;
        return utcFt;
    }

    std::wstring MultiByteToWide(const std::string_view bytes, const UINT codePage)
    {
        if (bytes.empty()) return {};
        const int len = MultiByteToWideChar(codePage, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (len <= 0) return {};
        std::wstring result;
        result.resize_and_overwrite(static_cast<size_t>(len), [&](WCHAR* buf, const size_t n) noexcept
        {
            return static_cast<size_t>(MultiByteToWideChar(codePage, 0, bytes.data(), static_cast<int>(bytes.size()), buf, static_cast<int>(n)));
        });
        return result;
    }

    std::wstring DecodeZipName(const std::string_view raw, const bool utf8)
    {
        if (utf8)
        {
            if (auto w = MultiByteToWide(raw, CP_UTF8); !w.empty()) return w;
        }
        if (auto w = MultiByteToWide(raw, CP_OEMCP); !w.empty()) return w;
        return MultiByteToWide(raw, CP_ACP);
    }

    bool NormalizeArchivePath(const std::wstring_view raw, std::wstring& outPath, bool& isDir)
    {
        outPath.clear();
        if (raw.empty()) return false;

        std::wstring tmp(raw);
        for (WCHAR& ch : tmp)
        {
            if (ch == L'\\') ch = L'/';
        }
        isDir = isDir || tmp.ends_with(L'/');

        std::wstring_view view(tmp);
        if (view.size() >= 2 && view[1] == L':') view.remove_prefix(2);
        while (view.starts_with(L'/')) view.remove_prefix(1);
        while (view.ends_with(L'/')) view.remove_suffix(1);

        size_t pos = 0;
        while (pos < view.size())
        {
            const size_t next = view.find(L'/', pos);
            const std::wstring_view seg = next == std::wstring_view::npos ?
                view.substr(pos) : view.substr(pos, next - pos);
            pos = next == std::wstring_view::npos ? view.size() : next + 1;

            if (seg.empty() || seg == L".") continue;
            if (seg == L"..") return false;
            if (!outPath.empty()) outPath += L'/';
            outPath += seg;
        }
        return !outPath.empty();
    }

    std::wstring JoinArchivePrefix(const std::wstring_view prefix, const std::wstring_view relative)
    {
        return prefix.empty() ? std::wstring(relative) : std::wstring(prefix) + L'/' + std::wstring(relative);
    }

    class ByteReader final
    {
    public:
        ByteReader(const HANDLE handle, const ULONGLONG baseOffset, const ULONGLONG size)
            : m_handle(handle), m_baseOffset(baseOffset), m_size(size), m_buffer(ReadBufferSize)
        {
        }

        explicit ByteReader(const std::span<const std::byte> mem) noexcept
            : m_mem(mem), m_size(mem.size()), m_isMemory(true)
        {
        }

        ULONGLONG Size() const noexcept { return m_size; }
        ULONGLONG Tell() const noexcept { return m_pos; }

        bool Seek(const ULONGLONG offset) noexcept
        {
            if (offset > m_size) return false;
            m_pos = offset;
            return true;
        }

        ByteReader SubReader(const ULONGLONG offset, const ULONGLONG length) const
        {
            const ULONGLONG clamped = offset <= m_size ? std::min(length, m_size - offset) : 0;
            if (m_isMemory)
            {
                return ByteReader(m_mem.subspan(static_cast<size_t>(std::min<ULONGLONG>(offset, m_size)),
                    static_cast<size_t>(clamped)));
            }
            return ByteReader(m_handle, m_baseOffset + offset, clamped);
        }

        size_t ReadSome(void* dst, const size_t n) noexcept
        {
            if (n == 0 || m_pos >= m_size) return 0;
            const size_t toRead = static_cast<size_t>(std::min<ULONGLONG>(n, m_size - m_pos));

            if (m_isMemory)
            {
                std::memcpy(dst, m_mem.data() + m_pos, toRead);
                m_pos += toRead;
                return toRead;
            }

            auto* out = static_cast<uint8_t*>(dst);
            size_t total = 0;
            while (total < toRead)
            {
                if (m_pos < m_bufStart || m_pos >= m_bufStart + m_bufLen)
                {
                    if (!Refill()) break;
                }
                const size_t offsetInBuf = static_cast<size_t>(m_pos - m_bufStart);
                const size_t avail = m_bufLen - offsetInBuf;
                const size_t chunk = std::min(avail, toRead - total);
                std::memcpy(out + total, m_buffer.data() + offsetInBuf, chunk);
                m_pos += chunk;
                total += chunk;
            }
            return total;
        }

        bool ReadExact(void* dst, const size_t n) noexcept
        {
            return ReadSome(dst, n) == n;
        }

        bool ReadByte(uint8_t& out) noexcept
        {
            if (m_pos >= m_size) return false;
            if (m_isMemory)
            {
                out = static_cast<uint8_t>(m_mem[static_cast<size_t>(m_pos++)]);
                return true;
            }
            if (m_pos < m_bufStart || m_pos >= m_bufStart + m_bufLen)
            {
                if (!Refill()) return false;
            }
            out = m_buffer[static_cast<size_t>(m_pos - m_bufStart)];
            ++m_pos;
            return true;
        }

    private:
        bool Refill() noexcept
        {
            if (m_pos >= m_size) return false;
            LARGE_INTEGER li{};
            li.QuadPart = static_cast<LONGLONG>(m_baseOffset + m_pos);
            if (!SetFilePointerEx(m_handle, li, nullptr, FILE_BEGIN)) return false;

            const DWORD toRead = static_cast<DWORD>(std::min<ULONGLONG>(m_buffer.size(), m_size - m_pos));
            DWORD bytesRead = 0;
            if (!ReadFile(m_handle, m_buffer.data(), toRead, &bytesRead, nullptr) || bytesRead == 0) return false;
            m_bufStart = m_pos;
            m_bufLen = bytesRead;
            return true;
        }

        HANDLE m_handle = INVALID_HANDLE_VALUE;
        ULONGLONG m_baseOffset = 0;
        ULONGLONG m_size = 0;
        ULONGLONG m_pos = 0;
        std::vector<uint8_t> m_buffer;
        ULONGLONG m_bufStart = 0;
        size_t m_bufLen = 0;
        std::span<const std::byte> m_mem;
        bool m_isMemory = false;
    };

    class InflateStream final
    {
    public:
        InflateStream(ByteReader& src, const ULONGLONG compressedLimit, BlockingQueue<CItem*>* queue) noexcept
            : m_src(src), m_compressedLimit(compressedLimit), m_queue(queue)
        {
            m_window.fill(0);
        }

        bool Read(uint8_t* out, const size_t maxBytes, size_t& outRead, bool& eof) noexcept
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

                if (m_queue != nullptr && (m_totalOut & 0xFFFFull) == 0 && m_queue->IsPauseOrCancelRequested())
                {
                    m_queue->WaitIfSuspended();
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
                        if (!ReadRawByte(b)) { m_state = State::Error; return false; }
                        EmitByte(b, out, outRead);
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
                        const uint8_t b = m_window[(m_winPos - m_matchDist) & 0x7FFFu];
                        EmitByte(b, out, outRead);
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

        bool Skip(const ULONGLONG bytes, ULONGLONG& outSkipped) noexcept
        {
            std::array<uint8_t, 4096> scratch{};
            outSkipped = 0;
            while (outSkipped < bytes)
            {
                const size_t chunk = static_cast<size_t>(std::min<ULONGLONG>(scratch.size(), bytes - outSkipped));
                size_t got = 0;
                bool eof = false;
                if (!Read(scratch.data(), chunk, got, eof)) return false;
                outSkipped += got;
                if (eof) break;
            }
            return true;
        }

        ULONGLONG ConsumedInputBytes() const noexcept
        {
            return m_srcConsumed - static_cast<ULONGLONG>(m_bitCount / 8);
        }

    private:
        enum class State : uint8_t { BlockHeader, StoredBlock, HuffmanLoop, CopyMatch, Finished, Error };

        struct HuffTable
        {
            std::array<uint16_t, 16> counts{};
            std::array<uint16_t, 16> offsets{};
            std::array<uint16_t, 288> symbols{};
            int maxBits = 0;
        };

        static bool BuildTable(const std::span<const uint8_t> lengths, HuffTable& table) noexcept
        {
            table.counts.fill(0);
            table.offsets.fill(0);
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

            uint16_t sum = 0;
            for (int bits = 1; bits <= 15; ++bits)
            {
                table.offsets[bits] = sum;
                sum = static_cast<uint16_t>(sum + table.counts[bits]);
            }

            for (size_t sym = 0; sym < lengths.size(); ++sym)
            {
                const uint8_t len = lengths[sym];
                if (len != 0) table.symbols[table.offsets[len]++] = static_cast<uint16_t>(sym);
            }

            sum = 0;
            for (int bits = 1; bits <= 15; ++bits)
            {
                table.offsets[bits] = sum;
                sum = static_cast<uint16_t>(sum + table.counts[bits]);
            }
            return true;
        }

        bool EnsureBits(const int needed) noexcept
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

        bool ReadBits(const int n, uint32_t& out) noexcept
        {
            if (n == 0) { out = 0; return true; }
            if (!EnsureBits(n)) return false;
            out = static_cast<uint32_t>(m_bitBuf & ((1ull << n) - 1ull));
            m_bitBuf >>= n;
            m_bitCount -= n;
            return true;
        }

        bool ReadRawByte(uint8_t& out) noexcept
        {
            if (m_srcConsumed >= m_compressedLimit) return false;
            if (!m_src.ReadByte(out)) return false;
            ++m_srcConsumed;
            return true;
        }

        void AlignToByte() noexcept
        {
            const int drop = m_bitCount & 7;
            m_bitBuf >>= drop;
            m_bitCount -= drop;
        }

        bool DecodeSymbol(const HuffTable& table, int& outSym) noexcept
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

        bool BeginBlock() noexcept
        {
            uint32_t hdr = 0;
            if (!ReadBits(3, hdr)) return false;
            m_finalBlock = (hdr & 1u) != 0;
            const uint32_t btype = hdr >> 1;

            if (btype == 0)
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
                const uint16_t len = ReadLE<uint16_t>(lenBytes);
                const uint16_t nlen = ReadLE<uint16_t>(lenBytes + 2);
                if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) return false;
                m_storedRemaining = len;
                m_state = len == 0 ? (m_finalBlock ? State::Finished : State::BlockHeader) : State::StoredBlock;
                return true;
            }

            if (btype == 1)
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

            if (btype == 2) return ReadDynamicTables();
            return false;
        }

        bool ReadDynamicTables() noexcept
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
                if (sym < 16)
                {
                    lengths[idx++] = static_cast<uint8_t>(sym);
                }
                else
                {
                    uint8_t val = 0;
                    size_t repeat = 0;
                    uint32_t extra = 0;
                    if (sym == 16)
                    {
                        if (idx == 0 || !ReadBits(2, extra)) return false;
                        val = lengths[idx - 1];
                        repeat = 3 + extra;
                    }
                    else if (sym == 17)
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

            if (lengths[256] == 0) return false;
            if (!BuildTable(std::span(lengths.data(), nLit), m_litTable)) return false;
            if (!BuildTable(std::span(lengths.data() + nLit, nDist), m_distTable)) return false;
            m_state = State::HuffmanLoop;
            return true;
        }

        bool StepHuffman(uint8_t* out, const size_t maxBytes, size_t& outRead) noexcept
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

                if (sym < 256)
                {
                    EmitByte(static_cast<uint8_t>(sym), out, outRead);
                    continue;
                }
                if (sym == 256)
                {
                    m_state = m_finalBlock ? State::Finished : State::BlockHeader;
                    return true;
                }
                if (sym > 285) return false;

                const size_t lenIdx = static_cast<size_t>(sym - 257);
                uint32_t extra = 0;
                if (!ReadBits(lenExtra[lenIdx], extra)) return false;
                m_matchLen = lenBase[lenIdx] + extra;

                int distSym = 0;
                if (!DecodeSymbol(m_distTable, distSym) || distSym >= 30) return false;
                uint32_t distBits = 0;
                if (!ReadBits(distExtra[distSym], distBits)) return false;
                m_matchDist = distBase[distSym] + distBits;

                if (m_matchDist == 0 || m_matchDist > 32768 || m_matchDist > m_totalOut) return false;
                m_state = State::CopyMatch;
                return true;
            }
            return true;
        }

        void EmitByte(const uint8_t b, uint8_t* out, size_t& outRead) noexcept
        {
            m_window[m_winPos] = b;
            m_winPos = (m_winPos + 1) & 0x7FFFu;
            ++m_totalOut;
            out[outRead++] = b;
        }

        ByteReader& m_src;
        ULONGLONG m_compressedLimit = 0;
        ULONGLONG m_srcConsumed = 0;
        BlockingQueue<CItem*>* m_queue = nullptr;

        uint64_t m_bitBuf = 0;
        int m_bitCount = 0;
        State m_state = State::BlockHeader;
        bool m_finalBlock = false;
        size_t m_storedRemaining = 0;
        size_t m_matchLen = 0;
        size_t m_matchDist = 0;
        HuffTable m_litTable;
        HuffTable m_distTable;
        std::array<uint8_t, 32768> m_window{};
        size_t m_winPos = 0;
        ULONGLONG m_totalOut = 0;
    };

    bool InflateToBuffer(ByteReader& src, const ULONGLONG compressedLimit, std::vector<std::byte>& out,
        const ULONGLONG maxOut, BlockingQueue<CItem*>* queue)
    {
        out.clear();
        InflateStream inflate(src, compressedLimit, queue);
        std::array<uint8_t, 32 * wds::Ki> chunk{};
        for (;;)
        {
            size_t got = 0;
            bool eof = false;
            if (!inflate.Read(chunk.data(), chunk.size(), got, eof)) return false;
            if (out.size() + got > maxOut) return false;
            const auto* bytes = reinterpret_cast<const std::byte*>(chunk.data());
            out.insert(out.end(), bytes, bytes + got);
            if (eof) return true;
        }
    }

    using Entry = FinderArchive::Entry;

    ULONGLONG MulDivU64(const ULONGLONG a, const ULONGLONG b, const ULONGLONG c) noexcept
    {
#ifdef _M_X64
        unsigned __int64 high = 0;
        const unsigned __int64 low = _umul128(a, b, &high);
        unsigned __int64 rem = 0;
        return _udiv128(high, low, c, &rem);
#else
        return static_cast<ULONGLONG>((static_cast<long double>(a) * static_cast<long double>(b)) /
            static_cast<long double>(c));
#endif
    }

    ULONGLONG ProratePhysicalSizes(const std::span<Entry> entries, const ULONGLONG targetPhysical,
        const bool useLogical) noexcept
    {
        ULONGLONG totalWeight = 0;
        for (const auto& e : entries)
        {
            if ((e.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            totalWeight += useLogical ? e.sizeLogical : e.sizePhysical;
        }
        if (totalWeight == 0)
        {
            for (auto& e : entries)
            {
                if ((e.attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) e.sizePhysical = 0;
            }
            return targetPhysical;
        }

        ULONGLONG assigned = 0;
        for (auto& e : entries)
        {
            if ((e.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            const ULONGLONG w = useLogical ? e.sizeLogical : e.sizePhysical;
            e.sizePhysical = MulDivU64(targetPhysical, w, totalWeight);
            assigned += e.sizePhysical;
        }

        ULONGLONG rem = targetPhysical > assigned ? targetPhysical - assigned : 0;
        for (auto& e : entries)
        {
            if (rem == 0) break;
            if ((e.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            const ULONGLONG w = useLogical ? e.sizeLogical : e.sizePhysical;
            if (w == 0) continue;
            ++e.sizePhysical;
            --rem;
        }
        return rem;
    }

    bool ParseArchiveAny(ByteReader& reader, std::wstring_view containerName, std::wstring_view prefix,
        int depth, std::vector<Entry>& out, bool& isSolidStream, BlockingQueue<CItem*>* queue);

    bool TryAppendNestedArchive(ByteReader& nestedReader, const std::wstring_view nestedName,
        const std::wstring_view nestedPrefix, const ULONGLONG outerCompressedSize, const int depth,
        std::vector<Entry>& out, BlockingQueue<CItem*>* queue)
    {
        std::vector<Entry> sub;
        bool subSolid = false;
        if (!ParseArchiveAny(nestedReader, nestedName, nestedPrefix, depth + 1, sub, subSolid, queue) || sub.empty())
        {
            return false;
        }

        ULONGLONG subPhysSum = 0;
        for (const auto& e : sub)
        {
            if ((e.attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) subPhysSum += e.sizePhysical;
        }
        if (subSolid || subPhysSum > outerCompressedSize)
        {
            ProratePhysicalSizes(sub, outerCompressedSize, subSolid);
        }
        out.insert(out.end(), std::make_move_iterator(sub.begin()), std::make_move_iterator(sub.end()));
        return true;
    }

    bool LocateZipCentralDirectory(ByteReader& reader, uint64_t& cdOffset, uint64_t& cdSize)
    {
        const ULONGLONG fileSize = reader.Size();
        if (fileSize < 22) return false;

        const size_t tailSize = static_cast<size_t>(std::min<ULONGLONG>(fileSize, 65536ull + 22ull));
        const ULONGLONG tailOffset = fileSize - tailSize;
        std::vector<uint8_t> tail(tailSize);
        if (!reader.Seek(tailOffset) || !reader.ReadExact(tail.data(), tailSize)) return false;

        size_t eocdInTail = std::string::npos;
        for (size_t i = tailSize - 22;; --i)
        {
            if (ReadLE<uint32_t>(tail.data() + i) == 0x06054b50u)
            {
                const uint16_t commentLen = ReadLE<uint16_t>(tail.data() + i + 20);
                if (i + 22 + commentLen == tailSize)
                {
                    eocdInTail = i;
                    break;
                }
            }
            if (i == 0) break;
        }
        if (eocdInTail == std::string::npos) return false;

        const uint8_t* eocd = tail.data() + eocdInTail;
        cdSize = ReadLE<uint32_t>(eocd + 12);
        cdOffset = ReadLE<uint32_t>(eocd + 16);
        const ULONGLONG eocdAbs = tailOffset + eocdInTail;

        if ((cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu || ReadLE<uint16_t>(eocd + 10) == 0xFFFFu) && eocdAbs >= 20)
        {
            uint8_t loc[20]{};
            if (reader.Seek(eocdAbs - 20) && reader.ReadExact(loc, sizeof(loc)) &&
                ReadLE<uint32_t>(loc) == 0x07064b50u)
            {
                const uint64_t z64Offset = ReadLE<uint64_t>(loc + 8);
                uint8_t z64[56]{};
                if (z64Offset + 56 <= eocdAbs && reader.Seek(z64Offset) && reader.ReadExact(z64, sizeof(z64)) &&
                    ReadLE<uint32_t>(z64) == 0x06064b50u)
                {
                    cdSize = ReadLE<uint64_t>(z64 + 40);
                    cdOffset = ReadLE<uint64_t>(z64 + 48);
                }
            }
        }

        return cdOffset <= fileSize && cdSize <= fileSize - cdOffset;
    }

    bool TryExpandNestedZipEntry(ByteReader& reader, const ULONGLONG fileSize, const uint64_t localOffset,
        const uint64_t compSize, const uint16_t method, const std::wstring_view normPath,
        const std::wstring_view fullRel, const int depth, std::vector<Entry>& out, BlockingQueue<CItem*>* queue)
    {
        uint8_t lfh[30]{};
        if (localOffset + 30 > fileSize || !reader.Seek(localOffset) ||
            !reader.ReadExact(lfh, sizeof(lfh)) || ReadLE<uint32_t>(lfh) != 0x04034b50u)
        {
            return false;
        }

        const ULONGLONG dataOffset = localOffset + 30 + ReadLE<uint16_t>(lfh + 26) + ReadLE<uint16_t>(lfh + 28);
        if (dataOffset > fileSize || compSize > fileSize - dataOffset) return false;

        if (method == 0)
        {
            ByteReader subReader = reader.SubReader(dataOffset, compSize);
            return TryAppendNestedArchive(subReader, normPath, fullRel, compSize, depth, out, queue);
        }

        if (!reader.Seek(dataOffset)) return false;
        std::vector<std::byte> inflated;
        if (!InflateToBuffer(reader, compSize, inflated, MaxNestedInflateBytes, queue)) return false;
        ByteReader subReader(inflated);
        return TryAppendNestedArchive(subReader, normPath, fullRel, compSize, depth, out, queue);
    }

    bool ParseZip(ByteReader& reader, const std::wstring_view prefix, const int depth,
        std::vector<Entry>& out, BlockingQueue<CItem*>* queue)
    {
        const ULONGLONG fileSize = reader.Size();
        uint64_t cdOffset = 0;
        uint64_t cdSize = 0;
        if (!LocateZipCentralDirectory(reader, cdOffset, cdSize)) return false;
        if (!reader.Seek(cdOffset)) return false;

        const ULONGLONG cdEnd = cdOffset + cdSize;
        while (reader.Tell() < cdEnd)
        {
            if (queue != nullptr && queue->IsPauseOrCancelRequested()) queue->WaitIfSuspended();

            uint8_t hdr[46]{};
            if (!reader.ReadExact(hdr, sizeof(hdr)) || ReadLE<uint32_t>(hdr) != 0x02014b50u) return false;

            const uint16_t flags = ReadLE<uint16_t>(hdr + 8);
            const uint16_t method = ReadLE<uint16_t>(hdr + 10);
            const uint16_t dosTime = ReadLE<uint16_t>(hdr + 12);
            const uint16_t dosDate = ReadLE<uint16_t>(hdr + 14);
            uint64_t compSize = ReadLE<uint32_t>(hdr + 20);
            uint64_t uncompSize = ReadLE<uint32_t>(hdr + 24);
            const uint16_t nameLen = ReadLE<uint16_t>(hdr + 28);
            const uint16_t extraLen = ReadLE<uint16_t>(hdr + 30);
            const uint16_t commentLen = ReadLE<uint16_t>(hdr + 32);
            const uint32_t extAttr = ReadLE<uint32_t>(hdr + 38);
            uint64_t localOffset = ReadLE<uint32_t>(hdr + 42);

            std::string rawName(nameLen, '\0');
            if (nameLen > 0 && !reader.ReadExact(rawName.data(), nameLen)) return false;

            std::vector<uint8_t> extra(extraLen);
            if (extraLen > 0 && !reader.ReadExact(extra.data(), extraLen)) return false;

            if (commentLen > 0 && !reader.Seek(reader.Tell() + commentLen)) return false;

            for (size_t p = 0; p + 4 <= extra.size();)
            {
                const uint16_t tag = ReadLE<uint16_t>(extra.data() + p);
                const uint16_t sz = ReadLE<uint16_t>(extra.data() + p + 2);
                p += 4;
                if (p + sz > extra.size()) break;
                if (tag == 0x0001)
                {
                    size_t ep = p;
                    if (uncompSize == 0xFFFFFFFFu && ep + 8 <= p + sz)
                    {
                        uncompSize = ReadLE<uint64_t>(extra.data() + ep);
                        ep += 8;
                    }
                    if (compSize == 0xFFFFFFFFu && ep + 8 <= p + sz)
                    {
                        compSize = ReadLE<uint64_t>(extra.data() + ep);
                        ep += 8;
                    }
                    if (localOffset == 0xFFFFFFFFu && ep + 8 <= p + sz)
                    {
                        localOffset = ReadLE<uint64_t>(extra.data() + ep);
                    }
                    break;
                }
                p += sz;
            }

            const std::wstring decoded = DecodeZipName(rawName, (flags & 0x0800u) != 0);
            bool isDir = (extAttr & FILE_ATTRIBUTE_DIRECTORY) != 0;
            std::wstring normPath;
            if (!NormalizeArchivePath(decoded, normPath, isDir)) continue;

            const FILETIME ft = DosTimeToFileTime(dosDate, dosTime);
            const std::wstring fullRel = JoinArchivePrefix(prefix, normPath);

            if (!isDir && depth < MaxNestDepth && (flags & 1u) == 0 && uncompSize <= MaxNestedInflateBytes &&
                FinderArchive::IsArchiveName(normPath) && (method == 0 || method == 8))
            {
                const ULONGLONG savedCdPos = reader.Tell();
                const bool expanded = TryExpandNestedZipEntry(reader, fileSize, localOffset,
                    compSize, method, normPath, fullRel, depth, out, queue);
                (void)reader.Seek(savedCdPos);
                if (expanded) continue;
            }

            Entry entry;
            entry.path = fullRel;
            entry.sizePhysical = isDir ? 0 : compSize;
            entry.sizeLogical = isDir ? 0 : uncompSize;
            entry.lastWrite = ft;
            entry.attributes = isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            out.push_back(std::move(entry));
        }
        return true;
    }

    class TarSource final
    {
    public:
        explicit TarSource(ByteReader& reader) noexcept : m_reader(&reader) {}
        explicit TarSource(InflateStream& inflate) noexcept : m_inflate(&inflate) {}

        bool ReadExact(void* dst, const size_t n) noexcept
        {
            if (m_reader != nullptr) return m_reader->ReadExact(dst, n);
            auto* out = static_cast<uint8_t*>(dst);
            size_t total = 0;
            while (total < n)
            {
                size_t got = 0;
                bool eof = false;
                if (!m_inflate->Read(out + total, n - total, got, eof)) return false;
                total += got;
                if (eof) return total == n;
            }
            return true;
        }

        bool Skip(const ULONGLONG bytes) noexcept
        {
            if (bytes == 0) return true;
            if (m_reader != nullptr) return m_reader->Seek(m_reader->Tell() + bytes);
            ULONGLONG skipped = 0;
            return m_inflate->Skip(bytes, skipped) && skipped == bytes;
        }

    private:
        ByteReader* m_reader = nullptr;
        InflateStream* m_inflate = nullptr;
    };

    bool ParseTarNumber(const uint8_t* p, const size_t len, ULONGLONG& out) noexcept
    {
        if (len > 0 && (p[0] & 0x80u) != 0)
        {
            if ((p[0] & 0x40u) != 0) return false;
            ULONGLONG val = p[0] & 0x3Fu;
            for (size_t i = 1; i < len; ++i) val = (val << 8) | p[i];
            out = val;
            return true;
        }

        size_t i = 0;
        while (i < len && (p[i] == ' ' || p[i] == '\0')) ++i;
        if (i == len) { out = 0; return true; }

        ULONGLONG val = 0;
        for (; i < len && p[i] != '\0' && p[i] != ' '; ++i)
        {
            if (p[i] < '0' || p[i] > '7') return false;
            val = (val << 3) | static_cast<ULONGLONG>(p[i] - '0');
        }
        out = val;
        return true;
    }

    bool VerifyTarChecksum(const uint8_t* blk) noexcept
    {
        ULONGLONG expected = 0;
        if (!ParseTarNumber(blk + 148, 8, expected)) return false;

        ULONGLONG unsignedSum = 0;
        LONGLONG signedSum = 0;
        for (size_t i = 0; i < 512; ++i)
        {
            const uint8_t b = (i >= 148 && i < 156) ? static_cast<uint8_t>(' ') : blk[i];
            unsignedSum += b;
            signedSum += static_cast<int8_t>(b);
        }
        return expected == unsignedSum || static_cast<LONGLONG>(expected) == signedSum;
    }

    void ParsePaxRecords(const std::string_view data, std::string& pathOut, std::optional<ULONGLONG>& sizeOut)
    {
        size_t pos = 0;
        while (pos < data.size())
        {
            const size_t space = data.find(' ', pos);
            if (space == std::string_view::npos) break;
            size_t recLen = 0;
            if (const auto [ptr, ec] = std::from_chars(data.data() + pos, data.data() + space, recLen);
                ec != std::errc{} || recLen == 0 || pos + recLen > data.size()) break;

            const std::string_view rec = data.substr(space + 1, pos + recLen - space - 1);
            const size_t eq = rec.find('=');
            if (eq != std::string_view::npos)
            {
                const std::string_view key = rec.substr(0, eq);
                std::string_view val = rec.substr(eq + 1);
                if (val.ends_with('\n')) val.remove_suffix(1);
                if (key == "path") pathOut.assign(val);
                else if (key == "size")
                {
                    ULONGLONG sz = 0;
                    if (const auto [p2, ec2] = std::from_chars(val.data(), val.data() + val.size(), sz);
                        ec2 == std::errc{} && p2 == val.data() + val.size())
                    {
                        sizeOut = sz;
                    }
                }
            }
            pos += recLen;
        }
    }

    bool ParseTar(TarSource& src, const std::wstring_view prefix, const int depth,
        std::vector<Entry>& out, BlockingQueue<CItem*>* queue)
    {
        std::string gnuLongName;
        std::string paxPath;
        std::optional<ULONGLONG> paxSize;
        std::optional<ULONGLONG> globalPaxSize;
        bool sawAnyHeader = false;
        int zeroBlocks = 0;

        for (;;)
        {
            if (queue != nullptr && queue->IsPauseOrCancelRequested()) queue->WaitIfSuspended();

            uint8_t blk[512]{};
            if (!src.ReadExact(blk, sizeof(blk))) break;

            bool allZero = true;
            for (const uint8_t b : blk)
            {
                if (b != 0) { allZero = false; break; }
            }
            if (allZero)
            {
                if (++zeroBlocks >= 2) break;
                continue;
            }
            zeroBlocks = 0;

            if (!VerifyTarChecksum(blk)) return sawAnyHeader;
            sawAnyHeader = true;

            ULONGLONG size = 0;
            ULONGLONG mtime = 0;
            if (!ParseTarNumber(blk + 124, 12, size) || !ParseTarNumber(blk + 136, 12, mtime)) return false;

            const char type = static_cast<char>(blk[156]);
            const ULONGLONG alignedSize = ((size + 511ull) / 512ull) * 512ull;

            if (type == 'L' || type == 'x' || type == 'g')
            {
                if (size > 16ull * wds::Mi) return false;
                std::string meta(static_cast<size_t>(size), '\0');
                if (size > 0 && !src.ReadExact(meta.data(), static_cast<size_t>(size))) return false;
                if (!src.Skip(alignedSize - size)) return false;

                if (type == 'L')
                {
                    while (!meta.empty() && meta.back() == '\0') meta.pop_back();
                    gnuLongName = std::move(meta);
                }
                else if (type == 'x')
                {
                    ParsePaxRecords(meta, paxPath, paxSize);
                }
                else
                {
                    std::string dummy;
                    ParsePaxRecords(meta, dummy, globalPaxSize);
                }
                continue;
            }

            if (type == 'K')
            {
                if (!src.Skip(alignedSize)) return false;
                continue;
            }

            std::string rawName;
            if (!paxPath.empty()) rawName = std::move(paxPath);
            else if (!gnuLongName.empty()) rawName = std::move(gnuLongName);
            else
            {
                const char* pfx = reinterpret_cast<const char*>(blk + 345);
                const size_t pfxLen = strnlen(pfx, 155);
                const char* nm = reinterpret_cast<const char*>(blk);
                const size_t nmLen = strnlen(nm, 100);
                if (pfxLen > 0)
                {
                    rawName.append(pfx, pfxLen);
                    rawName.push_back('/');
                }
                rawName.append(nm, nmLen);
            }
            paxPath.clear();
            gnuLongName.clear();

            if (paxSize.has_value()) size = *paxSize;
            else if (globalPaxSize.has_value() && size == 0) size = *globalPaxSize;
            paxSize.reset();

            const bool isEntry = type == '0' || type == '\0' || type == '5';
            if (!isEntry)
            {
                if (!src.Skip(alignedSize)) return false;
                continue;
            }

            std::wstring decoded = MultiByteToWide(rawName, CP_UTF8);
            if (decoded.empty()) decoded = MultiByteToWide(rawName, CP_ACP);

            bool isDir = type == '5';
            std::wstring normPath;
            if (!NormalizeArchivePath(decoded, normPath, isDir))
            {
                if (!src.Skip(alignedSize)) return false;
                continue;
            }

            const std::wstring fullRel = JoinArchivePrefix(prefix, normPath);
            const FILETIME ft = UnixTimeToFileTime(mtime);

            if (!isDir && depth < MaxNestDepth && size <= MaxNestedInflateBytes &&
                FinderArchive::IsArchiveName(normPath))
            {
                std::vector<std::byte> payload(static_cast<size_t>(size));
                if ((size == 0 || src.ReadExact(payload.data(), static_cast<size_t>(size))) &&
                    src.Skip(alignedSize - size))
                {
                    ByteReader subReader(payload);
                    if (TryAppendNestedArchive(subReader, normPath, fullRel, size, depth, out, queue))
                    {
                        continue;
                    }
                    Entry entry;
                    entry.path = fullRel;
                    entry.sizePhysical = size;
                    entry.sizeLogical = size;
                    entry.lastWrite = ft;
                    out.push_back(std::move(entry));
                    continue;
                }
                return false;
            }

            if (!src.Skip(alignedSize)) return false;

            Entry entry;
            entry.path = fullRel;
            entry.sizePhysical = isDir ? 0 : size;
            entry.sizeLogical = isDir ? 0 : size;
            entry.lastWrite = ft;
            entry.attributes = isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            out.push_back(std::move(entry));
        }
        return sawAnyHeader;
    }

    bool ReadCString(ByteReader& reader, std::string& out, const size_t maxLen = 4096) noexcept
    {
        out.clear();
        for (size_t i = 0; i < maxLen; ++i)
        {
            uint8_t b = 0;
            if (!reader.ReadByte(b)) return false;
            if (b == 0) return true;
            out.push_back(static_cast<char>(b));
        }
        return false;
    }

    bool ReadGzipHeader(ByteReader& reader, FILETIME* mtimeOut = nullptr, std::wstring* nameOut = nullptr)
    {
        uint8_t hdr[10]{};
        if (!reader.ReadExact(hdr, sizeof(hdr)) || hdr[0] != 0x1Fu || hdr[1] != 0x8Bu || hdr[2] != 8u) return false;

        const uint8_t flg = hdr[3];
        if (mtimeOut != nullptr) *mtimeOut = UnixTimeToFileTime(ReadLE<uint32_t>(hdr + 4));

        if ((flg & 0x04u) != 0)
        {
            uint8_t xlenBuf[2]{};
            if (!reader.ReadExact(xlenBuf, 2) || !reader.Seek(reader.Tell() + ReadLE<uint16_t>(xlenBuf))) return false;
        }
        if ((flg & 0x08u) != 0)
        {
            std::string fname;
            if (!ReadCString(reader, fname)) return false;
            if (nameOut != nullptr && !fname.empty())
            {
                *nameOut = MultiByteToWide(fname, CP_UTF8);
                if (nameOut->empty()) *nameOut = MultiByteToWide(fname, CP_ACP);
            }
        }
        if ((flg & 0x10u) != 0)
        {
            std::string comment;
            if (!ReadCString(reader, comment, 65536)) return false;
        }
        if ((flg & 0x02u) != 0 && !reader.Seek(reader.Tell() + 2)) return false;
        return true;
    }

    bool ParseGzip(ByteReader& reader, const std::wstring_view containerName, const std::wstring_view prefix,
        const int depth, std::vector<Entry>& out, bool& isSolidStream, BlockingQueue<CItem*>* queue)
    {
        std::wstring innerName;
        std::wstring normInner;
        FILETIME mtime{};
        ULONGLONG totalUncompressed = 0;
        bool parsedMember = false;

        while (reader.Tell() < reader.Size())
        {
            if (reader.Size() - reader.Tell() < 10) return parsedMember;
            if (!ReadGzipHeader(reader, !parsedMember ? &mtime : nullptr, !parsedMember ? &innerName : nullptr))
            {
                return false;
            }

            if (!parsedMember && (FinderArchive::IsTarGzName(containerName) || EndsWithIgnoreCase(innerName, L".tar")))
            {
                InflateStream inflate(reader, UINT64_MAX, queue);
                TarSource tarSrc(inflate);
                isSolidStream = true;
                return ParseTar(tarSrc, prefix, depth, out, queue);
            }

            if (!parsedMember)
            {
                if (innerName.empty())
                {
                    innerName = EndsWithIgnoreCase(containerName, L".gz") ?
                        std::wstring(containerName.substr(0, containerName.size() - 3)) : L"data";
                }
                bool isDir = false;
                if (!NormalizeArchivePath(innerName, normInner, isDir) || isDir) normInner = L"data";
            }

            if (!parsedMember && depth < MaxNestDepth && FinderArchive::IsArchiveName(normInner))
            {
                const ULONGLONG streamStart = reader.Tell();
                std::vector<std::byte> inflated;
                if (InflateToBuffer(reader, UINT64_MAX, inflated, MaxNestedInflateBytes, queue))
                {
                    ByteReader subReader(inflated);
                    const std::wstring fullRel = JoinArchivePrefix(prefix, normInner);
                    if (TryAppendNestedArchive(subReader, normInner, fullRel, reader.Size(), depth, out, queue))
                    {
                        return true;
                    }
                }
                if (!reader.Seek(streamStart)) return false;
            }

            const ULONGLONG streamStart = reader.Tell();
            InflateStream inflate(reader, UINT64_MAX, queue);
            std::array<uint8_t, 32 * wds::Ki> buf{};
            for (;;)
            {
                size_t got = 0;
                bool eof = false;
                if (!inflate.Read(buf.data(), buf.size(), got, eof)) return false;
                totalUncompressed += got;
                if (eof) break;
            }
            parsedMember = true;

            const ULONGLONG trailerPos = streamStart + inflate.ConsumedInputBytes() + 8ull;
            if (trailerPos > reader.Size() || !reader.Seek(trailerPos)) break;
        }

        if (!parsedMember) return false;

        Entry entry;
        entry.path = JoinArchivePrefix(prefix, normInner);
        entry.sizePhysical = reader.Size();
        entry.sizeLogical = totalUncompressed;
        entry.lastWrite = mtime;
        out.push_back(std::move(entry));
        return true;
    }

    bool ParseArchiveAny(ByteReader& reader, const std::wstring_view containerName, const std::wstring_view prefix,
        const int depth, std::vector<Entry>& out, bool& isSolidStream, BlockingQueue<CItem*>* queue)
    {
        isSolidStream = false;
        if (EndsWithIgnoreCase(containerName, L".zip"))
        {
            return ParseZip(reader, prefix, depth, out, queue);
        }
        if (EndsWithIgnoreCase(containerName, L".gz") || EndsWithIgnoreCase(containerName, L".tgz"))
        {
            return ParseGzip(reader, containerName, prefix, depth, out, isSolidStream, queue);
        }
        if (EndsWithIgnoreCase(containerName, L".tar"))
        {
            TarSource tarSrc(reader);
            return ParseTar(tarSrc, prefix, depth, out, queue);
        }
        return false;
    }

    ULONGLONG QueryDiskPhysicalSize(const std::wstring& longPath, const HANDLE handle) noexcept
    {
        DWORD high = 0;
        const DWORD low = GetCompressedFileSizeW(longPath.c_str(), &high);
        if (low != INVALID_FILE_SIZE || GetLastError() == NO_ERROR)
        {
            return (static_cast<ULONGLONG>(high) << 32) | low;
        }
        LARGE_INTEGER logical{};
        return GetFileSizeEx(handle, &logical) ? static_cast<ULONGLONG>(logical.QuadPart) : 0;
    }
}

bool FinderArchive::IsArchiveName(const std::wstring_view name) noexcept
{
    return EndsWithIgnoreCase(name, L".zip") ||
        EndsWithIgnoreCase(name, L".tar") ||
        EndsWithIgnoreCase(name, L".gz") ||
        EndsWithIgnoreCase(name, L".tgz");
}

bool FinderArchive::IsTarGzName(const std::wstring_view name) noexcept
{
    return EndsWithIgnoreCase(name, L".tar.gz") || EndsWithIgnoreCase(name, L".tgz");
}

bool FinderArchive::IsArchivePath(const std::wstring_view path) noexcept
{
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring_view name = slash == std::wstring_view::npos ? path : path.substr(slash + 1);
    return IsArchiveName(name);
}

bool FinderArchive::IsArchiveFile(const std::wstring_view path) noexcept
{
    if (!IsArchivePath(path)) return false;
    const DWORD attrs = GetFileAttributesW(Finder::MakeLongPathCompatible(std::wstring(path)).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool FinderArchive::IsValidArchive(const std::wstring_view path) noexcept
{
    if (!IsArchivePath(path)) return false;
    const std::wstring longPath = Finder::MakeLongPathCompatible(std::wstring(path));
    const SmartPointer handle(CloseHandle, CreateFileW(longPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (handle == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(handle, &fileSize) || fileSize.QuadPart <= 0) return false;
    const ULONGLONG totalSize = static_cast<ULONGLONG>(fileSize.QuadPart);
    ByteReader reader(handle, 0, totalSize);

    if (EndsWithIgnoreCase(path, L".zip"))
    {
        uint64_t cdOffset = 0;
        uint64_t cdSize = 0;
        if (!LocateZipCentralDirectory(reader, cdOffset, cdSize)) return false;
        if (cdSize == 0) return true;
        uint8_t sig[4]{};
        return cdOffset + sizeof(sig) <= totalSize && reader.Seek(cdOffset) &&
            reader.ReadExact(sig, sizeof(sig)) && ReadLE<uint32_t>(sig) == 0x02014b50u;
    }

    if (EndsWithIgnoreCase(path, L".tar"))
    {
        uint8_t blk[512]{};
        return totalSize >= sizeof(blk) && reader.ReadExact(blk, sizeof(blk)) && VerifyTarChecksum(blk);
    }

    if (EndsWithIgnoreCase(path, L".gz") || EndsWithIgnoreCase(path, L".tgz"))
    {
        if (!ReadGzipHeader(reader)) return false;

        uint8_t blockByte = 0;
        if (!reader.ReadByte(blockByte)) return false;
        const uint8_t btype = (blockByte >> 1) & 3u;
        if (btype == 3u) return false;
        if (btype == 0u)
        {
            uint8_t lenBytes[4]{};
            if (!reader.ReadExact(lenBytes, sizeof(lenBytes))) return false;
            return static_cast<uint16_t>(ReadLE<uint16_t>(lenBytes) ^ 0xFFFFu) == ReadLE<uint16_t>(lenBytes + 2);
        }
        return true;
    }

    return false;
}

bool FinderArchive::FindFile(const CItem* item)
{
    m_entries.clear();
    m_index = 0;
    m_entryName = {};
    m_overheadPhysical = 0;
    m_result = { ScanOutcome::Complete, {} };

    if (item == nullptr) return false;
    m_containerPath = item->GetPath();
    const std::wstring longPath = Finder::MakeLongPathCompatible(m_containerPath);

    const SmartPointer handle(CloseHandle, CreateFileW(longPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (handle == INVALID_HANDLE_VALUE)
    {
        m_result = { ScanOutcome::EnumerationError, TranslateError(GetLastError()) };
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(handle, &fileSize))
    {
        m_result = { ScanOutcome::EnumerationError, TranslateError(GetLastError()) };
        return false;
    }

    const ULONGLONG diskPhysical = QueryDiskPhysicalSize(longPath, handle);
    ByteReader reader(handle, 0, static_cast<ULONGLONG>(fileSize.QuadPart));

    bool isSolidStream = false;
    if (!ParseArchiveAny(reader, item->GetNameView(), {}, 0, m_entries, isSolidStream, m_queue))
    {
        m_entries.clear();
        m_result = { ScanOutcome::EnumerationError, TranslateError(ERROR_BAD_FORMAT) };
        m_overheadPhysical = diskPhysical;
        return false;
    }

    if (isSolidStream)
    {
        m_overheadPhysical = ProratePhysicalSizes(m_entries, diskPhysical, true);
    }
    else
    {
        ULONGLONG sumPhysical = 0;
        for (const auto& e : m_entries)
        {
            if ((e.attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) sumPhysical += e.sizePhysical;
        }
        if (sumPhysical <= diskPhysical)
        {
            m_overheadPhysical = diskPhysical - sumPhysical;
        }
        else
        {
            (void)ProratePhysicalSizes(m_entries, diskPhysical, false);
            m_overheadPhysical = 0;
        }
    }

    return !m_entries.empty();
}

bool FinderArchive::FindNext()
{
    return ++m_index < m_entries.size();
}

std::wstring FinderArchive::GetFilePath() const
{
    std::wstring full = m_containerPath;
    if (!full.ends_with(L'\\')) full.push_back(L'\\');
    for (const WCHAR ch : m_entries[m_index].path)
    {
        full.push_back(ch == L'/' ? L'\\' : ch);
    }
    return full;
}
