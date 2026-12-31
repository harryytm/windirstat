// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "Finder.h"

template <typename T>
class BlockingQueue;

class FinderArchive final : public Finder
{
public:
    struct Entry
    {
        std::wstring path;
        ULONGLONG sizePhysical = 0;
        ULONGLONG sizeLogical = 0;
        FILETIME lastWrite{};
        DWORD attributes = FILE_ATTRIBUTE_NORMAL;
    };

    explicit FinderArchive(BlockingQueue<CItem*>* queue = nullptr) noexcept : m_queue(queue) {}

    static constexpr LPCWSTR SupportedExtensions = L".zip, .tar, .tar.gz, .tgz, .gz, .cab";

    static bool IsArchiveName(std::wstring_view name) noexcept;
    static bool IsArchivePath(std::wstring_view path) noexcept;
    static bool IsArchiveFile(std::wstring_view path);
    static bool IsValidArchive(std::wstring_view path);

    bool FindFile(const CItem* item) override;
    bool FindNext() override;
    DWORD GetAttributes() const override
    {
        return m_entries[m_index].attributes;
    }
    ULONGLONG GetFileSizePhysical() const override
    {
        return m_entries[m_index].sizePhysical;
    }
    ULONGLONG GetFileSizeLogical() const override
    {
        return m_entries[m_index].sizeLogical;
    }
    FILETIME GetLastWriteTime() const override
    {
        return m_entries[m_index].lastWrite;
    }
    std::wstring GetFilePath() const override;
    std::wstring_view GetFileName() const override { return m_entryName; }
    const ScanResult& GetResult() const noexcept override { return m_result; }

    std::wstring_view GetRelativePath() const noexcept { return m_entries[m_index].path; }
    void SetEntryName(std::wstring_view name) noexcept { m_entryName = name; }
    ULONGLONG GetOverheadPhysical() const noexcept { return m_overheadPhysical; }

private:
    std::vector<Entry> m_entries;
    size_t m_index = 0;
    std::wstring m_containerPath;
    std::wstring_view m_entryName;
    ULONGLONG m_overheadPhysical = 0;
    ScanResult m_result;
    BlockingQueue<CItem*>* m_queue = nullptr;
};
