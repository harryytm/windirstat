// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "InflateStream.h"

// Keep in sync with contrib\miniz\miniz.c PreprocessorDefinitions in windirstat.vcxproj.
#define MINIZ_LITTLE_ENDIAN 1
#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_MALLOC
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_ARCHIVE_APIS
#include <contrib/miniz/miniz.h>

namespace
{
    constexpr size_t InputChunkSize = 64 * wds::Ki;
}

struct InflateStream::Impl final
{
    static_assert(InflateStream::WindowSize == TINFL_LZ_DICT_SIZE);

    InflateSource src;
    uint64_t compressedLimit = 0;
    uint64_t srcConsumed = 0;
    uint64_t srcPulled = 0;
    InflateCancel cancel;
    uint64_t maxOutputBytes = UINT64_MAX;
    uint64_t totalOut = 0;

    tinfl_decompressor decomp{};
    std::array<uint8_t, TINFL_LZ_DICT_SIZE> window{};
    const uint8_t* inPtr = nullptr;
    size_t inAvail = 0;
    size_t winPos = 0;
    size_t outCursor = 0;
    size_t outAvail = 0;
    bool srcEof = false;
    bool finished = false;
    bool error = false;
};

InflateStream::InflateStream(const InflateSource src, const uint64_t compressedLimit,
    const InflateCancel cancel, const uint64_t maxOutputBytes)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->src = src;
    m_impl->compressedLimit = compressedLimit;
    m_impl->cancel = cancel;
    m_impl->maxOutputBytes = maxOutputBytes;
    tinfl_init(&m_impl->decomp);
}

InflateStream::~InflateStream() noexcept = default;

bool InflateStream::Read(uint8_t* out, const size_t maxBytes, size_t& outRead, bool& eof)
{
    static constexpr uint8_t EmptyInput = 0;

    outRead = 0;
    eof = false;
    auto& s = *m_impl;

    while (outRead < maxBytes)
    {
        // Drain any bytes already decoded into the ring buffer before advancing tinfl.
        if (s.outAvail > 0)
        {
            const size_t take = std::min(s.outAvail, maxBytes - outRead);
            if (out != nullptr) std::memcpy(out + outRead, s.window.data() + s.outCursor, take);
            s.outCursor += take;
            s.outAvail -= take;
            outRead += take;
            continue;
        }

        if (s.finished)
        {
            eof = true;
            return true;
        }
        if (s.error) return false;

        // Check cancellation in C++ between tinfl calls so exceptions never unwind across C frames.
        if (s.cancel.check != nullptr) s.cancel.check(s.cancel.context);

        // Pull the next compressed slice up to compressedLimit when the current chunk is spent.
        if (s.inAvail == 0 && !s.srcEof)
        {
            const uint64_t remaining = s.compressedLimit - s.srcPulled;
            if (remaining == 0 || s.src.readChunk == nullptr)
            {
                s.srcEof = true;
            }
            else
            {
                const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, InputChunkSize));
                const auto chunk = s.src.readChunk(s.src.context, want);
                if (chunk.empty())
                {
                    s.srcEof = true;
                }
                else
                {
                    s.inPtr = chunk.data();
                    s.inAvail = std::min(chunk.size(), want);
                    s.srcPulled += s.inAvail;
                    if (s.srcPulled >= s.compressedLimit) s.srcEof = true;
                }
            }
        }

        // Pass a non-null dummy pointer on empty input to avoid NULL + 0 pointer arithmetic in C.
        size_t inBytes = s.inAvail;
        size_t outBytes = s.window.size() - s.winPos;
        const int flags = s.srcEof ? 0 : TINFL_FLAG_HAS_MORE_INPUT;
        const uint8_t* inPtr = s.inPtr != nullptr ? s.inPtr : &EmptyInput;
        const tinfl_status status = tinfl_decompress(
            &s.decomp, inPtr, &inBytes,
            s.window.data(), s.window.data() + s.winPos, &outBytes, flags);

        s.inPtr += inBytes;
        s.inAvail -= inBytes;
        s.srcConsumed += inBytes;

        // Publish decoded bytes before checking terminal status; DONE can emit final output too.
        if (outBytes > 0)
        {
            if (outBytes > s.maxOutputBytes - s.totalOut) { s.error = true; return false; }
            s.totalOut += outBytes;
            s.outCursor = s.winPos;
            s.outAvail = outBytes;
            s.winPos = (s.winPos + outBytes) & (s.window.size() - 1);
        }

        if (status == TINFL_STATUS_DONE)
        {
            s.finished = true;
        }
        // Bail out if tinfl errors or makes zero progress while input remains or EOF was reached.
        else if (status < 0 || (inBytes == 0 && outBytes == 0 && (s.inAvail > 0 || s.srcEof)))
        {
            s.error = true;
            return false;
        }
    }
    return true;
}

