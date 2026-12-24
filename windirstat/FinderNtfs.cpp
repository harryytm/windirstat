// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "FinderNtfs.h"

enum ATTRIBUTE_TYPE_CODE : ULONG
{
    AttributeStandardInformation = 0x10,
    AttributeFileName = 0x30,
    AttributeData = 0x80,
    AttributeIndexAllocation = 0xA0,
    AttributeBitmap = 0xB0,
    AttributeReparsePoint = 0xC0,
    AttributeEnd = 0xFFFFFFFF,
};

using FILE_RECORD = struct FILE_RECORD
{
    ULONG Signature;
    USHORT UsaOffset;
    USHORT UsaCount;
    ULONGLONG Lsn;
    USHORT SequenceNumber;
    USHORT LinkCount;
    USHORT FirstAttributeOffset;
    USHORT Flags;
    ULONG FirstFreeByte;
    ULONG BytesAvailable;
    ULONGLONG BaseFileRecordNumber : 48;
    ULONGLONG BaseFileRecordSequence : 16;
    USHORT NextAttributeNumber;
    USHORT SegmentNumberHighPart;
    ULONG SegmentNumberLowPart;

    constexpr bool IsValid() const noexcept
    {
        return Signature == 0x454C4946; // 'FILE'
    }
    constexpr bool IsInUse() const noexcept
    {
        return Flags & 0x0001;
    }

    constexpr bool IsDirectory() const noexcept
    {
        return Flags & 0x0002;
    }
};

using ATTRIBUTE_RECORD = struct ATTRIBUTE_RECORD
{
    ATTRIBUTE_TYPE_CODE TypeCode;
    ULONG RecordLength;
    UCHAR FormCode;
    UCHAR NameLength;
    USHORT NameOffset;
    USHORT Flags;
    USHORT Instance;

    union
    {
        struct
        {
            ULONG ValueLength;
            USHORT ValueOffset;
            UCHAR Reserved[2];
        } Resident;

        struct
        {
            LONGLONG LowestVcn;
            LONGLONG HighestVcn;
            USHORT DataRunOffset;
            USHORT CompressionSize;
            UCHAR Padding[4];
            ULONGLONG AllocatedLength;
            ULONGLONG FileSize;
            ULONGLONG ValidDataLength;
            ULONGLONG Compressed;
        } Nonresident;
    } Form;

    constexpr bool IsNonResident() const noexcept
    {
        return FormCode & 0x0001;
    }

    constexpr bool IsCompressed() const noexcept
    {
        return Flags & 0x0001;
    }

    constexpr bool IsSparse() const noexcept
    {
        return Flags & 0x8000;
    }

    ULONG BoundedLength(const ATTRIBUTE_RECORD* endAttribute) const noexcept
    {
        const auto maxLen = static_cast<ULONG>(reinterpret_cast<const UCHAR*>(endAttribute) -
            reinterpret_cast<const UCHAR*>(this));
        return std::min(RecordLength, maxLen);
    }

    std::wstring_view NameView(const ATTRIBUTE_RECORD* endAttribute) const noexcept
    {
        if (NameLength == 0 || NameOffset + NameLength * sizeof(WCHAR) > BoundedLength(endAttribute)) return {};
        return { reinterpret_cast<const WCHAR*>(reinterpret_cast<const UCHAR*>(this) + NameOffset), NameLength };
    }

    ULONGLONG NonResidentPhysicalSize(const ATTRIBUTE_RECORD* endAttribute) const noexcept
    {
        const ULONG limit = BoundedLength(endAttribute);
        if (limit < offsetof(ATTRIBUTE_RECORD, Form.Nonresident.Compressed)) return 0;
        return (IsCompressed() || IsSparse()) && Form.Nonresident.CompressionSize > 0 &&
            limit >= sizeof(ATTRIBUTE_RECORD) ?
            Form.Nonresident.Compressed : Form.Nonresident.AllocatedLength;
    }

    ATTRIBUTE_RECORD* next() const noexcept
    {
        return ByteOffset<ATTRIBUTE_RECORD>(const_cast<ATTRIBUTE_RECORD*>(this), RecordLength);
    }

    static constexpr std::pair<ATTRIBUTE_RECORD*, ATTRIBUTE_RECORD*> bounds(FILE_RECORD* FileRecord, auto TotalLength) noexcept
    {
        return {
            ByteOffset<ATTRIBUTE_RECORD>(FileRecord, FileRecord->FirstAttributeOffset),
            ByteOffset<ATTRIBUTE_RECORD>(FileRecord, TotalLength)
        };
    }
};

