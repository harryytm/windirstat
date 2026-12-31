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
    ~CFileDupeControl() override { delete m_folderRoot; delete m_rootItem; m_singleton = nullptr; }
    bool GetAscendingDefault(int column) override;
    static CFileDupeControl* Get() { return m_singleton; }
    CItemDupe* GetRootItem() const { return m_rootItem; }
    bool IsGroupByFolder() const { return m_groupByFolder; }
    void SetGroupByFolder(bool enable);
    void UpdateNameColumnHeader();
    void UpdateColumnHeaders() override { CWdsListControl::UpdateColumnHeaders(); UpdateNameColumnHeader(); }
    void MarkFolderTreeDirty() { m_folderTreeDirty = true; }
    CItemDupe* GetDuplicateGroup(const CItem* item) const;
    bool HasPartiallyDuplicatedFolderSelection();
    void ProcessDuplicate(CItem* item, BlockingQueue<CItem*>* queue);
    void RemoveItems(std::span<CItem* const> items, bool deferFolderRebuild = false);
    void SortItems() override;
    void AfterDeleteAllItems() override;
    size_t GetDuplicateCount(const CItem* item) const;
    bool SelectDuplicateItem(const CItem* item);
    std::vector<CItemDupe*> GetVerifiableSelectedGroups();
    void VerifyDuplicateGroups(std::span<CItemDupe* const> groups, CWnd* parent);

private:
    int GetHardlinkSubitem() const override { return COL_ITEMDUP_SIZE_PHYSICAL; }
    int GetDuplicateLinkSubitem() const override { return m_groupByFolder ? COL_ITEMDUP_SIZE_LOGICAL : -1; }
    using HashKey = std::pair<ULONGLONG, std::vector<BYTE>>;
    using HashTracker = std::map<HashKey, std::vector<CItem*>>;
    std::mutex m_trackerMutex;
    std::map<ULONGLONG, std::vector<CItem*>> m_sizeTracker;
    std::array<HashTracker, 3> m_hashTrackers;
    std::vector<std::pair<CItem*, size_t>> m_pendingHashes;

    mutable std::mutex m_nodeTrackerMutex;
    std::map<HashKey, CItemDupe*> m_nodeTracker;
    std::unordered_map<const CItem*, CItemDupe*> m_itemToGroup;
    std::unordered_map<CItemDupe*, size_t> m_groupCounts;

    SingleConsumerQueue<std::pair<CItemDupe*, CItemDupe*>> m_pendingListAdds;

    static constexpr ULONGLONG HashThreshold(const ITEMTYPE hashLevel)
    {
        return
            hashLevel == ITHASH_SMALL ? 4ull * wds::Ki :
            hashLevel == ITHASH_MEDIUM ? wds::Mi : std::numeric_limits<ULONGLONG>::max();
    }

    CItemDupe* PublishMatch(const HashKey& key, std::span<CItem* const> items, bool sampled);

    struct InodeKey
    {
        const CItem* vol = nullptr;
        ULONGLONG idx = 0;
        bool operator==(const InodeKey&) const noexcept = default;
    };

    struct InodeKeyHash
    {
        size_t operator()(const InodeKey& k) const noexcept;
    };

    static InodeKey MakeInodeKey(const CItem* item) noexcept;
    void DrainPendingAdds();
    void ClearFolderTree();
    void AddFilesToFolderTree(std::span<CItem* const> files, bool publishVisible);
    void RebuildFolderTree();
    void ExpandNodeQuiet(CItemDupe* node);
    void DisplayRoot(bool rebuildFolderTree, const std::unordered_set<const CItem*>& expandedFolders, std::span<CItem* const> selectedItems, bool sort = true);
    std::vector<CTreeListItem*> ExpandSelectionTargets(std::span<CItem* const> selectedItems);
    std::unordered_set<const CItem*> CollectExpandedFolders() const;

    inline static CFileDupeControl* m_singleton = nullptr;
    CItemDupe* m_rootItem = nullptr;
    CItemDupe* m_folderRoot = nullptr;
    std::unordered_map<CItem*, CItemDupe*> m_folderNodes;
    std::unordered_map<InodeKey, CItem*, InodeKeyHash> m_folderInodes;
    std::unordered_map<InodeKey, std::vector<CItem*>, InodeKeyHash> m_folderExtraInodes;
    bool m_groupByFolder = COptions::GroupDuplicatesByFolder;
    bool m_folderTreeDirty = true;
    bool m_sampleLargeFiles = COptions::SampleLargeFiles;
    std::atomic<bool> m_showCloudWarningOnThisScan = false;

};