bool InflateStream::Skip(const uint64_t bytes, uint64_t& outSkipped)
{
    outSkipped = 0;
    while (outSkipped < bytes)
    {
        // Cap each call to SIZE_MAX so 32-bit builds handle >4 GiB skips cleanly.
        const size_t chunk = static_cast<size_t>(std::min<uint64_t>(bytes - outSkipped, SIZE_MAX));
        size_t got = 0;
        bool eof = false;
        if (!Read(nullptr, chunk, got, eof)) return false;
        outSkipped += got;
        if (eof) break;
    }
    return true;
}

uint64_t InflateStream::ConsumedInputBytes() const noexcept
{
    // tinfl rewinds unused bit-buffer bytes at DONE, so srcConsumed matches the exact DEFLATE end.
    return m_impl->srcConsumed;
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

struct GzipWriter::Impl final
{
    GzipSink sink;
    tdefl_compressor comp{};
    uint32_t crc32 = MZ_CRC32_INIT;
    uint32_t totalIn = 0;
    bool headerWritten = false;
    bool finished = false;
    bool failed = false;

    static mz_bool PutBuf(const void* pBuf, const int len, void* pUser) noexcept
    {
        auto* s = static_cast<Impl*>(pUser);
        if (len <= 0) return MZ_TRUE;
        if (s->sink.write == nullptr || !s->sink.write(s->sink.context, pBuf, static_cast<size_t>(len)))
        {
            s->failed = true;
            return MZ_FALSE;
        }
        return MZ_TRUE;
    }

    bool WriteRaw(const void* data, const size_t size) noexcept
    {
        if (sink.write == nullptr || !sink.write(sink.context, data, size))
        {
            failed = true;
            return false;
        }
        return true;
    }

    bool EnsureHeader() noexcept
    {
        if (headerWritten) return true;
        // RFC 1952 header: ID1/ID2, CM=DEFLATE, FLG=0, MTIME=0, XFL=4 (fast), OS=11 (NTFS).
        static constexpr uint8_t Header[10] = { 0x1Fu, 0x8Bu, 0x08u, 0x00u, 0, 0, 0, 0, 0x04u, 0x0Bu };
        if (!WriteRaw(Header, sizeof(Header))) return false;
        headerWritten = true;
        return true;
    }
};

GzipWriter::GzipWriter(const GzipSink sink) : m_impl(std::make_unique<Impl>())
{
    m_impl->sink = sink;
    // Fast greedy DEFLATE (~gzip -3): ~150+ MB/s on CSV/JSON with ~90% size reduction.
    if (tdefl_init(&m_impl->comp, &Impl::PutBuf, m_impl.get(), TDEFL_GREEDY_PARSING_FLAG | 16) != TDEFL_STATUS_OKAY)
        m_impl->failed = true;
}

GzipWriter::~GzipWriter() noexcept = default;

bool GzipWriter::Write(const void* data, const size_t size)
{
    auto& s = *m_impl;
    if (s.failed || s.finished || !s.EnsureHeader()) return false;
    if (size == 0) return true;

    const auto* bytes = static_cast<const uint8_t*>(data);
    s.crc32 = static_cast<uint32_t>(mz_crc32(s.crc32, bytes, size));
    s.totalIn += static_cast<uint32_t>(size);
    if (tdefl_compress_buffer(&s.comp, data, size, TDEFL_NO_FLUSH) != TDEFL_STATUS_OKAY)
    {
        s.failed = true;
        return false;
    }
    return !s.failed;
}

bool GzipWriter::Finish()
{
    auto& s = *m_impl;
    if (s.failed) return false;
    if (s.finished) return true;
    if (!s.EnsureHeader()) return false;

    if (tdefl_compress_buffer(&s.comp, nullptr, 0, TDEFL_FINISH) != TDEFL_STATUS_DONE)
    {
        s.failed = true;
        return false;
    }

    uint8_t trailer[8]{};
    std::memcpy(trailer + 0, &s.crc32, sizeof(s.crc32));
    std::memcpy(trailer + 4, &s.totalIn, sizeof(s.totalIn));
    if (!s.WriteRaw(trailer, sizeof(trailer))) return false;
    s.finished = true;
    return true;
}
