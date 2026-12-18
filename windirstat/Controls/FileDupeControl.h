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
    void ProcessDuplicate(CItem* item, BlockingQueue<CItem*>* queue);
    void RemoveItems(std::span<CItem* const> items);
    void SortItems() override;
    void AfterDeleteAllItems() override;
    size_t GetDuplicateCount(const CItem* item) const;
    void SelectDuplicateItem(const CItem* item);
    std::vector<CItemDupe*> GetVerifiableSelectedGroups();
    void VerifyDuplicateGroups(std::span<CItemDupe* const> groups, CWnd* parent);
    static void StartHashing();
    static int FinalizeHashing(int stopReason);
    static void SuspendHashing();
    static void ResumeHashing();
    static void CancelHashing(int stopReason);
    static bool HasPendingHashes() noexcept;
    static void DeferProgressBatch(std::span<CItem* const> items) noexcept;
    static ULONGLONG AdjustProgressPos(ULONGLONG rawPos, ULONGLONG prevPos) noexcept;

    auto GetDuplicateGroups() const { return m_childTracker | std::views::values; }

private:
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
    std::map<CItemDupe*, std::set<CItem*>> m_childTracker;
    std::unordered_map<const CItem*, CItemDupe*> m_itemToGroup;

    SingleConsumerQueue<std::pair<CItemDupe*, CItemDupe*>> m_pendingListAdds;

    static constexpr ULONGLONG HashThreshold(const ITEMTYPE hashLevel)
    {
        return
            hashLevel == ITHASH_SMALL ? 64ull * wds::Ki :
            hashLevel == ITHASH_MEDIUM ? wds::Mi : std::numeric_limits<ULONGLONG>::max();
    }

    static constexpr ULONGLONG HeavyThresholdBytes = 64ull * wds::Mi;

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
    static unsigned int HeavyWorkersFor(StorageMedia media) noexcept;
    static CItem* AcquireReadJob(CItem* item, bool reopenDone) noexcept;
    static void ReleaseReadJob(CItem* owner);
    static void MarkFolderCancelled(CItem* item);
    static void SetHashingSuspended(bool suspended);
    void HashItem(CItem* item, size_t level, BlockingQueue<CItem*>* queue);
    void EnqueueHashLocked(CItem* item, size_t level, ULONGLONG size);
    int RunHeavyHashing(std::vector<HeavyEntry>& heavy, int stopReason);
    CItemDupe* PublishMatch(const HashKey& key, std::span<CItem* const> items, bool sampled, bool cached = false);
    void ReleaseDeferredLocked(const CItem* item) noexcept;
    void ClearDeferredLocked() noexcept;

    inline static CFileDupeControl* m_singleton = nullptr;
    CItemDupe* m_rootItem = nullptr;
    bool m_sampleLargeFiles = COptions::SampleLargeFiles;
    uint32_t m_sampleLargeFileCount = static_cast<uint32_t>(COptions::SampleLargeFilesCount.Obj());
    std::atomic<bool> m_showCloudWarningOnThisScan{ COptions::ShowDupeDetectionCloudLinksWarning.Obj() };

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
    int m_heavyStopReason = 0;

    std::unordered_set<ULONGLONG> m_seenLargeSizes;
    std::unordered_set<const CItem*> m_deferredItems;
    std::atomic<ULONGLONG> m_deferredBytes = 0;
};
