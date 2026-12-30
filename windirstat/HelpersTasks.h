// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
#include "ProgressDlg.h"
#include "SmartPointer.h"

class CItem;

constexpr auto signum(auto x) noexcept { return x < 0 ? -1 : x == 0 ? 0 : 1; }
constexpr auto usignum(auto x, auto y) noexcept { return x < y ? -1 : x == y ? 0 : 1; }

constexpr auto FILE_PROVIDER_COMPRESSION_MODERN = 1u << 8;
using CompressionAlgorithm = enum CompressionAlgorithm {
    NONE = COMPRESSION_FORMAT_NONE,
    LZNT1 = COMPRESSION_FORMAT_LZNT1,
    XPRESS4K = FILE_PROVIDER_COMPRESSION_XPRESS4K | FILE_PROVIDER_COMPRESSION_MODERN,
    XPRESS8K = FILE_PROVIDER_COMPRESSION_XPRESS8K | FILE_PROVIDER_COMPRESSION_MODERN,
    XPRESS16K = FILE_PROVIDER_COMPRESSION_XPRESS16K | FILE_PROVIDER_COMPRESSION_MODERN,
    LZX = FILE_PROVIDER_COMPRESSION_LZX | FILE_PROVIDER_COMPRESSION_MODERN
};

using HashAlgorithm = enum HashAlgorithm {
    HASH_MD5,
    HASH_SHA1,
    HASH_SHA256,
    HASH_SHA384,
    HASH_SHA512,
    HASH_XXHASH
};

struct HashAlgorithmInfo
{
    HashAlgorithm algorithm;
    LPCWSTR id;
    LPCWSTR name;
};

constexpr std::array HashAlgorithms = {
    HashAlgorithmInfo{ HASH_MD5, BCRYPT_MD5_ALGORITHM, L"MD5" },
    HashAlgorithmInfo{ HASH_SHA1, BCRYPT_SHA1_ALGORITHM, L"SHA1" },
    HashAlgorithmInfo{ HASH_SHA256, BCRYPT_SHA256_ALGORITHM, L"SHA256" },
    HashAlgorithmInfo{ HASH_SHA384, BCRYPT_SHA384_ALGORITHM, L"SHA384" },
    HashAlgorithmInfo{ HASH_SHA512, BCRYPT_SHA512_ALGORITHM, L"SHA512" },
    HashAlgorithmInfo{ HASH_XXHASH, nullptr, L"xxHash" }
};

// Distinguish mount points from junction points, which share the same reparse tag.
constexpr DWORD IO_REPARSE_TAG_JUNCTION_POINT = ~IO_REPARSE_TAG_MOUNT_POINT;

template<typename T>
constexpr T* ByteOffset(void* ptr, const std::ptrdiff_t offset) noexcept
{
    return reinterpret_cast<T*>(static_cast<std::byte*>(ptr) + offset);
}

// Task helpers declarations grouped by functionality

// WMI helpers
std::pair<ULONGLONG, ULONGLONG> QueryShadowCopies();
std::vector<std::wstring> QueryWmiStringProperty(std::wstring_view wmiClass, const wchar_t* property,
    std::wstring_view whereClause);
HRESULT RemoveWmiInstances(std::wstring_view wmiClass, CProgressDlg* pdlg,
    std::wstring_view whereClause = L"__PATH IS NOT NULL");
bool CreateShadowCopy(const std::wstring& volumePath);

// Disk utilities
enum class StorageMedia : std::uint8_t { Unknown, Hdd, SataSsd, Nvme, Mtp };

struct StorageDeviceInfo
{
    std::wstring key;
    StorageMedia media = StorageMedia::Unknown;
};

StorageMedia QueryStorageMedia(HANDLE device) noexcept;
StorageDeviceInfo QueryVolumeDeviceInfo(const class CItem* volumeRoot) noexcept;
std::vector<std::wstring> GetDriveList(
    const std::vector<UINT> & driveTypes = {DRIVE_FIXED, DRIVE_REMOTE,
    DRIVE_REMOVABLE, DRIVE_RAMDISK }, bool checkLocal = true, bool checkRemote = false);

// File system helpers
bool FolderExists(const std::wstring& path) noexcept;
bool DriveExists(const std::wstring& path, bool checkAccess = true) noexcept;
bool IsLocalDrive(const std::wstring& path) noexcept;
std::wstring GetVolumeName(const std::wstring& rootPath);
using DeletionHandle = SmartPointer<HANDLE, decltype(&CloseHandle)>;
using ScannedDirectoryPins = std::unordered_map<const CItem*, DeletionHandle>;
DeletionHandle OpenScannedEntry(const CItem* item, const std::wstring& path, bool remove, DWORD share);
bool PinScannedDirectory(CItem* dir, ScannedDirectoryPins& pins, std::vector<CItem*>& refresh);
bool DeleteEntry(HANDLE handle);

// Path utilities
std::wstring QueryDosDevicePath(const std::wstring& drive);
bool IsSUBSTedDrive(const std::wstring& drive);
inline auto GetDrive(const std::wstring_view& sv) { return std::wstring{ sv.substr(0, 2) }; }

// Hibernation
void DisableHibernate() noexcept;
bool IsHibernateEnabled() noexcept;
bool IsStorageSenseAvailable() noexcept;

