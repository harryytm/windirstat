// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "FinderArchive.h"
#include "InflateStream.h"
#include <charconv>

namespace
{
    constexpr size_t MaxArchiveEntries = 1'000'000;
    constexpr ULONGLONG MaxNestedInflateBytes = 64ull * wds::Mi;
    constexpr ULONGLONG MaxGzipInflateBytes = 64ull * wds::Gi;
    constexpr ULONGLONG MaxTarMetaBytes = 1ull * wds::Mi;
    constexpr size_t ReadBufferSize = 64 * wds::Ki;

    namespace ZipSpec
    {
        constexpr uint32_t SigLocalFile = 0x04034B50u;
        constexpr uint32_t SigCentralDir = 0x02014B50u;
        constexpr uint32_t SigEocd = 0x06054B50u;
        constexpr uint32_t SigZip64Eocd = 0x06064B50u;
        constexpr uint32_t SigZip64Loc = 0x07064B50u;
        constexpr uint16_t FlagEncrypted = 0x0001u;
        constexpr uint16_t FlagUtf8 = 0x0800u;
        constexpr uint16_t MethodStore = 0u;
        constexpr uint16_t MethodDeflate = 8u;
        constexpr uint16_t ExtraTagZip64 = 0x0001u;
        constexpr uint32_t Zip64Sentinel32 = 0xFFFFFFFFu;
        constexpr uint16_t Zip64Sentinel16 = 0xFFFFu;

        constexpr size_t EocdSize = 22;
        constexpr size_t Zip64LocSize = 20;
        constexpr size_t Zip64EocdSize = 56;
        constexpr size_t LocalHeaderSize = 30;
        constexpr size_t CentralDirHeaderSize = 46;
    }

    namespace TarSpec
    {
        constexpr size_t BlockSize = 512;
        constexpr size_t ChecksumOffset = 148;
        constexpr size_t ChecksumLen = 8;
        constexpr char TypeRegular = '0';
        constexpr char TypeRegularOld = '\0';
        constexpr char TypeDirectory = '5';
        constexpr char TypeGnuLongName = 'L';
        constexpr char TypeGnuLongLink = 'K';
        constexpr char TypePaxHeader = 'x';
        constexpr char TypePaxGlobal = 'g';
    }

    namespace GzipSpec
    {
        constexpr size_t HeaderSize = 10;
        constexpr size_t TrailerSize = 8;
        constexpr uint8_t Magic0 = 0x1Fu;
        constexpr uint8_t Magic1 = 0x8Bu;
        constexpr uint8_t MethodDeflate = 8u;
        constexpr uint8_t FlagHeaderCrc = 0x02u;
        constexpr uint8_t FlagExtra = 0x04u;
        constexpr uint8_t FlagName = 0x08u;
        constexpr uint8_t FlagComment = 0x10u;
    }

    namespace CabSpec
    {
        constexpr uint32_t Signature = 0x4643534Du; // "MSCF"
        constexpr uint8_t VersionMajor = 1;
        constexpr uint8_t VersionMinor = 3;
        constexpr size_t HeaderSize = 36;
        constexpr size_t FolderSize = 8;
        constexpr size_t FileSize = 16;
        constexpr uint16_t FlagPrevCabinet = 0x0001u;
        constexpr uint16_t FlagNextCabinet = 0x0002u;
        constexpr uint16_t FlagReservePresent = 0x0004u;
        constexpr uint16_t AttrNameIsUtf8 = 0x0080u;
        constexpr uint16_t MaxReserveHeader = 60000u;
        constexpr uint16_t MaxCompressionType = 3u; // None, MSZIP, Quantum, LZX
        constexpr size_t MaxNameBytes = 4096;
    }

    enum class SizeWeight : uint8_t { Logical, Physical };

    enum class ArchiveKind : uint8_t { None, Zip, Tar, Gzip, TarGz, Cab };

    bool EndsWithIgnoreCase(const std::wstring_view s, const std::wstring_view suffix) noexcept
    {
        return s.size() > suffix.size() &&
            _wcsnicmp(s.data() + s.size() - suffix.size(), suffix.data(), suffix.size()) == 0;
    }

    ArchiveKind DetectArchiveKind(const std::wstring_view name) noexcept
    {
        if (EndsWithIgnoreCase(name, L".zip")) return ArchiveKind::Zip;
        if (EndsWithIgnoreCase(name, L".tar")) return ArchiveKind::Tar;
        if (EndsWithIgnoreCase(name, L".tar.gz") || EndsWithIgnoreCase(name, L".tgz")) return ArchiveKind::TarGz;
        if (EndsWithIgnoreCase(name, L".gz")) return ArchiveKind::Gzip;
        if (EndsWithIgnoreCase(name, L".cab")) return ArchiveKind::Cab;
        return ArchiveKind::None;
    }

    std::wstring_view ExtractFileName(const std::wstring_view path) noexcept
    {
        const size_t slash = path.find_last_of(L"\\/");
        return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
    }

    template <typename T>
    T ReadLE(const uint8_t* p) noexcept
    {
        T v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }

    // Shift Unix epoch (1970) to Windows FILETIME epoch (1601) and clamp overflow/zero.
    FILETIME UnixTimeToFileTime(const uint64_t unixSeconds) noexcept
    {
        if (unixSeconds == 0 || unixSeconds > 0x0000000F00000000ull) return {};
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
        const DWORD flags = codePage == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int len = MultiByteToWideChar(codePage, flags, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (len <= 0) return {};
        std::wstring result;
        result.resize_and_overwrite(static_cast<size_t>(len), [&](WCHAR* buf, const size_t n) noexcept
        {
            return static_cast<size_t>(MultiByteToWideChar(codePage, flags, bytes.data(), static_cast<int>(bytes.size()), buf, static_cast<int>(n)));
        });
        return result;
    }

    std::wstring DecodeUtf8OrAcp(const std::string_view raw)
    {
        if (auto decoded = MultiByteToWide(raw, CP_UTF8); !decoded.empty()) return decoded;
        return MultiByteToWide(raw, CP_ACP);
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

    // Normalize separators to '/' and reject embedded NULs or '..' traversal segments.
    bool NormalizeArchivePath(const std::wstring_view raw, std::wstring& outPath, bool& isDir)
    {
        outPath.clear();
        if (raw.empty() || raw.contains(L'\0')) return false;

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
        ByteReader(const HANDLE handle, const ULONGLONG baseOffset, const ULONGLONG size,
            BlockingQueue<CItem*>* queue = nullptr)
            : m_handle(handle), m_baseOffset(baseOffset), m_size(size),
              m_buffer(static_cast<size_t>(std::min<ULONGLONG>(ReadBufferSize, std::max<ULONGLONG>(size, 1)))),
              m_queue(queue)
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
            return ByteReader(m_handle, m_baseOffset + offset, clamped, m_queue);
        }

        size_t ReadSome(void* dst, const size_t n)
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

        bool ReadExact(void* dst, const size_t n)
        {
            return ReadSome(dst, n) == n;
        }

        bool ReadByte(uint8_t& out)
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

        // Return a zero-copy slice from the active memory span or 64 KiB file buffer.
        std::span<const uint8_t> ReadChunk(const size_t maxBytes)
        {
            if (maxBytes == 0 || m_pos >= m_size) return {};
            const size_t toRead = static_cast<size_t>(std::min<ULONGLONG>(maxBytes, m_size - m_pos));
            if (m_isMemory)
            {
                const auto* ptr = reinterpret_cast<const uint8_t*>(m_mem.data() + m_pos);
                m_pos += toRead;
                return { ptr, toRead };
            }
            if (m_pos < m_bufStart || m_pos >= m_bufStart + m_bufLen)
            {
                if (!Refill()) return {};
            }
            const size_t offsetInBuf = static_cast<size_t>(m_pos - m_bufStart);
            const size_t chunk = std::min(m_bufLen - offsetInBuf, toRead);
            m_pos += chunk;
            return { m_buffer.data() + offsetInBuf, chunk };
        }

    private:
        bool Refill()
        {
            if (m_queue != nullptr && m_queue->IsPauseOrCancelRequested()) m_queue->WaitIfSuspended();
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
        BlockingQueue<CItem*>* m_queue = nullptr;
    };

    InflateSource MakeInflateSource(ByteReader& reader) noexcept
    {
        return { &reader, [](void* ctx, const size_t maxBytes) { return static_cast<ByteReader*>(ctx)->ReadChunk(maxBytes); } };
    }

    InflateCancel MakeInflateCancel(BlockingQueue<CItem*>* queue) noexcept
    {
        if (queue == nullptr) return {};
        return { queue, [](void* ctx)
        {
            auto* q = static_cast<BlockingQueue<CItem*>*>(ctx);
            if (q->IsPauseOrCancelRequested()) q->WaitIfSuspended();
        } };
    }

    using Entry = FinderArchive::Entry;

    struct ParseContext
    {
        std::vector<Entry>& out;
        BlockingQueue<CItem*>* queue = nullptr;
        size_t& totalEntries;
        ULONGLONG& nestedInflateBytesUsed;
        int depth = 0;
        int maxNestDepth = 0;
        std::wstring_view prefix;

        void CheckPauseOrCancel() const
        {
            if (queue != nullptr && queue->IsPauseOrCancelRequested()) queue->WaitIfSuspended();
        }
        bool CanRecurse() const noexcept { return depth < maxNestDepth; }
        ULONGLONG RemainingNestedBudget() const noexcept
        {
            return nestedInflateBytesUsed < MaxNestedInflateBytes
                ? MaxNestedInflateBytes - nestedInflateBytesUsed : 0;
        }
        bool TryReserveEntry() noexcept
        {
            if (totalEntries >= MaxArchiveEntries) return false;
            ++totalEntries;
            return true;
        }
    };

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
        const SizeWeight weight) noexcept
    {
        const bool useLogical = weight == SizeWeight::Logical;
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

    // Conserve on-disk size: solid streams prorate by logical size, residual container bytes
    // become overhead, and NTFS-compressed containers scale child physical sizes down.
    ULONGLONG ReconcilePhysicalSizes(const std::span<Entry> entries, const ULONGLONG targetPhysical,
        const bool isSolid) noexcept
    {
        if (isSolid) return ProratePhysicalSizes(entries, targetPhysical, SizeWeight::Logical);

        ULONGLONG sumPhysical = 0;
        for (const auto& e : entries)
        {
            if ((e.attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) sumPhysical += e.sizePhysical;
        }
        if (sumPhysical <= targetPhysical) return targetPhysical - sumPhysical;

        (void)ProratePhysicalSizes(entries, targetPhysical, SizeWeight::Physical);
        return 0;
    }

    bool ParseArchiveAny(ByteReader& reader, std::wstring_view containerName, ParseContext& ctx, bool& isSolidStream);

    bool TryAppendNestedArchive(ByteReader& nestedReader, const std::wstring_view nestedName,
        const std::wstring_view nestedPrefix, const ULONGLONG outerCompressedSize, ParseContext& ctx)
    {
        std::vector<Entry> sub;
        const size_t savedTotal = ctx.totalEntries;
        ParseContext childCtx{ sub, ctx.queue, ctx.totalEntries, ctx.nestedInflateBytesUsed,
            ctx.depth + 1, ctx.maxNestDepth, nestedPrefix };
        bool subSolid = false;
        if (!ParseArchiveAny(nestedReader, nestedName, childCtx, subSolid) || sub.empty())
        {
            ctx.totalEntries = savedTotal;
            return false;
        }

        (void)ReconcilePhysicalSizes(sub, outerCompressedSize, subSolid);
        ctx.out.insert(ctx.out.end(), std::make_move_iterator(sub.begin()), std::make_move_iterator(sub.end()));
        return true;
    }

    // Probe the trailing 22-byte commentless EOCD first before reading up to a 64 KiB tail.
    bool LocateZipCentralDirectory(ByteReader& reader, uint64_t& cdOffset, uint64_t& cdSize)
    {
        const ULONGLONG fileSize = reader.Size();
        if (fileSize < ZipSpec::EocdSize) return false;

        uint8_t fastEocd[ZipSpec::EocdSize]{};
        ULONGLONG eocdAbs = fileSize - ZipSpec::EocdSize;
        uint8_t eocdBuf[ZipSpec::EocdSize]{};
        bool foundFast = reader.Seek(eocdAbs) && reader.ReadExact(fastEocd, sizeof(fastEocd)) &&
            ReadLE<uint32_t>(fastEocd) == ZipSpec::SigEocd &&
            ReadLE<uint16_t>(fastEocd + 20) == 0;

        if (foundFast)
        {
            std::memcpy(eocdBuf, fastEocd, sizeof(eocdBuf));
        }
        else
        {
            const size_t tailSize = static_cast<size_t>(std::min<ULONGLONG>(fileSize, 65536ull + ZipSpec::EocdSize));
            const ULONGLONG tailOffset = fileSize - tailSize;
            std::vector<uint8_t> tail(tailSize);
            if (!reader.Seek(tailOffset) || !reader.ReadExact(tail.data(), tailSize)) return false;

            size_t eocdInTail = std::string::npos;
            for (size_t i = tailSize - ZipSpec::EocdSize;; --i)
            {
                if (ReadLE<uint32_t>(tail.data() + i) == ZipSpec::SigEocd)
                {
                    const uint16_t commentLen = ReadLE<uint16_t>(tail.data() + i + 20);
                    if (i + ZipSpec::EocdSize + commentLen == tailSize)
                    {
                        eocdInTail = i;
                        break;
                    }
                }
                if (i == 0) break;
            }
            if (eocdInTail == std::string::npos) return false;

            eocdAbs = tailOffset + eocdInTail;
            std::memcpy(eocdBuf, tail.data() + eocdInTail, sizeof(eocdBuf));
        }

        cdSize = ReadLE<uint32_t>(eocdBuf + 12);
        cdOffset = ReadLE<uint32_t>(eocdBuf + 16);

        if ((cdSize == ZipSpec::Zip64Sentinel32 || cdOffset == ZipSpec::Zip64Sentinel32 ||
            ReadLE<uint16_t>(eocdBuf + 10) == ZipSpec::Zip64Sentinel16) &&
            eocdAbs >= ZipSpec::Zip64LocSize)
        {
            uint8_t loc[ZipSpec::Zip64LocSize]{};
            if (reader.Seek(eocdAbs - ZipSpec::Zip64LocSize) && reader.ReadExact(loc, sizeof(loc)) &&
                ReadLE<uint32_t>(loc) == ZipSpec::SigZip64Loc)
            {
                const uint64_t z64Offset = ReadLE<uint64_t>(loc + 8);
                uint8_t z64[ZipSpec::Zip64EocdSize]{};
                if (eocdAbs >= ZipSpec::Zip64EocdSize && z64Offset <= eocdAbs - ZipSpec::Zip64EocdSize &&
                    reader.Seek(z64Offset) && reader.ReadExact(z64, sizeof(z64)) &&
                    ReadLE<uint32_t>(z64) == ZipSpec::SigZip64Eocd)
                {
                    cdSize = ReadLE<uint64_t>(z64 + 40);
                    cdOffset = ReadLE<uint64_t>(z64 + 48);
                }
            }
        }

        return cdOffset <= fileSize && cdSize <= fileSize - cdOffset;
    }

    void ApplyZip64Extra(const std::span<const uint8_t> extra, uint64_t& uncompSize,
        uint64_t& compSize, uint64_t& localOffset) noexcept
    {
        for (size_t p = 0; p + 4 <= extra.size();)
        {
            const uint16_t tag = ReadLE<uint16_t>(extra.data() + p);
            const uint16_t sz = ReadLE<uint16_t>(extra.data() + p + 2);
            p += 4;
            if (sz > extra.size() - p) break;
            if (tag == ZipSpec::ExtraTagZip64)
            {
                size_t ep = p;
                const size_t end = p + sz;
                if (uncompSize == ZipSpec::Zip64Sentinel32 && ep + 8 <= end)
                {
                    uncompSize = ReadLE<uint64_t>(extra.data() + ep);
                    ep += 8;
                }
                if (compSize == ZipSpec::Zip64Sentinel32 && ep + 8 <= end)
                {
                    compSize = ReadLE<uint64_t>(extra.data() + ep);
                    ep += 8;
                }
                if (localOffset == ZipSpec::Zip64Sentinel32 && ep + 8 <= end)
                {
                    localOffset = ReadLE<uint64_t>(extra.data() + ep);
                }
                break;
            }
            p += sz;
        }
    }

    bool TryExpandNestedZipEntry(ByteReader& reader, const ULONGLONG fileSize, const uint64_t localOffset,
        const uint64_t compSize, const uint16_t method, const std::wstring_view normPath,
        const std::wstring_view fullRel, ParseContext& ctx)
    {
        uint8_t lfh[ZipSpec::LocalHeaderSize]{};
        if (fileSize < ZipSpec::LocalHeaderSize || localOffset > fileSize - ZipSpec::LocalHeaderSize ||
            !reader.Seek(localOffset) || !reader.ReadExact(lfh, sizeof(lfh)) ||
            ReadLE<uint32_t>(lfh) != ZipSpec::SigLocalFile)
        {
            return false;
        }

        const ULONGLONG headerSpan = ZipSpec::LocalHeaderSize +
            ReadLE<uint16_t>(lfh + 26) + ReadLE<uint16_t>(lfh + 28);
        if (headerSpan > fileSize - localOffset) return false;
        const ULONGLONG dataOffset = localOffset + headerSpan;
        if (compSize > fileSize - dataOffset) return false;

        if (method == ZipSpec::MethodStore)
        {
            ByteReader subReader = reader.SubReader(dataOffset, compSize);
            return TryAppendNestedArchive(subReader, normPath, fullRel, compSize, ctx);
        }

        const ULONGLONG budget = ctx.RemainingNestedBudget();
        if (budget == 0 || !reader.Seek(dataOffset)) return false;
        std::vector<std::byte> inflated;
        if (!InflateToBuffer(MakeInflateSource(reader), compSize, inflated, budget,
            MakeInflateCancel(ctx.queue)))
        {
            return false;
        }
        ctx.nestedInflateBytesUsed += inflated.size();
        ByteReader subReader(inflated);
        return TryAppendNestedArchive(subReader, normPath, fullRel, compSize, ctx);
    }

    bool ParseZip(ByteReader& reader, ParseContext& ctx)
    {
        const ULONGLONG fileSize = reader.Size();
        uint64_t cdOffset = 0;
        uint64_t cdSize = 0;
        if (!LocateZipCentralDirectory(reader, cdOffset, cdSize)) return false;
        if (!reader.Seek(cdOffset)) return false;

        const ULONGLONG cdEnd = cdOffset + cdSize;
        std::string rawName;
        std::vector<uint8_t> extra;
        while (reader.Tell() < cdEnd)
        {
            ctx.CheckPauseOrCancel();

            uint8_t hdr[ZipSpec::CentralDirHeaderSize]{};
            if (!reader.ReadExact(hdr, sizeof(hdr)) || ReadLE<uint32_t>(hdr) != ZipSpec::SigCentralDir) return false;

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

            rawName.resize(nameLen);
            if (nameLen > 0 && !reader.ReadExact(rawName.data(), nameLen)) return false;

            extra.resize(extraLen);
            if (extraLen > 0 && !reader.ReadExact(extra.data(), extraLen)) return false;

            if (commentLen > 0 && (commentLen > reader.Size() - reader.Tell() ||
                !reader.Seek(reader.Tell() + commentLen)))
            {
                return false;
            }

            ApplyZip64Extra(extra, uncompSize, compSize, localOffset);

            const std::wstring decoded = DecodeZipName(rawName, (flags & ZipSpec::FlagUtf8) != 0);
            bool isDir = (extAttr & FILE_ATTRIBUTE_DIRECTORY) != 0;
            std::wstring normPath;
            if (!NormalizeArchivePath(decoded, normPath, isDir)) continue;

            const FILETIME ft = DosTimeToFileTime(dosDate, dosTime);
            const std::wstring fullRel = JoinArchivePrefix(ctx.prefix, normPath);

            const ULONGLONG nestedLimit = method == ZipSpec::MethodStore
                ? MaxNestedInflateBytes : ctx.RemainingNestedBudget();
            if (!isDir && ctx.CanRecurse() && (flags & ZipSpec::FlagEncrypted) == 0 &&
                uncompSize <= nestedLimit && FinderArchive::IsArchiveName(normPath) &&
                (method == ZipSpec::MethodStore || method == ZipSpec::MethodDeflate))
            {
                const ULONGLONG savedCdPos = reader.Tell();
                const bool expanded = TryExpandNestedZipEntry(reader, fileSize, localOffset,
                    compSize, method, normPath, fullRel, ctx);
                (void)reader.Seek(savedCdPos);
                if (expanded) continue;
            }

            if (!ctx.TryReserveEntry()) return false;
            Entry entry;
            entry.path = fullRel;
            entry.sizePhysical = isDir ? 0 : compSize;
            entry.sizeLogical = isDir ? 0 : uncompSize;
            entry.lastWrite = ft;
            entry.attributes = isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            ctx.out.push_back(std::move(entry));
        }
        return true;
    }

    class TarSource final
    {
    public:
        explicit TarSource(ByteReader& reader) noexcept : m_reader(&reader) {}
        explicit TarSource(InflateStream& inflate) noexcept : m_inflate(&inflate) {}

        bool ReadExact(void* dst, const size_t n)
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

        bool Skip(const ULONGLONG bytes)
        {
            if (bytes == 0) return true;
            if (m_reader != nullptr)
            {
                return bytes <= m_reader->Size() - m_reader->Tell() &&
                    m_reader->Seek(m_reader->Tell() + bytes);
            }
            ULONGLONG skipped = 0;
            return m_inflate->Skip(bytes, skipped) && skipped == bytes;
        }

    private:
        ByteReader* m_reader = nullptr;
        InflateStream* m_inflate = nullptr;
    };

    bool AlignTarSize(const ULONGLONG size, ULONGLONG& alignedOut) noexcept
    {
        constexpr ULONGLONG block = TarSpec::BlockSize;
        if (size > UINT64_MAX - (block - 1)) return false;
        alignedOut = ((size + (block - 1)) / block) * block;
        return true;
    }

    bool ParseTarBase256Number(const uint8_t* p, const size_t len, ULONGLONG& out) noexcept
    {
        if ((p[0] & 0x40u) != 0) return false;
        if (len > 8)
        {
            if ((p[0] & 0x3Fu) != 0) return false;
            for (size_t i = 1; i < len - 8; ++i)
            {
                if (p[i] != 0) return false;
            }
            ULONGLONG val = 0;
            for (size_t i = len - 8; i < len; ++i) val = (val << 8) | p[i];
            out = val;
            return true;
        }
        ULONGLONG val = p[0] & 0x3Fu;
        for (size_t i = 1; i < len; ++i) val = (val << 8) | p[i];
        out = val;
        return true;
    }

    bool ParseTarOctalNumber(const uint8_t* p, const size_t len, ULONGLONG& out) noexcept
    {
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

    bool ParseTarNumber(const uint8_t* p, const size_t len, ULONGLONG& out) noexcept
    {
        return (len > 0 && (p[0] & 0x80u) != 0)
            ? ParseTarBase256Number(p, len, out)
            : ParseTarOctalNumber(p, len, out);
    }

    // Check both unsigned and legacy signed-byte sums for compatibility with older tar encoders.
    bool VerifyTarChecksum(const uint8_t* blk) noexcept
    {
        ULONGLONG expected = 0;
        if (!ParseTarNumber(blk + TarSpec::ChecksumOffset, TarSpec::ChecksumLen, expected)) return false;

        ULONGLONG unsignedSum = 0;
        LONGLONG signedSum = 0;
        for (size_t i = 0; i < TarSpec::BlockSize; ++i)
        {
            const uint8_t b = (i >= TarSpec::ChecksumOffset && i < TarSpec::ChecksumOffset + TarSpec::ChecksumLen)
                ? static_cast<uint8_t>(' ') : blk[i];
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
                ec != std::errc{} || recLen == 0 || recLen > data.size() - pos || pos + recLen <= space + 1)
            {
                break;
            }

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

    bool ParseTar(TarSource& src, ParseContext& ctx)
    {
        std::string gnuLongName;
        std::string paxPath;
        std::optional<ULONGLONG> paxSize;
        std::optional<ULONGLONG> globalPaxSize;
        bool sawAnyHeader = false;
        int zeroBlocks = 0;

        for (;;)
        {
            ctx.CheckPauseOrCancel();

            uint8_t blk[TarSpec::BlockSize]{};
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
            ULONGLONG alignedSize = 0;
            if (!AlignTarSize(size, alignedSize)) return false;

            if (type == TarSpec::TypeGnuLongName || type == TarSpec::TypePaxHeader || type == TarSpec::TypePaxGlobal)
            {
                if (size > MaxTarMetaBytes) return false;
                std::string meta(static_cast<size_t>(size), '\0');
                if (size > 0 && !src.ReadExact(meta.data(), static_cast<size_t>(size))) return false;
                if (!src.Skip(alignedSize - size)) return false;

                if (type == TarSpec::TypeGnuLongName)
                {
                    while (!meta.empty() && meta.back() == '\0') meta.pop_back();
                    gnuLongName = std::move(meta);
                }
                else if (type == TarSpec::TypePaxHeader)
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

            if (type == TarSpec::TypeGnuLongLink)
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

            if (!AlignTarSize(size, alignedSize)) return false;

            const bool isEntry = type == TarSpec::TypeRegular || type == TarSpec::TypeRegularOld || type == TarSpec::TypeDirectory;
            if (!isEntry)
            {
                if (!src.Skip(alignedSize)) return false;
                continue;
            }

            const std::wstring decoded = DecodeUtf8OrAcp(rawName);

            bool isDir = type == TarSpec::TypeDirectory;
            std::wstring normPath;
            if (!NormalizeArchivePath(decoded, normPath, isDir))
            {
                if (!src.Skip(alignedSize)) return false;
                continue;
            }

            const std::wstring fullRel = JoinArchivePrefix(ctx.prefix, normPath);
            const FILETIME ft = UnixTimeToFileTime(mtime);

            bool payloadConsumed = false;
            if (!isDir && ctx.CanRecurse() && size <= ctx.RemainingNestedBudget() &&
                FinderArchive::IsArchiveName(normPath))
            {
                ctx.nestedInflateBytesUsed += size;
                std::vector<std::byte> payload(static_cast<size_t>(size));
                if ((size == 0 || src.ReadExact(payload.data(), static_cast<size_t>(size))) &&
                    src.Skip(alignedSize - size))
                {
                    ByteReader subReader(payload);
                    if (TryAppendNestedArchive(subReader, normPath, fullRel, size, ctx))
                    {
                        continue;
                    }
                    payloadConsumed = true;
                }
                else
                {
                    return false;
                }
            }

            if (!payloadConsumed && !src.Skip(alignedSize)) return false;

            if (!ctx.TryReserveEntry()) return false;
            Entry entry;
            entry.path = fullRel;
            entry.sizePhysical = isDir ? 0 : size;
            entry.sizeLogical = isDir ? 0 : size;
            entry.lastWrite = ft;
            entry.attributes = isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            ctx.out.push_back(std::move(entry));
        }
        return sawAnyHeader;
    }

    bool ReadCString(ByteReader& reader, std::string& out, const size_t maxLen = 4096)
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
        uint8_t hdr[GzipSpec::HeaderSize]{};
        if (!reader.ReadExact(hdr, sizeof(hdr)) || hdr[0] != GzipSpec::Magic0 ||
            hdr[1] != GzipSpec::Magic1 || hdr[2] != GzipSpec::MethodDeflate) return false;

        const uint8_t flg = hdr[3];
        if (mtimeOut != nullptr) *mtimeOut = UnixTimeToFileTime(ReadLE<uint32_t>(hdr + 4));

        if ((flg & GzipSpec::FlagExtra) != 0)
        {
            uint8_t xlenBuf[2]{};
            if (!reader.ReadExact(xlenBuf, 2)) return false;
            const uint16_t xlen = ReadLE<uint16_t>(xlenBuf);
            if (xlen > reader.Size() - reader.Tell() || !reader.Seek(reader.Tell() + xlen)) return false;
        }
        if ((flg & GzipSpec::FlagName) != 0)
        {
            std::string fname;
            if (!ReadCString(reader, fname)) return false;
            if (nameOut != nullptr && !fname.empty()) *nameOut = DecodeUtf8OrAcp(fname);
        }
        if ((flg & GzipSpec::FlagComment) != 0)
        {
            std::string comment;
            if (!ReadCString(reader, comment, 65536)) return false;
        }
        if ((flg & GzipSpec::FlagHeaderCrc) != 0 && (2 > reader.Size() - reader.Tell() || !reader.Seek(reader.Tell() + 2)))
        {
            return false;
        }
        return true;
    }

    // Stream all members to compute the true uncompressed size (32-bit ISIZE wraps at 4 GiB
    // and only covers the final member of concatenated gzip streams).
    bool ParseGzip(ByteReader& reader, const std::wstring_view containerName, const ArchiveKind kind,
        ParseContext& ctx, bool& isSolidStream)
    {
        std::wstring innerName;
        std::wstring normInner;
        FILETIME mtime{};
        ULONGLONG totalUncompressed = 0;
        bool parsedMember = false;
        const InflateCancel cancel = MakeInflateCancel(ctx.queue);

        while (reader.Tell() < reader.Size())
        {
            if (reader.Size() - reader.Tell() < GzipSpec::HeaderSize) return parsedMember;
            if (totalUncompressed >= MaxGzipInflateBytes) return false;
            if (!ReadGzipHeader(reader, !parsedMember ? &mtime : nullptr, !parsedMember ? &innerName : nullptr))
            {
                return false;
            }

            if (!parsedMember && (kind == ArchiveKind::TarGz || EndsWithIgnoreCase(innerName, L".tar")))
            {
                InflateStream inflate(MakeInflateSource(reader), UINT64_MAX, cancel, MaxGzipInflateBytes);
                TarSource tarSrc(inflate);
                isSolidStream = true;
                return ParseTar(tarSrc, ctx);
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

            if (const ULONGLONG budget = ctx.RemainingNestedBudget();
                !parsedMember && ctx.CanRecurse() && budget > 0 && FinderArchive::IsArchiveName(normInner))
            {
                const ULONGLONG streamStart = reader.Tell();
                std::vector<std::byte> inflated;
                if (InflateToBuffer(MakeInflateSource(reader), UINT64_MAX, inflated, budget, cancel))
                {
                    ctx.nestedInflateBytesUsed += inflated.size();
                    ByteReader subReader(inflated);
                    const std::wstring fullRel = JoinArchivePrefix(ctx.prefix, normInner);
                    if (TryAppendNestedArchive(subReader, normInner, fullRel, reader.Size(), ctx))
                    {
                        return true;
                    }
                }
                if (!reader.Seek(streamStart)) return false;
            }

            const ULONGLONG streamStart = reader.Tell();
            InflateStream inflate(MakeInflateSource(reader), UINT64_MAX, cancel,
                MaxGzipInflateBytes - totalUncompressed);
            // Zero-copy count all uncompressed bytes; InflateStream enforces the remaining 64 GiB cap.
            uint64_t skipped = 0;
            if (!inflate.Skip(UINT64_MAX, skipped)) return false;
            totalUncompressed += skipped;
            parsedMember = true;

            const ULONGLONG consumed = inflate.ConsumedInputBytes();
            if (consumed > reader.Size() - streamStart || GzipSpec::TrailerSize > reader.Size() - streamStart - consumed ||
                !reader.Seek(streamStart + consumed + GzipSpec::TrailerSize))
            {
                break;
            }
        }

        if (!parsedMember || !ctx.TryReserveEntry()) return false;

        Entry entry;
        entry.path = JoinArchivePrefix(ctx.prefix, normInner);
        entry.sizePhysical = reader.Size();
        entry.sizeLogical = totalUncompressed;
        entry.lastWrite = mtime;
        ctx.out.push_back(std::move(entry));
        return true;
    }

    struct CabHeader
    {
        uint32_t cbCabinet = 0;
        uint32_t coffFiles = 0;
        uint16_t cFolders = 0;
        uint16_t cFiles = 0;
        uint8_t cbCFFolder = 0;
        uint64_t foldersOffset = 0;
        uint64_t foldersEnd = 0;
    };

    bool ReadCabString(ByteReader& reader, const uint64_t maxEnd, std::string& out)
    {
        out.clear();
        const uint64_t limit = std::min<uint64_t>(CabSpec::MaxNameBytes,
            reader.Tell() < maxEnd ? maxEnd - reader.Tell() : 0);
        for (uint64_t i = 0; i < limit; ++i)
        {
            uint8_t b = 0;
            if (!reader.ReadByte(b)) return false;
            if (b == 0) return true;
            out.push_back(static_cast<char>(b));
        }
        return false;
    }

    bool ReadCabHeader(ByteReader& reader, CabHeader& out)
    {
        uint8_t hdr[CabSpec::HeaderSize]{};
        if (!reader.Seek(0) || !reader.ReadExact(hdr, sizeof(hdr))) return false;

        if (ReadLE<uint32_t>(hdr + 0) != CabSpec::Signature ||
            ReadLE<uint32_t>(hdr + 4) != 0 || ReadLE<uint32_t>(hdr + 12) != 0 ||
            ReadLE<uint32_t>(hdr + 20) != 0)
        {
            return false;
        }
        if (hdr[24] != CabSpec::VersionMinor || hdr[25] != CabSpec::VersionMajor) return false;

        out.cbCabinet = ReadLE<uint32_t>(hdr + 8);
        out.coffFiles = ReadLE<uint32_t>(hdr + 16);
        out.cFolders = ReadLE<uint16_t>(hdr + 26);
        out.cFiles = ReadLE<uint16_t>(hdr + 28);
        const uint16_t flags = ReadLE<uint16_t>(hdr + 30);

        // Reject truncated or spanned multi-volume cabinets; allow trailing Authenticode signatures.
        if (out.cbCabinet < CabSpec::HeaderSize || out.cbCabinet > reader.Size() || out.cFolders == 0 ||
            (flags & (CabSpec::FlagPrevCabinet | CabSpec::FlagNextCabinet)) != 0)
        {
            return false;
        }

        out.cbCFFolder = 0;
        if ((flags & CabSpec::FlagReservePresent) != 0)
        {
            uint8_t res[4]{};
            if (!reader.ReadExact(res, sizeof(res))) return false;
            const uint16_t cbCFHeader = ReadLE<uint16_t>(res + 0);
            out.cbCFFolder = res[2];
            if (cbCFHeader > CabSpec::MaxReserveHeader ||
                cbCFHeader > out.cbCabinet - reader.Tell() ||
                !reader.Seek(reader.Tell() + cbCFHeader))
            {
                return false;
            }
        }

        out.foldersOffset = reader.Tell();
        const uint64_t foldersBytes = static_cast<uint64_t>(out.cFolders) * (CabSpec::FolderSize + out.cbCFFolder);
        if (out.foldersOffset > out.cbCabinet || foldersBytes > out.cbCabinet - out.foldersOffset) return false;

        out.foldersEnd = out.foldersOffset + foldersBytes;
        return out.coffFiles >= out.foldersEnd &&
            (out.cFiles == 0 ? out.coffFiles <= out.cbCabinet : out.coffFiles < out.cbCabinet);
    }

    bool ParseCab(ByteReader& reader, ParseContext& ctx, bool& isSolidStream)
    {
        CabHeader hdr{};
        if (!ReadCabHeader(reader, hdr)) return false;

        std::vector<uint32_t> folderStarts(hdr.cFolders);
        bool monotonicFolders = true;
        for (uint16_t i = 0; i < hdr.cFolders; ++i)
        {
            uint8_t fld[CabSpec::FolderSize]{};
            if (!reader.ReadExact(fld, sizeof(fld))) return false;
            if ((ReadLE<uint16_t>(fld + 6) & 0x0Fu) > CabSpec::MaxCompressionType) return false;
            folderStarts[i] = ReadLE<uint32_t>(fld + 0);
            if (folderStarts[i] < hdr.foldersEnd || folderStarts[i] > hdr.cbCabinet ||
                (i > 0 && folderStarts[i] < folderStarts[i - 1]))
            {
                monotonicFolders = false;
            }
            if (hdr.cbCFFolder > 0 && !reader.Seek(reader.Tell() + hdr.cbCFFolder)) return false;
        }
        if (hdr.cFiles == 0) return true;
        if (!reader.Seek(hdr.coffFiles)) return false;

        const size_t baseIndex = ctx.out.size();
        std::vector<uint16_t> entryFolders;
        entryFolders.reserve(hdr.cFiles);
        std::string rawName;

        for (uint16_t i = 0; i < hdr.cFiles; ++i)
        {
            ctx.CheckPauseOrCancel();
            uint8_t rec[CabSpec::FileSize]{};
            if (!reader.ReadExact(rec, sizeof(rec))) return false;

            const uint32_t cbFile = ReadLE<uint32_t>(rec + 0);
            const uint16_t iFolder = ReadLE<uint16_t>(rec + 8);
            const uint16_t dosDate = ReadLE<uint16_t>(rec + 10);
            const uint16_t dosTime = ReadLE<uint16_t>(rec + 12);
            const uint16_t attribs = ReadLE<uint16_t>(rec + 14);
            if (iFolder >= hdr.cFolders || !ReadCabString(reader, hdr.cbCabinet, rawName)) return false;

            const std::wstring decoded = (attribs & CabSpec::AttrNameIsUtf8) != 0
                ? DecodeUtf8OrAcp(rawName) : MultiByteToWide(rawName, CP_ACP);
            bool isDir = false;
            std::wstring normPath;
            if (!NormalizeArchivePath(decoded, normPath, isDir) || isDir) continue;
            if (!ctx.TryReserveEntry()) return false;

            Entry entry;
            entry.path = JoinArchivePrefix(ctx.prefix, normPath);
            entry.sizeLogical = cbFile;
            entry.lastWrite = DosTimeToFileTime(dosDate, dosTime);
            entry.attributes = FILE_ATTRIBUTE_NORMAL;
            ctx.out.push_back(std::move(entry));
            entryFolders.push_back(iFolder);
        }

        if (!monotonicFolders)
        {
            isSolidStream = true;
            return true;
        }

        // Prorate each CFFOLDER's compressed byte span across its entries by logical size.
        for (uint16_t f = 0; f < hdr.cFolders; ++f)
        {
            const uint64_t folderEnd = (f + 1 < hdr.cFolders) ? folderStarts[f + 1] : hdr.cbCabinet;
            const uint64_t folderPhysical = folderEnd - folderStarts[f];
            std::vector<size_t> indices;
            ULONGLONG totalLogical = 0;
            for (size_t k = 0; k < entryFolders.size(); ++k)
            {
                if (entryFolders[k] != f) continue;
                indices.push_back(baseIndex + k);
                totalLogical += ctx.out[baseIndex + k].sizeLogical;
            }
            if (totalLogical == 0) continue;

            ULONGLONG assigned = 0;
            for (const size_t idx : indices)
            {
                ctx.out[idx].sizePhysical = MulDivU64(folderPhysical, ctx.out[idx].sizeLogical, totalLogical);
                assigned += ctx.out[idx].sizePhysical;
            }
            ULONGLONG rem = folderPhysical > assigned ? folderPhysical - assigned : 0;
            for (const size_t idx : indices)
            {
                if (rem == 0) break;
                if (ctx.out[idx].sizeLogical == 0) continue;
                ++ctx.out[idx].sizePhysical;
                --rem;
            }
        }
        return true;
    }

    bool ParseArchiveAny(ByteReader& reader, const std::wstring_view containerName,
        ParseContext& ctx, bool& isSolidStream)
    {
        isSolidStream = false;
        const ArchiveKind kind = DetectArchiveKind(containerName);
        switch (kind)
        {
        case ArchiveKind::Zip:
            return ParseZip(reader, ctx);
        case ArchiveKind::Gzip:
        case ArchiveKind::TarGz:
            return ParseGzip(reader, containerName, kind, ctx, isSolidStream);
        case ArchiveKind::Tar:
        {
            TarSource tarSrc(reader);
            return ParseTar(tarSrc, ctx);
        }
        case ArchiveKind::Cab:
            return ParseCab(reader, ctx, isSolidStream);
        case ArchiveKind::None:
        default:
            return false;
        }
    }

    SmartPointer<HANDLE, decltype(&CloseHandle)> OpenReadableArchive(const std::wstring_view path,
        std::wstring& outLongPath, ULONGLONG& outSize, DWORD* outError = nullptr)
    {
        outLongPath = Finder::MakeLongPathCompatible(std::wstring(path));
        SmartPointer handle(CloseHandle, CreateFileW(outLongPath.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (handle == INVALID_HANDLE_VALUE)
        {
            if (outError != nullptr) *outError = GetLastError();
            return handle;
        }

        LARGE_INTEGER fileSize{};
        if (!GetFileSizeEx(handle, &fileSize) || fileSize.QuadPart < 0)
        {
            if (outError != nullptr) *outError = GetLastError();
            return SmartPointer(CloseHandle, INVALID_HANDLE_VALUE);
        }
        outSize = static_cast<ULONGLONG>(fileSize.QuadPart);
        return handle;
    }

    ULONGLONG QueryDiskPhysicalSize(const HANDLE handle, const std::wstring& longPath, const ULONGLONG logicalSize) noexcept
    {
        FILE_BASIC_INFO basicInfo{};
        const bool hasBasic = GetFileInformationByHandleEx(handle, FileBasicInfo, &basicInfo, sizeof(basicInfo)) != 0;
        const bool compressedOrSparse = hasBasic &&
            (basicInfo.FileAttributes & (FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_SPARSE_FILE)) != 0;

        FILE_STANDARD_INFO stdInfo{};
        const bool hasStd = GetFileInformationByHandleEx(handle, FileStandardInfo, &stdInfo, sizeof(stdInfo)) != 0 &&
            stdInfo.AllocationSize.QuadPart >= 0;
        const ULONGLONG allocation = hasStd ? static_cast<ULONGLONG>(stdInfo.AllocationSize.QuadPart) : 0;

        if (compressedOrSparse || (hasStd && allocation == 0 && logicalSize > 0))
        {
            DWORD high = 0;
            const DWORD low = GetCompressedFileSizeW(longPath.c_str(), &high);
            if (low != INVALID_FILE_SIZE || GetLastError() == NO_ERROR)
            {
                return (static_cast<ULONGLONG>(high) << 32) | low;
            }
        }
        return hasStd ? allocation : logicalSize;
    }
}

bool FinderArchive::IsArchiveName(const std::wstring_view name) noexcept
{
    return DetectArchiveKind(name) != ArchiveKind::None;
}

bool FinderArchive::IsArchivePath(const std::wstring_view path) noexcept
{
    return IsArchiveName(ExtractFileName(path));
}

bool FinderArchive::IsArchiveFile(const std::wstring_view path)
{
    if (!IsArchivePath(path)) return false;
    const DWORD attrs = GetFileAttributesW(Finder::MakeLongPathCompatible(std::wstring(path)).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// Lightweight Phase 1 header/footer check before promoting a file to an expandable archive node.
bool FinderArchive::IsValidArchive(const std::wstring_view path)
{
    const ArchiveKind kind = DetectArchiveKind(ExtractFileName(path));
    if (kind == ArchiveKind::None) return false;

    std::wstring longPath;
    ULONGLONG totalSize = 0;
    const auto handle = OpenReadableArchive(path, longPath, totalSize);
    if (handle == INVALID_HANDLE_VALUE || totalSize == 0) return false;

    ByteReader reader(handle, 0, totalSize);
    switch (kind)
    {
    case ArchiveKind::Zip:
    {
        uint64_t cdOffset = 0;
        uint64_t cdSize = 0;
        if (!LocateZipCentralDirectory(reader, cdOffset, cdSize)) return false;
        if (cdSize == 0) return true;
        uint8_t sig[4]{};
        return cdSize >= sizeof(sig) && reader.Seek(cdOffset) &&
            reader.ReadExact(sig, sizeof(sig)) && ReadLE<uint32_t>(sig) == ZipSpec::SigCentralDir;
    }
    case ArchiveKind::Tar:
    {
        uint8_t blk[TarSpec::BlockSize]{};
        if (totalSize < sizeof(blk) || !reader.ReadExact(blk, sizeof(blk)) || !VerifyTarChecksum(blk)) return false;
        ULONGLONG size = 0;
        ULONGLONG alignedSize = 0;
        return ParseTarNumber(blk + 124, 12, size) &&
            AlignTarSize(size, alignedSize) && alignedSize <= totalSize - sizeof(blk);
    }
    case ArchiveKind::Gzip:
    case ArchiveKind::TarGz:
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
    case ArchiveKind::Cab:
    {
        CabHeader hdr{};
        if (!ReadCabHeader(reader, hdr)) return false;
        if (hdr.cFiles == 0) return true;
        uint8_t first[CabSpec::FileSize]{};
        std::string name;
        return hdr.coffFiles <= hdr.cbCabinet - CabSpec::FileSize &&
            reader.Seek(hdr.coffFiles) && reader.ReadExact(first, sizeof(first)) &&
            ReadLE<uint16_t>(first + 8) < hdr.cFolders &&
            ReadCabString(reader, hdr.cbCabinet, name);
    }
    case ArchiveKind::None:
    default:
        return false;
    }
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

    std::wstring longPath;
    ULONGLONG totalSize = 0;
    DWORD openError = ERROR_SUCCESS;
    const auto handle = OpenReadableArchive(m_containerPath, longPath, totalSize, &openError);
    if (handle == INVALID_HANDLE_VALUE)
    {
        m_result = { ScanOutcome::EnumerationError, TranslateError(openError) };
        return false;
    }

    const ULONGLONG diskPhysical = QueryDiskPhysicalSize(handle, longPath, totalSize);
    ByteReader reader(handle, 0, totalSize, m_queue);

    size_t totalEntries = 0;
    ULONGLONG nestedInflateBytesUsed = 0;
    const int maxNestDepth = std::clamp(
        COptions::ArchiveMaxNestDepth.Obj(),
        COptions::ArchiveMaxNestDepth.Min(), COptions::ArchiveMaxNestDepth.Max());
    ParseContext ctx{ m_entries, m_queue, totalEntries, nestedInflateBytesUsed, 0, maxNestDepth, {} };
    bool isSolidStream = false;
    if (!ParseArchiveAny(reader, item->GetNameView(), ctx, isSolidStream))
    {
        m_entries.clear();
        m_result = { ScanOutcome::EnumerationError, TranslateError(ERROR_BAD_FORMAT) };
        m_overheadPhysical = diskPhysical;
        return false;
    }

    m_overheadPhysical = ReconcilePhysicalSizes(m_entries, diskPhysical, isSolidStream);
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
