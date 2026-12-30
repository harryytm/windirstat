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
    ~CFileDupeControl() override { delete m_folderTree.root; delete m_rootItem; m_singleton = nullptr; }
    bool GetAscendingDefault(int column) override;
    static CFileDupeControl* Get() { return m_singleton; }
    CItemDupe* GetRootItem() const { return m_rootItem; }
    bool IsGroupByFolder() const { return m_groupByFolder; }
    void SetGroupByFolder(bool enable);
    bool IsFolderFilterActive() const { return m_groupByFolder && !m_folderTree.filter.items.empty(); }
    struct FolderFilterStats
    {
        ULONG files = 0;
        ULONG groups = 0;
        ULONGLONG sizePhysical = 0;
        ULONGLONG sizeLogical = 0;
    };
    std::pair<const FolderFilterStats*, ULONG> GetFolderFilterStats(const CItem* folder) const;
    bool IsViewFiltered() const { return IsFolderFilterActive() || HasGroupFilter(); }
    bool HasSelectableDuplicateNode();
    void SelectDuplicateCopies();
    void ToggleFolderFilter();
    void RefreshViewFilter();
    void UpdateColumns();
    void UpdateColumnHeaders() override { CWdsListControl::UpdateColumnHeaders(); UpdateColumns(); }
    void MarkFolderTreeDirty() { m_folderTree.dirty = true; }
    CItemDupe* GetDuplicateGroup(const CItem* item) const;
    bool HasPartiallyDuplicatedFolderSelection();
    void ProcessDuplicate(CItem* item, BlockingQueue<CItem*>* queue);
    void RemoveItems(std::span<CItem* const> items, bool deferFolderRebuild = false);
    void SortItems() override;
    void AfterDeleteAllItems() override;
    size_t GetDuplicateCount(const CItem* item) const;
    bool SelectDuplicateItem(const CItem* item, bool filterInFolderMode = false);
    std::vector<CItemDupe*> GetVerifiableSelectedGroups();
    void VerifyDuplicateGroups(std::span<CItemDupe* const> groups, CWnd* parent);

private:
    int GetHardlinkSubitem() const override { return COL_ITEMDUP_SIZE_PHYSICAL; }
    int GetDuplicateLinkSubitem() const override { return m_groupByFolder ? COL_ITEMDUP_SIZE_LOGICAL : -1; }
    bool IsColumnAvailable(const int subitem) const override { return subitem != COL_ITEMDUP_PERCENT || m_groupByFolder; }
    std::vector<CWdsListItem*> GetTreeChildren(CTreeListItem* item) override;
    bool HasVisibleChildren(const CTreeListItem* item) const override;
    bool OnEscapeKey() override;
    using HashKey = std::pair<ULONGLONG, std::vector<BYTE>>;
    struct HashBucket
    {
        std::vector<CItem*> items;
        bool cached = false;
    };
    using HashTracker = std::map<HashKey, HashBucket>;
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

    CItemDupe* PublishMatch(const HashKey& key, std::span<CItem* const> items, bool sampled, bool cached = false);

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

    struct FilterMatchState
    {
        std::unordered_set<const CItem*> items;
        std::unordered_set<const CItem*> selection;
        std::unordered_map<const CItem*, FolderFilterStats> stats;
        ULONG groupTotal = 0;
    };

    struct FolderTreeState
    {
        CItemDupe* root = nullptr;
        std::unordered_map<CItem*, CItemDupe*> nodes;
        std::unordered_map<InodeKey, CItem*, InodeKeyHash> inodes;
        std::unordered_map<InodeKey, std::vector<CItem*>, InodeKeyHash> extraInodes;
        FilterMatchState filter;
        bool dirty = true;

        bool NeedsRebuild() const noexcept { return root == nullptr || dirty; }
        void ClearTree()
        {
            delete root;
            root = nullptr;
            nodes.clear();
            inodes.clear();
            extraInodes.clear();
            dirty = true;
        }
        void ClearAll()
        {
            filter = {};
            ClearTree();
        }
    };

    struct SelectedDuplicateGroups
    {
        CItem* focusedItem = nullptr;
        std::vector<CItem*> selectedFolders;
        std::vector<CItem*> selectedFiles;
        std::unordered_set<CItemDupe*> folderGroups;
        std::unordered_set<CItemDupe*> fileGroups;
    };

    static InodeKey MakeInodeKey(const CItem* item) noexcept;
    static void RecordFilteredGroup(CItemDupe* group, FilterMatchState& state,
        std::unordered_set<const CItem*>& groupAncestors);
    void SavePercentColumnWidth();
    static unsigned int HeavyWorkersFor(StorageMedia media) noexcept;
    void DrainPendingAdds();
    bool EnsureFolderTreeReady();
    void NotifyViewStateChanged();
    void AddFilesToFolderTree(std::span<CItem* const> files, bool publishVisible);
    void RebuildFolderTree();
    void ExpandNodeQuiet(CItemDupe* node);
    void DisplayRoot(bool rebuildFolderTree, const std::unordered_set<const CItem*>& expandedFolders, std::span<CItem* const> selectedItems, bool sort = true);
    void SelectResolvedTargets(std::span<CItem* const> selectedItems, bool sort = true);
    std::vector<CTreeListItem*> ExpandSelectionTargets(std::span<CItem* const> selectedItems);
    std::unordered_set<const CItem*> CollectExpandedFolders() const;
    bool HasGroupFilter() const noexcept { return COptions::HideZeroByteDuplicates || COptions::HideHardlinkDuplicates; }
    bool IsGroupHidden(CItemDupe* group) const;
    bool IsVisibleInFilter(CItemDupe* node) const;
    void RebuildFilterAncestors();
    void ClearFolderFilter();
    void ApplyFolderFilter(const SelectedDuplicateGroups& selected);
    SelectedDuplicateGroups CollectSelectedGroups(bool visibleOnly = false);

    inline static CFileDupeControl* m_singleton = nullptr;
    CItemDupe* m_rootItem = nullptr;
    FolderTreeState m_folderTree;
    bool m_groupByFolder = COptions::GroupDuplicatesByFolder;
    bool m_sampleLargeFiles = COptions::SampleLargeFiles;
    uint32_t m_sampleLargeFileCount = static_cast<uint32_t>(COptions::SampleLargeFilesCount.Obj());
    std::atomic<bool> m_showCloudWarningOnThisScan = false;

};
