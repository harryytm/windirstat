// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "ItemDupe.h"
#include "TreeListControl.h"

class CFileDupeControl final : public CTreeListControl
{
public:
    CFileDupeControl();
    ~CFileDupeControl() override { m_singleton = nullptr; }
    bool GetAscendingDefault(int column) override;
    static CFileDupeControl* Get() { return m_singleton; }
    CItemDupe* GetRootItem() const { return m_rootItem; }
    void ProcessDuplicate(CItem* item, BlockingQueue<CItem*>* queue);
    void RemoveItems(std::span<CItem* const> items);
    void SortItems() override;
    void AfterDeleteAllItems() override;
    size_t GetDuplicateCount(const CItem* item) const;
    void SelectDuplicateItem(const CItem* item);
    std::vector<CItemDupe*> GetVerifiableSelectedGroups();
    void VerifyDuplicateGroups(std::span<CItemDupe* const> groups, CWnd* parent);

    auto GetDuplicateGroups() const { return m_childTracker | std::views::values; }

private:
    using HashKey = std::pair<ULONGLONG, std::vector<BYTE>>;
    using HashTracker = std::map<HashKey, std::vector<CItem*>>;
    std::mutex m_trackerMutex;
    std::map<ULONGLONG, std::vector<CItem*>> m_sizeTracker;
    std::array<HashTracker, 3> m_hashTrackers;
    std::vector<std::pair<CItem*, size_t>> m_pendingHashes;

    mutable std::mutex m_nodeTrackerMutex;
    std::map<HashKey, CItemDupe*> m_nodeTracker;
    std::map<CItemDupe*, std::set<CItem*>> m_childTracker;
    std::unordered_map<const CItem*, CItemDupe*> m_itemToGroup;

    SingleConsumerQueue<std::pair<CItemDupe*, CItemDupe*>> m_pendingListAdds;

    static constexpr ULONGLONG HashThreshold(const ITEMTYPE hashLevel)
    {
        return
            hashLevel == ITHASH_SMALL ? 64ull * wds::Ki :
            hashLevel == ITHASH_MEDIUM ? wds::Mi : std::numeric_limits<ULONGLONG>::max();
    }

    CItemDupe* PublishMatch(const HashKey& key, std::span<CItem* const> items, bool sampled);

    inline static CFileDupeControl* m_singleton = nullptr;
    CItemDupe* m_rootItem = nullptr;
    bool m_sampleLargeFiles = COptions::SampleLargeFiles;
    uint32_t m_sampleLargeFileCount = static_cast<uint32_t>(COptions::SampleLargeFilesCount.Obj());
    std::atomic<bool> m_showCloudWarningOnThisScan{ COptions::ShowDupeDetectionCloudLinksWarning.Obj() };

};
