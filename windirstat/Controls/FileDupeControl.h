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
    ~CFileDupeControl() override;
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
    static void StartHashing();
    static int FinalizeHashing(int stopReason);
    static void SuspendHashing();
    static void ResumeHashing();
    static void CancelHashing(int stopReason);
    struct HashProgressSnapshot
    {
        size_t heavyRemaining = 0;
        size_t heavyFilesDone = 0;
        size_t heavyFilesTotal = 0;
        ULONGLONG heavyBytesDone = 0;
        ULONGLONG heavyBytesTotal = 0;
        ULONGLONG heavyStartTick = 0;
    };
    static bool HasPendingHashes() noexcept;
    static HashProgressSnapshot GetHashProgressSnapshot() noexcept;
    static void DeferProgressBatch(std::span<CItem* const> items) noexcept;
    static ULONGLONG AdjustProgressPos(ULONGLONG rawPos, ULONGLONG prevPos) noexcept;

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
    struct PendingEntry
    {
        CItem* item = nullptr;
        CItem* owner = nullptr;
        size_t level = 0;
    };
    std::deque<PendingEntry> m_pendingHashes;

    mutable std::mutex m_nodeTrackerMutex;
    std::map<HashKey, CItemDupe*> m_nodeTracker;
    std::unordered_map<const CItem*, CItemDupe*> m_itemToGroup;
    std::unordered_map<CItemDupe*, size_t> m_groupCounts;

    SingleConsumerQueue<std::pair<CItemDupe*, CItemDupe*>> m_pendingListAdds;

    static constexpr ULONGLONG HashThreshold(const ITEMTYPE hashLevel)
    {
        return
            hashLevel == ITHASH_SMALL ? 64ull * wds::Ki :
            hashLevel == ITHASH_MEDIUM ? wds::Mi : std::numeric_limits<ULONGLONG>::max();
    }

    static constexpr ULONGLONG HeavyThresholdBytes = 16ull * wds::Mi;
    static constexpr ULONGLONG SampleThresholdBytes = 64ull * wds::Mi;

    struct InodeKey
    {
        const CItem* vol = nullptr;
        ULONGLONG idx = 0;
        ULONGLONG size = 0;
        size_t level = 0;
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

    struct InodeHash
    {
        bool done = false;
        bool cached = false;
        HashTracker::value_type* entry = nullptr; // nullptr when done => unreadable (ITHASH_SKIP)
        std::vector<CItem*> waiters;
    };

    struct MediumEntry
    {
        CItem* item = nullptr;
        CItem* owner = nullptr;
        ULONGLONG bytes = 0;
    };

    struct HeavyEntry
    {
        CItem* item = nullptr;
        CItem* owner = nullptr;
        bool done = false;
    };

    static InodeKey MakeInodeKey(const CItem* item, ULONGLONG size, size_t level) noexcept;
    static void RecordFilteredGroup(CItemDupe* group, FilterMatchState& state,
        std::unordered_set<const CItem*>& groupAncestors);
    void SavePercentColumnWidth();
    static unsigned int HeavyWorkersFor(StorageMedia media) noexcept;
    static CItem* AcquireReadJob(CItem* item, bool reopenDone) noexcept;
    static void ReleaseReadJob(CItem* owner);
    static void MarkFolderCancelled(CItem* item);
    static void SetHashingSuspended(bool suspended);
    void HashItem(CItem* item, size_t level, BlockingQueue<CItem*>* queue, std::atomic<ULONGLONG>* hashedBytesOut = nullptr);
    void EnqueueHashLocked(CItem* item, size_t level, ULONGLONG size);
    int RunHeavyHashing(std::vector<HeavyEntry>& heavy, int stopReason);
    CItemDupe* PublishMatch(const HashKey& key, std::span<CItem* const> items, bool sampled, bool cached = false);
    void ReleaseDeferredLocked(const CItem* item) noexcept;
    void ClearDeferredLocked() noexcept;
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

    std::vector<MediumEntry> m_mediumHashes;
    std::vector<HeavyEntry> m_heavyHashes;
    std::vector<CItem*> m_cancelledOwners;
    std::unordered_map<InodeKey, InodeHash, InodeKeyHash> m_inodeHashes;

    std::mutex m_heavyMutex;
    std::vector<std::shared_ptr<BlockingQueue<CItem*>>> m_heavyQueues;
    std::atomic<bool> m_hashingActive = false;
    std::atomic<bool> m_heavySuspended = false;
    std::atomic<bool> m_heavyCancelled = false;
    std::atomic<size_t> m_heavyRemaining = 0;
    std::atomic<size_t> m_heavyFilesDone = 0;
    std::atomic<size_t> m_heavyFilesTotal = 0;
    std::atomic<ULONGLONG> m_heavyBytesDone = 0;
    std::atomic<ULONGLONG> m_heavyBytesTotal = 0;
    std::atomic<ULONGLONG> m_heavyStartTick = 0;
    int m_heavyStopReason = 0;

    std::unordered_set<ULONGLONG> m_seenLargeSizes;
    std::unordered_set<const CItem*> m_deferredItems;
    std::atomic<ULONGLONG> m_deferredBytes = 0;
};
