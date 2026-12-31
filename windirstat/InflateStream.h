// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

struct InflateSource
{
    void* context = nullptr;
    // Returned span must stay valid until the next readChunk call or stream destruction.
    std::span<const uint8_t> (*readChunk)(void* context, size_t maxBytes) = nullptr;
};

struct InflateCancel
{
    void* context = nullptr;
    void (*check)(void* context) = nullptr;
};

// Standalone streaming RFC 1951 (raw DEFLATE) decompressor backed by miniz tinfl.
class InflateStream final
{
public:
    static constexpr size_t WindowSize = 32768;

    InflateStream(InflateSource src, uint64_t compressedLimit,
        InflateCancel cancel = {}, uint64_t maxOutputBytes = UINT64_MAX);
    ~InflateStream() noexcept;

    InflateStream(const InflateStream&) = delete;
    InflateStream& operator=(const InflateStream&) = delete;

    // Pass out == nullptr to discard decompressed bytes without copying.
    bool Read(uint8_t* out, size_t maxBytes, size_t& outRead, bool& eof);
    bool Skip(uint64_t bytes, uint64_t& outSkipped);
    uint64_t ConsumedInputBytes() const noexcept;

private:
    // PImpl keeps miniz.h private and avoids ~43 KiB stack frames across nested archive recursion.
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

bool InflateToBuffer(InflateSource src, uint64_t compressedLimit,
    std::vector<std::byte>& out, uint64_t maxOut, InflateCancel cancel = {});

struct GzipSink
{
    void* context = nullptr;
    bool (*write)(void* context, const void* data, size_t size) = nullptr;
};

// Streaming RFC 1952 GZIP writer backed by miniz tdefl (fast greedy preset) + mz_crc32.
class GzipWriter final
{
public:
    explicit GzipWriter(GzipSink sink);
    ~GzipWriter() noexcept;

    GzipWriter(const GzipWriter&) = delete;
    GzipWriter& operator=(const GzipWriter&) = delete;

    bool Write(const void* data, size_t size);
    bool Finish();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