// Elevation and privileges
inline constexpr std::wstring_view StdoutPipePrefix = L"\\\\.\\pipe\\WinDirStat-stdout-";
constexpr bool IsStdoutPipeName(const std::wstring_view pipe) noexcept
{
    if (!pipe.starts_with(StdoutPipePrefix)) return false;
    const auto suffix = pipe.substr(StdoutPipePrefix.size());
    const size_t dash = suffix.find(L'-');
    if (dash == std::wstring_view::npos || dash == 0 || dash > 8 || suffix.size() - dash - 1 != 32)
        return false;
    constexpr std::wstring_view hex = L"0123456789abcdefABCDEF";
    return suffix.substr(0, dash).find_first_not_of(hex) == std::wstring_view::npos &&
        suffix.substr(dash + 1).find_first_not_of(hex) == std::wstring_view::npos;
}
bool IsElevationActive() noexcept;
bool IsElevationAvailable() noexcept;
inline bool IsElevationPossible() noexcept { return IsElevationActive() || IsElevationAvailable(); }
bool EnableReadPrivileges() noexcept;
void RunElevated(const std::wstring& cmdLine, bool waitForExit = false, bool relayStdout = false);

// SID helpers
std::wstring GetNameFromSid(PSID sid);

// Compression
bool CompressFileAllowed(const std::wstring& volumeName, CompressionAlgorithm algorithm);
bool CompressFile(const std::wstring& filePath, CompressionAlgorithm algorithm);
bool SparsifyFile(const std::wstring& path, CProgressDlg* pdlg = nullptr,
    ULONGLONG chunkSize = wds::Mi, ULONGLONG minZeroRunSize = 64ull * wds::Ki);
DWORD CreateHardlinkFromFile(const std::wstring& sourcePath, const std::wstring& targetPath,
    const CProgressDlg& progress);

// File hashing
template <typename T> class BlockingQueue;
HRESULT OpenMtpStream(const CItem* item, CComPtr<IStream>& stream);
HRESULT ReadFileContent(HANDLE file, IStream* stream, void* buffer, ULONG size, ULONG* bytesRead,
    std::optional<ULONGLONG> offset = std::nullopt);
HRESULT ReadFileOverlapped(HANDLE file, ULONGLONG fileSize, ULONGLONG bytesToRead, uint32_t sampleCount,
    BlockingQueue<CItem*>* queue, ULONGLONG& totalBytesRead,
    bool(*onChunk)(void* context, const BYTE* data, DWORD size), void* context);

template <typename Fn>
HRESULT ReadFileOverlapped(HANDLE file, ULONGLONG fileSize, ULONGLONG bytesToRead, uint32_t sampleCount,
    BlockingQueue<CItem*>* queue, ULONGLONG& totalBytesRead, Fn&& onChunk)
{
    using Callable = std::remove_reference_t<Fn>;
    return ReadFileOverlapped(file, fileSize, bytesToRead, sampleCount, queue, totalBytesRead,
        [](void* ctx, const BYTE* data, DWORD size) -> bool { return (*static_cast<Callable*>(ctx))(data, size); },
        std::addressof(onChunk));
}
std::wstring ComputeFileHashes(const CItem* item, CProgressDlg* pProgressDlg);

// Process priority and VHD optimization
void SetProcessPriority(int level) noexcept;
bool OptimizeVhd(const std::wstring& vhdPath) noexcept;

// System wake lock that prevents idle sleep while long-running operations are in progress.
class ScopedSystemWakeLock final
{
public:
    explicit ScopedSystemWakeLock(const WCHAR* reason = L"WinDirStat operation in progress") noexcept
    {
        REASON_CONTEXT context{ .Version = POWER_REQUEST_CONTEXT_VERSION,
            .Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING };
        context.Reason.SimpleReasonString = const_cast<LPWSTR>(reason);
        m_request = ::PowerCreateRequest(&context);
        if (m_request == INVALID_HANDLE_VALUE) return;

        // Prefer ExecutionRequired (Win8+ Modern Standby); fall back to SystemRequired (Win7/S3).
        if (!::PowerSetRequest(m_request, m_type) &&
            !::PowerSetRequest(m_request, m_type = PowerRequestSystemRequired))
        {
            ::CloseHandle(m_request);
            m_request = INVALID_HANDLE_VALUE;
        }
    }

    ~ScopedSystemWakeLock() noexcept
    {
        if (m_request != INVALID_HANDLE_VALUE)
        {
            ::PowerClearRequest(m_request, m_type);
            ::CloseHandle(m_request);
        }
    }

    ScopedSystemWakeLock(const ScopedSystemWakeLock&) = delete;
    ScopedSystemWakeLock& operator=(const ScopedSystemWakeLock&) = delete;
    ScopedSystemWakeLock(ScopedSystemWakeLock&&) = delete;
    ScopedSystemWakeLock& operator=(ScopedSystemWakeLock&&) = delete;

private:
    HANDLE m_request = INVALID_HANDLE_VALUE;
    POWER_REQUEST_TYPE m_type = PowerRequestExecutionRequired;
};

// Drive mappings
void CopyAllDriveMappings() noexcept;