static ULONGLONG SumAllocatedDataRunBytes(const ATTRIBUTE_RECORD* attr, const ATTRIBUTE_RECORD* endAttribute,
    const ULONG bytesPerCluster) noexcept
{
    const ULONG limit = attr->BoundedLength(endAttribute);
    if (bytesPerCluster == 0 || limit < offsetof(ATTRIBUTE_RECORD, Form.Nonresident.Compressed)) return 0;
    const ULONG offset = attr->Form.Nonresident.DataRunOffset;
    if (offset < offsetof(ATTRIBUTE_RECORD, Form.Nonresident.Compressed) || offset >= limit) return 0;
    const auto* const base = reinterpret_cast<const UCHAR*>(attr);

    const auto* p = base + offset;
    const auto* const end = base + limit;
    const ULONGLONG maxClusters = std::numeric_limits<ULONGLONG>::max() / bytesPerCluster;
    ULONGLONG clusters = 0;
    while (p < end && *p != 0)
    {
        const UCHAR lenBytes = *p & 0x0F;
        const UCHAR offBytes = *p >> 4;
        ++p;
        if (lenBytes == 0 || lenBytes > sizeof(ULONGLONG) || offBytes > sizeof(ULONGLONG) ||
            static_cast<size_t>(end - p) < static_cast<size_t>(lenBytes) + offBytes) break;
        if (offBytes != 0)
        {
            ULONGLONG count = 0;
            for (UCHAR i = 0; i < lenBytes; ++i) count |= static_cast<ULONGLONG>(p[i]) << (i * 8);
            if (count >= maxClusters - clusters) return std::numeric_limits<ULONGLONG>::max();
            clusters += count;
        }
        p += lenBytes + offBytes;
    }
    return clusters * bytesPerCluster;
}

using FILE_NAME = struct FILE_NAME
{
    ULONGLONG ParentDirectory : 48;
    ULONGLONG ParentSequence : 16;
    LONGLONG CreationTime;
    LONGLONG LastModificationTime;
    LONGLONG MftChangeTime;
    LONGLONG LastAccessTime;
    LONGLONG AllocatedLength;
    LONGLONG FileSize;
    ULONG FileAttributes;
    USHORT PackedEaSize;
    USHORT Reserved;
    UCHAR FileNameLength;
    UCHAR Flags;
    WCHAR FileName[1];

    constexpr bool IsShortNameRecord() const noexcept
    {
        return Flags == 0x02;
    }
};

using STANDARD_INFORMATION = struct STANDARD_INFORMATION
{
    FILETIME CreationTime;
    FILETIME LastModificationTime;
    FILETIME MftChangeTime;
    FILETIME LastAccessTime;
    ULONG FileAttributes;
};

static constexpr std::wstring_view s_volumeGuidPrefix = L"\\\\?\\Volume{";

static bool CanLoadNtfs(const CItem* item)
{
    return COptions::UseFastScanEngine && item != nullptr && item->IsScanRoot() &&
        item->IsTypeOrFlag(IT_DRIVE, IT_DIRECTORY) && item->SupportsFilesystemApis() &&
        !item->IsTypeOrFlag(ITF_BASIC, ITF_WSL) && !item->HasUncPath();
}

static std::optional<ULONGLONG> ResolveNtfsIndex(const std::wstring& pathLong, std::wstring* volumePath = nullptr)
{
    const SmartPointer handle(CloseHandle, CreateFileW(pathLong.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION fileInfo = {};
    if (handle == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle, &fileInfo)) return std::nullopt;

    if (volumePath != nullptr)
    {
        wchar_t stackBuf[MAX_PATH];
        DWORD written = GetFinalPathNameByHandleW(handle, stackBuf, static_cast<DWORD>(std::size(stackBuf)), VOLUME_NAME_GUID);
        std::wstring heapBuf;
        std::wstring_view finalPath;
        if (written == 0) return std::nullopt;
        if (written < std::size(stackBuf))
        {
            finalPath = { stackBuf, written };
        }
        else
        {
            heapBuf.resize(written);
            written = GetFinalPathNameByHandleW(handle, heapBuf.data(), written, VOLUME_NAME_GUID);
            if (written == 0 || written >= heapBuf.size()) return std::nullopt;
            finalPath = { heapBuf.data(), written };
        }

        const size_t closeBrace = finalPath.starts_with(s_volumeGuidPrefix) ?
            finalPath.find(L'}', s_volumeGuidPrefix.size()) : std::wstring::npos;
        if (closeBrace == std::wstring::npos) return std::nullopt;
        *volumePath = finalPath.substr(0, closeBrace + 1);
    }

    return ((static_cast<ULONGLONG>(fileInfo.nFileIndexHigh) << 32) | fileInfo.nFileIndexLow) &
        FinderNtfsContext::NtfsRecordMask;
}

std::wstring FinderNtfsContext::GetQueueKey(const CItem* item)
{
    if (!CanLoadNtfs(item)) return {};
    std::wstring volumePath;
    const auto index = ResolveNtfsIndex(item->GetPathLong(), &volumePath);
    if (!index || (*index != NtfsNodeRoot && !COptions::UseFastScanForFolders)) return {};
    return volumePath;
}

bool FinderNtfsContext::LoadRoot(CItem* driveitem, BlockingQueue<CItem*>* queue)
{
    if (!CanLoadNtfs(driveitem) || !m_volumePath.starts_with(s_volumeGuidPrefix)) return false;
    queue->WaitIfSuspended();

    const auto rootIndex = ResolveNtfsIndex(driveitem->GetPathLong());
    if (!rootIndex || (*rootIndex != NtfsNodeRoot && !COptions::UseFastScanForFolders))
    {
        if (IsLoaded()) driveitem->SetFlag(ITF_BASIC);
        return false;
    }

    std::call_once(m_loadOnce, [&]
    {
        const bool loaded = LoadVolume(driveitem, queue);
        if (!loaded)
        {
            m_recordPages.clear();
            m_nameArenas.clear();
            m_parentToChildMap.clear();
            m_rootReference = 0;
            m_reservedBytes = 0;
            m_indexAllocationBytes = 0;
            m_residentFiles = 0;
            m_residentBytes = 0;
        }
        m_isLoaded.store(loaded, std::memory_order_release);
    });

    if (!IsLoaded()) return false;
    const auto page = *rootIndex / RecordsPerPage;
    const auto* records = page < m_recordPages.size() ? m_recordPages[static_cast<size_t>(page)].get() : nullptr;
    if (!records || !(*records)[*rootIndex % RecordsPerPage].IsPresent)
    {
        driveitem->SetFlag(ITF_BASIC);
        return false;
    }

    driveitem->SetIndex(*rootIndex == NtfsNodeRoot ? m_rootReference : *rootIndex);
    if (*rootIndex == NtfsNodeRoot && driveitem->SupportsSpaceItems())
    {
        driveitem->SetSpaceBytes(CItem::SPACE_RESERVED, m_reservedBytes);
        driveitem->SetSpaceBytes(CItem::SPACE_DIRECTORY_INDEXES, m_indexAllocationBytes);
        driveitem->SetMftResidentInfo(m_residentFiles, m_residentBytes);
    }
    return true;
}

bool FinderNtfsContext::LoadVolume(const CItem* driveitem, BlockingQueue<CItem*>* queue)
{
    queue->WaitIfSuspended();

    // Open volume handle with FILE_FLAG_OVERLAPPED for asynchronous I/O
    const SmartPointer volumeHandle(CloseHandle, CreateFile(m_volumePath.c_str(), FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, nullptr));
    if (volumeHandle == INVALID_HANDLE_VALUE) return false;

    // Get volume information
    NTFS_VOLUME_DATA_BUFFER volumeInfo = {};
    ULONG bytesReturned;
    if (!DeviceIoControl(volumeHandle, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &volumeInfo, sizeof(volumeInfo), &bytesReturned, nullptr) ||
        volumeInfo.BytesPerFileRecordSegment == 0) return false;
    m_reservedBytes = static_cast<ULONGLONG>(std::max<LONGLONG>(0, volumeInfo.TotalReserved.QuadPart)) *
        volumeInfo.BytesPerCluster;

    // Get MFT retrieval pointers
    const SmartPointer fileHandle(CloseHandle, CreateFile((m_volumePath + L"\\$MFT::$DATA").c_str(), FILE_READ_ATTRIBUTES | SYNCHRONIZE,
        FILE_SHARE_WRITE | FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_NO_BUFFERING, nullptr));
    if (fileHandle == INVALID_HANDLE_VALUE) return false;

    std::vector<BYTE> dataRunsBuffer(sizeof(RETRIEVAL_POINTERS_BUFFER) + 32 * sizeof(LARGE_INTEGER));
    STARTING_VCN_INPUT_BUFFER input = {};
    bool pointersFetched = false;
    while ((pointersFetched = DeviceIoControl(fileHandle, FSCTL_GET_RETRIEVAL_POINTERS, &input, sizeof(input), dataRunsBuffer.data(),
        static_cast<DWORD>(dataRunsBuffer.size()), &bytesReturned, nullptr)) == 0 && GetLastError() == ERROR_MORE_DATA)
    {
        queue->WaitIfSuspended();
        dataRunsBuffer.resize(dataRunsBuffer.size() * 2);
    }
    if (!pointersFetched)
    {
        return false;
    }

    // Extract data run origins and cluster counts
    RETRIEVAL_POINTERS_BUFFER* retrievalBuffer = ByteOffset<RETRIEVAL_POINTERS_BUFFER>(dataRunsBuffer.data(), 0);
    const std::span extents(retrievalBuffer->Extents, retrievalBuffer->ExtentCount);
    if (extents.size() > std::numeric_limits<USHORT>::max()) return false;
    std::vector<std::tuple<ULONGLONG, LONGLONG, ULONGLONG, ULONGLONG>> dataRuns(extents.size(), {});
    auto vcnStart = retrievalBuffer->StartingVcn.QuadPart;
    for (const auto [i, extent] : std::views::enumerate(extents))
    {
        const auto vcnNext = extent.NextVcn.QuadPart;
        dataRuns[i] = std::make_tuple(
            static_cast<ULONGLONG>(vcnStart),
            extent.Lcn.QuadPart,
            static_cast<ULONGLONG>(vcnNext - vcnStart), 0ull
        );
        vcnStart = vcnNext;
    }

    // Allocate record pages on demand. Only pages crossing run boundaries can have multiple writers.
    const auto recordAt = [&](const ULONGLONG vcn)
    {
        return vcn * volumeInfo.BytesPerCluster / volumeInfo.BytesPerFileRecordSegment;
    };
    const auto totalRecords = recordAt(vcnStart);
    m_recordPages.clear();
    m_recordPages.resize(static_cast<size_t>((totalRecords + RecordsPerPage - 1) / RecordsPerPage));
    for (const auto& run : dataRuns)
    {
        const auto first = recordAt(std::get<0>(run));
        if (first % RecordsPerPage && first < totalRecords) EnsureRecord(static_cast<size_t>(first));
    }
    m_nameArenas.clear();
    m_parentToChildMap.clear();
    m_indexAllocationBytes = 0;
    m_residentFiles = 0;
    m_residentBytes = 0;

    // Each data run owns its extension records, child map, and contiguous filename arena.
    struct RecordPartition
    {
        std::vector<std::pair<ULONGLONG, FileRecordBase>> extensionRecords;
        std::unordered_map<ULONGLONG, std::vector<FileRecordName>> children;
        std::vector<wchar_t> nameArena;
        ULONGLONG indexAllocationBytes = 0;
    };
    std::vector<RecordPartition> partitions(dataRuns.size());
    const auto runIndices = std::views::iota(size_t{}, dataRuns.size());
    ULONGLONG rootReference = 0;
    std::atomic<bool> readFailed = false;
    const auto readRun = [&](const size_t runIndex)
    {
        // Page alignment satisfies FILE_FLAG_NO_BUFFERING for any sector size; pool threads do not retain it
        constexpr size_t bufferSize = 4ull * wds::Mi;
        constexpr size_t bufferAlignment = 4ull * wds::Ki;
        const std::unique_ptr<UCHAR, decltype(&_aligned_free)> buffer(
            static_cast<UCHAR*>(_aligned_malloc(bufferSize, bufferAlignment)), &_aligned_free);
        const SmartPointer event(CloseHandle, CreateEvent(nullptr, false, false, nullptr));
        if (!buffer || event == nullptr)
        {
            readFailed = true;
            return;
        }

        auto& [runVcnStart, clusterStart, clusterCount, bytesReadFromRun] = dataRuns[runIndex];
        auto& partition = partitions[runIndex];
        partition.nameArena.reserve(static_cast<size_t>(std::min<ULONGLONG>(recordAt(clusterCount), 65536) * 16));

        // Enumerate over the data run in buffer-sized chunks
        ULONGLONG bytesToRead = clusterCount * volumeInfo.BytesPerCluster - bytesReadFromRun;
        LARGE_INTEGER fileOffset{ .QuadPart = static_cast<LONGLONG>(
            clusterStart * volumeInfo.BytesPerCluster + bytesReadFromRun) };
        const ULONGLONG mftRunOffset = runVcnStart * volumeInfo.BytesPerCluster;
        ULONG bytesRead = 0;
        for (; bytesToRead > 0;
            bytesReadFromRun += bytesRead, bytesToRead -= bytesRead, fileOffset.QuadPart += bytesRead)
        {
            if (readFailed || queue->IsPauseOrCancelRequested()) return;

            // Animate pacman
            driveitem->UpwardDrivePacman();

            // Issue asynchronous read at fileOffset and poll for pause/cancellation
            bytesRead = 0;
            const ULONG bytesThisRead = static_cast<ULONG>(std::min<ULONGLONG>(bytesToRead, bufferSize));
            OVERLAPPED overlapped = { .Offset = fileOffset.LowPart, .OffsetHigh = static_cast<DWORD>(fileOffset.HighPart), .hEvent = event };
            if (ReadFile(volumeHandle, buffer.get(), bytesThisRead, &bytesRead, &overlapped) == 0)
            {
                if (GetLastError() != ERROR_IO_PENDING)
                {
                    readFailed = true;
                    return;
                }

                DWORD waitResult;
                while ((waitResult = WaitForSingleObject(event, 50)) == WAIT_TIMEOUT)
                {
                    if (readFailed || queue->IsPauseOrCancelRequested()) break;
                }
                if (waitResult != WAIT_OBJECT_0) CancelIoEx(volumeHandle, &overlapped);
                if (!GetOverlappedResult(volumeHandle, &overlapped, &bytesRead, true))
                {
                    if (!queue->IsPauseOrCancelRequested()) readFailed = true;
                    return;
                }
            }
            if (bytesRead == 0)
            {
                readFailed = true;
                return;
            }

            for (ULONG offset = 0; offset + volumeInfo.BytesPerFileRecordSegment <= bytesRead; offset += volumeInfo.BytesPerFileRecordSegment)
            {
                // Process MFT record inline
                const auto fileRecord = ByteOffset<FILE_RECORD>(buffer.get(), offset);

                // Bounds check for fixup array access
                constexpr auto MFT_RECORD_SECTOR_SIZE = 512u;
                if (!fileRecord->IsValid() ||
                    fileRecord->UsaCount != volumeInfo.BytesPerFileRecordSegment / MFT_RECORD_SECTOR_SIZE + 1 ||
                    fileRecord->UsaOffset < offsetof(FILE_RECORD, SegmentNumberHighPart) ||
                    fileRecord->UsaOffset % sizeof(USHORT) != 0 ||
                    fileRecord->UsaOffset + sizeof(USHORT) * fileRecord->UsaCount >
                        volumeInfo.BytesPerFileRecordSegment ||
                    fileRecord->FirstAttributeOffset >= volumeInfo.BytesPerFileRecordSegment) continue;

                // Apply fixup (NTFS MFTs always have a 512 byte sector size)
                constexpr auto wordsPerSector = MFT_RECORD_SECTOR_SIZE / sizeof(USHORT);
                const auto recordWords = reinterpret_cast<PUSHORT>(ByteOffset<UCHAR>(buffer.get(), offset));
                bool skipRecord = false;
                if (fileRecord->UsaCount > 0)
                {
                    const std::span fixupSpan(ByteOffset<USHORT>(fileRecord, fileRecord->UsaOffset), fileRecord->UsaCount);
                    const auto usn = fixupSpan[0];
                    for (const auto [idx, fixup] : std::views::enumerate(fixupSpan.subspan(1)))
                    {
                        const auto sectorEnd = recordWords + (idx + 1) * wordsPerSector - 1;
                        if (*sectorEnd == usn) *sectorEnd = fixup;
                        else { skipRecord = true; break; }
                    }
                }

                // Skip if corrupt record detected
                if (skipRecord) [[unlikely]] continue;

                // Only process records that have valid headers and are in use
                if (!fileRecord->IsValid() || !fileRecord->IsInUse()) continue;
                const auto currentRecord = (mftRunOffset + bytesReadFromRun + offset) / volumeInfo.BytesPerFileRecordSegment;
                const bool isExtensionRecord = fileRecord->BaseFileRecordNumber > 0;
                const auto baseRecordIndex = isExtensionRecord ? fileRecord->BaseFileRecordNumber : currentRecord;
                const ULONGLONG baseRecordSequence = isExtensionRecord ?
                    fileRecord->BaseFileRecordSequence : fileRecord->SequenceNumber;
                const auto baseFileReference = baseRecordIndex | (baseRecordSequence << 48);

                // Only the run containing the root record supplies its full identity for cleanup checks.
                if (currentRecord == NtfsNodeRoot && !isExtensionRecord && fileRecord->IsDirectory())
                    rootReference = baseFileReference;

                // Primary records fill their own slot while extension records are merged after all runs finish
                FileRecordBase localRecord{};
                const bool isPrimary = !isExtensionRecord && currentRecord < totalRecords;
                FileRecordBase& baseRecord = isPrimary ?
                    EnsureRecord(static_cast<size_t>(currentRecord)) : localRecord;
                baseRecord.IsPresent = true;

                for (auto [curAttribute, endAttribute] = ATTRIBUTE_RECORD::bounds(fileRecord, volumeInfo.BytesPerFileRecordSegment); curAttribute <
                    endAttribute && curAttribute->TypeCode != AttributeEnd && curAttribute->RecordLength > 0; curAttribute = curAttribute->next())
                {
                    if (curAttribute->TypeCode == AttributeStandardInformation)
                    {
                        if (curAttribute->IsNonResident()) continue;
                        const auto si = ByteOffset<STANDARD_INFORMATION>(curAttribute, curAttribute->Form.Resident.ValueOffset);
                        baseRecord.HasStandardInfo = true;
                        baseRecord.LastModifiedTime = si->LastModificationTime;
                        baseRecord.Attributes |= si->FileAttributes;
                        if (fileRecord->IsDirectory()) baseRecord.Attributes |= FILE_ATTRIBUTE_DIRECTORY;
                        if (baseRecord.Attributes == 0) baseRecord.Attributes = FILE_ATTRIBUTE_NORMAL;
                    }
                    else if (curAttribute->TypeCode == AttributeFileName)
                    {
                        if (curAttribute->IsNonResident()) continue;
                        const auto fn = ByteOffset<FILE_NAME>(curAttribute, curAttribute->Form.Resident.ValueOffset);

                        // FileName is not null-terminated so compare by length and characters
                        if (fn->IsShortNameRecord() ||
                            (fn->FileNameLength == 1 && fn->FileName[0] == L'.') ||
                            (fn->FileNameLength == 2 && fn->FileName[0] == L'.' && fn->FileName[1] == L'.')) continue;

                        const ULONG nameOffset = static_cast<ULONG>(partition.nameArena.size());
                        partition.nameArena.append_range(std::wstring_view(fn->FileName, fn->FileNameLength));
                        auto& children = partition.children.try_emplace(fn->ParentDirectory).first->second;
                        children.emplace_back(baseFileReference, nameOffset, fn->FileNameLength, static_cast<USHORT>(runIndex));
                    }
                    else if (curAttribute->TypeCode == AttributeData)
                    {
                        // Named data streams
                        if (curAttribute->NameLength > 0)
                        {
                            const std::wstring_view name = curAttribute->NameView(endAttribute);
                            if (name.empty()) continue;

                            // WofCompressedData: correct physical size for WOF-compressed files
                            if (name == L"WofCompressedData")
                            {
                                if (!curAttribute->IsNonResident() || curAttribute->Form.Nonresident.LowestVcn == 0)
                                {
                                    baseRecord.PhysicalSize = curAttribute->IsNonResident() ?
                                        curAttribute->Form.Nonresident.AllocatedLength : 0;
                                    baseRecord.HasWofData = true;
                                    baseRecord.HasResidentData = !curAttribute->IsNonResident() && curAttribute->Form.Resident.ValueLength > 0;
                                }
                                continue;
                            }

                            // $BadClus:$Bad spans the full volume via sparse data runs without setting the sparse flag.
                            if (baseRecordIndex == NtfsNodeBadClus && name == L"$Bad")
                            {
                                if (curAttribute->IsNonResident())
                                    baseRecord.NamedPhysicalSize += SumAllocatedDataRunBytes(curAttribute, endAttribute, volumeInfo.BytesPerCluster);
                                continue;
                            }

                            // Dropbox (and compatible tools) set this stream to mark items as ignored
                            if (COptions::ExcludeDropboxIgnored && name == L"com.dropbox.ignored" &&
                                (!curAttribute->IsNonResident() || curAttribute->Form.Nonresident.LowestVcn == 0))
                            {
                                baseRecord.HasIgnoredStream = (curAttribute->IsNonResident() ?
                                    curAttribute->Form.Nonresident.FileSize : curAttribute->Form.Resident.ValueLength) != 0;
                            }

                            if (curAttribute->IsNonResident() && curAttribute->Form.Nonresident.LowestVcn == 0)
                            {
                                baseRecord.NamedPhysicalSize += curAttribute->NonResidentPhysicalSize(endAttribute);
                            }

                            continue;
                        }

                        // Default stream processing
                        if (curAttribute->IsNonResident())
                        {
                            if (curAttribute->Form.Nonresident.LowestVcn != 0) continue;
                            baseRecord.HasData = true;
                            baseRecord.LogicalSize = curAttribute->Form.Nonresident.FileSize;

                            if (!baseRecord.HasWofData) baseRecord.HasResidentData = false;
                            if (const ULONGLONG physSize = curAttribute->NonResidentPhysicalSize(endAttribute);
                                !baseRecord.HasWofData && physSize > 0)
                            {
                                baseRecord.PhysicalSize = physSize;
                            }
                        }
                        else
                        {
                            baseRecord.HasData = true;
                            baseRecord.LogicalSize = curAttribute->Form.Resident.ValueLength;
                            if (!baseRecord.HasWofData)
                            {
                                baseRecord.PhysicalSize = 0;
                                baseRecord.HasResidentData = curAttribute->Form.Resident.ValueLength > 0;
                            }
                        }
                    }
                    else if (curAttribute->TypeCode == AttributeIndexAllocation ||
                        curAttribute->TypeCode == AttributeBitmap)
                    {
                        if (!curAttribute->IsNonResident() || curAttribute->Form.Nonresident.LowestVcn != 0) continue;
                        if (curAttribute->TypeCode == AttributeBitmap && curAttribute->NameView(endAttribute) != L"$I30") continue;
                        partition.indexAllocationBytes += curAttribute->NonResidentPhysicalSize(endAttribute);
                    }
                    else if (curAttribute->TypeCode == AttributeReparsePoint)
                    {
                        if (curAttribute->IsNonResident()) continue;
                        const auto fn = ByteOffset<Finder::REPARSE_DATA_BUFFER>(curAttribute, curAttribute->Form.Resident.ValueOffset);
                        baseRecord.ReparsePointTag = fn->ReparseTag;

                        // Treat WOF files as compressed
                        if (fn->ReparseTag == IO_REPARSE_TAG_WOF)
                        {
                            baseRecord.Attributes |= FILE_ATTRIBUTE_COMPRESSED;
                        }

                        if (Finder::IsJunction(*fn))
                        {
                            baseRecord.ReparsePointTag = IO_REPARSE_TAG_JUNCTION_POINT;
                        }
                    }
                }

                if (!isPrimary) partition.extensionRecords.emplace_back(baseRecordIndex, localRecord);
            }
        }
    };

    // Concurrent reads of separate runs make rotational drives seek between them, so those read the runs in order
    STORAGE_PROPERTY_QUERY seekPenaltyQuery{ .PropertyId = StorageDeviceSeekPenaltyProperty, .QueryType = PropertyStandardQuery };
    DEVICE_SEEK_PENALTY_DESCRIPTOR seekPenalty{};
    const bool readRunsInOrder = DeviceIoControl(volumeHandle, IOCTL_STORAGE_QUERY_PROPERTY, &seekPenaltyQuery,
        sizeof(seekPenaltyQuery), &seekPenalty, sizeof(seekPenalty), &bytesReturned, nullptr) && seekPenalty.IncursSeekPenalty;

    // Sort runs by disk position so a fragmented MFT is read in one pass instead of seeking back and forth
    auto diskOrder = runIndices | std::ranges::to<std::vector>();
    std::ranges::sort(diskOrder, {}, [&](const size_t i) { return std::get<1>(dataRuns[i]); });
    do
    {
        if (readRunsInOrder) std::ranges::for_each(diskOrder, readRun);
        else std::for_each(std::execution::par, runIndices.begin(), runIndices.end(), readRun);
        // Only the registered worker reports idle after all parallel reads have drained.
        queue->WaitIfSuspended();
        if (readFailed)
        {
            VTRACE(L"ERROR: Failed to read MFT data.");
            return false;
        }
    }
    while (std::ranges::any_of(dataRuns, [&](const auto& run)
    {
        return std::get<3>(run) < std::get<2>(run) * volumeInfo.BytesPerCluster;
    }));

    // Adopt the first run's child map outright, since an unfragmented MFT has no other runs to combine.
    m_nameArenas.resize(partitions.size());
    if (!partitions.empty())
    {
        m_parentToChildMap.swap(partitions.front().children);
    }

    // Merge extension records into the flat MFT record table and combine child maps.
    for (auto [i, partition] : std::views::enumerate(partitions))
    {
        m_nameArenas[i] = std::move(partition.nameArena);
        m_indexAllocationBytes += partition.indexAllocationBytes;

        for (const auto& [index, record] : partition.extensionRecords)
        {
            if (index >= totalRecords) continue;
            auto& merged = EnsureRecord(static_cast<size_t>(index));
            if (record.HasStandardInfo) merged.LastModifiedTime = record.LastModifiedTime;
            if (record.HasData) merged.LogicalSize = record.LogicalSize;
            if (record.HasWofData || !merged.HasWofData && record.HasData)
            {
                merged.PhysicalSize = record.PhysicalSize;
                merged.HasResidentData = record.HasResidentData;
            }
            merged.NamedPhysicalSize += record.NamedPhysicalSize;
            merged.Attributes |= record.Attributes;
            if (record.ReparsePointTag != 0) merged.ReparsePointTag = record.ReparsePointTag;
            merged.HasIgnoredStream |= record.HasIgnoredStream;
            merged.HasWofData |= record.HasWofData;
            merged.HasData |= record.HasData;
            merged.HasStandardInfo |= record.HasStandardInfo;
            merged.IsPresent = true;
        }

        m_parentToChildMap.merge(partition.children);
        for (auto& [index, children] : partition.children)
        {
            auto& merged = m_parentToChildMap.at(index);
            merged.append_range(children | std::views::as_rvalue);
        }

        // Release each run's storage as soon as it has been combined.
        partition = {};
    }

    for (const auto& page : m_recordPages)
    {
        if (!page) continue;
        for (const auto& rec : *page)
        {
            if (rec.IsPresent && rec.HasResidentData &&
                (rec.Attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && rec.LogicalSize > 0)
            {
                ++m_residentFiles;
                m_residentBytes += rec.LogicalSize;
            }
        }
    }

    // Verify volume root record and its child list exist
    if (!rootReference || !m_parentToChildMap.contains(NtfsNodeRoot)) return false;
    m_rootReference = rootReference;
    return true;
}

bool FinderNtfs::FindNext()
{
    // Retain healthy entries when an indexed child has no usable file record.
    while (m_recordIterator != m_recordIteratorEnd)
    {
        m_currentRecordName = &(*m_recordIterator++);
        m_index = m_currentRecordName->FileReference & FinderNtfsContext::NtfsRecordMask;
        constexpr auto count = FinderNtfsContext::RecordsPerPage;
        const auto page = m_index / count;
        const auto& pages = m_master->m_recordPages;
        auto* records = page < pages.size() ? pages[static_cast<size_t>(page)].get() : nullptr;
        if (!records || !(*records)[m_index % count].IsPresent)
        {
            if (m_result.error.empty())
                m_result = { ScanOutcome::Partial, GetFilePath() + L": " + TranslateError(ERROR_INVALID_DATA) };
            continue;
        }
        m_currentRecord = &(*records)[m_index % count];
        return true;
    }
    return false;
}

bool FinderNtfs::FindFile(const CItem* item)
{
    m_base = item->GetPath();
    m_result = { ScanOutcome::Complete, {} };
    const auto result = m_master->m_parentToChildMap.find(item->GetIndex() & FinderNtfsContext::NtfsRecordMask);
    if (result == m_master->m_parentToChildMap.end()) return false;
    m_recordIteratorEnd = result->second.end();
    m_recordIterator = result->second.begin();
    return FindNext();
}

std::wstring FinderNtfs::GetFilePath() const
{
    // Get full path to folder or file
    std::wstring path = m_base;
    if (!path.ends_with(L'\\')) path += L'\\';
    path += GetFileName();

    // Strip special dos chars
    if (path.starts_with(s_dosUNCPath)) return L"\\\\" + path.substr(s_dosUNCPath.length());
    if (path.starts_with(s_dosPath)) return path.substr(s_dosPath.length());
    return path;
}
