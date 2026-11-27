// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "ItemDupe.h"
#include "FileTreeView.h"

CFileDupeControl::CFileDupeControl() : CTreeListControl(COptions::DupeViewColumnOrder.Ptr(), COptions::DupeViewColumnWidths.Ptr(), COptions::DupeViewColumnVisibility.Ptr(), LF_DUPELIST, false)
{
    m_singleton = this;
}

CFileDupeControl::~CFileDupeControl()
{
    CancelHashing(CWinDirStatModel::Abort);
    (void)FinalizeHashing(CWinDirStatModel::Abort);
    m_singleton = nullptr;
}

bool CFileDupeControl::GetAscendingDefault(const int column)
{
    return column == COL_ITEMDUP_NAME || column == COL_ITEMDUP_LAST_CHANGE;
}

void CFileDupeControl::ProcessDuplicate(CItem* item, BlockingQueue<CItem*>* queue)
{
    if (!COptions::ScanForDuplicates || item->IsTypeOrFlag(ITF_REMOTE)) return;
    if (item->IsTypeOrFlag(ITRP_CLOUD) && COptions::SkipDupeDetectionCloudLinks)
    {
        // Only the first worker to encounter a skipped cloud link may show the warning.
        if (m_showCloudWarningOnThisScan.exchange(false))
        {
            if (const auto [nID, isChecked] = CMessageBoxDlg::Show(Localization::Lookup(IDS_DUPLICATES_WARNING),
                Localization::Lookup(IDS_DONT_SHOW_AGAIN), false, MB_OK | MB_ICONINFORMATION, this);
                nID == IDOK && isChecked)
            {
                COptions::ShowDupeDetectionCloudLinksWarning = false;
            }
        }

        return;
    }

    // Queue the original file when its first size match arrives. Later matches queue only themselves.
    {
        std::scoped_lock lock(m_trackerMutex);
        auto& sizeSetLookup = m_sizeTracker[item->GetSizeLogical()];
        sizeSetLookup.emplace_back(item);
        if (sizeSetLookup.size() >= 2) m_pendingHashes.push_back({ item, AcquireReadJob(item, false), 0 });
        if (sizeSetLookup.size() == 2) m_pendingHashes.push_back({ sizeSetLookup.front(), AcquireReadJob(sizeSetLookup.front(), false), 0 });
    }

    // Now we have multiple files of the same size, so hash express stages first
    while (true)
    {
        queue->WaitIfSuspended();
        PendingEntry next{};
        {
            std::scoped_lock lock(m_trackerMutex);
            if (!m_pendingHashes.empty())
            {
                next = m_pendingHashes.front();
                m_pendingHashes.pop_front();
            }
            else if (!m_mediumHashes.empty())
            {
                std::ranges::pop_heap(m_mediumHashes, std::ranges::greater{}, &MediumEntry::bytes);
                next = { m_mediumHashes.back().item, m_mediumHashes.back().owner, 2 };
                m_mediumHashes.pop_back();
            }
            else return;
        }
        try
        {
            HashItem(next.item, next.level, queue, true);
        }
        catch (...)
        {
            if (next.owner != nullptr)
            {
                std::scoped_lock lock(m_trackerMutex);
                m_cancelledOwners.push_back(next.owner);
            }
            throw;
        }
        if (next.owner != nullptr)
        {
            next.owner->UpwardSubtractReadJobs(1);
            next.owner->UpwardDrivePacman();
        }
    }
}

CItemDupe* CFileDupeControl::PublishMatch(const HashKey& key, std::span<CItem* const> items, const bool sampled)
{
    std::scoped_lock lock(m_nodeTrackerMutex);
    auto& dupeParent = m_nodeTracker[key];
    if (dupeParent == nullptr)
    {
        // Build the group caption from the stored digest.
        dupeParent = new CItemDupe(key.second, sampled);
        m_pendingListAdds.push(std::make_pair(nullptr, dupeParent));
    }

    auto& hashParentNode = m_childTracker[dupeParent];
    for (CItem* item : items)
    {
        if (item == nullptr || !hashParentNode.emplace(item).second) continue;
        m_itemToGroup[item] = dupeParent;
        item->SetFlag(ITF_DUPLICATE);
        m_pendingListAdds.push(std::make_pair(dupeParent, new CItemDupe(item)));
    }
    return dupeParent;
}

void CFileDupeControl::SortItems()
{

    // Add items to the list
    if (!m_pendingListAdds.empty())
    {
        const ScopedRedrawPause lock(this);
        std::vector<CItemDupe*> groups;
        std::unordered_map<CItemDupe*, std::vector<CItemDupe*>> additions;
        std::pair<CItemDupe*, CItemDupe*> pair;
        while (m_pendingListAdds.pop(pair))
        {
            const auto& [parent, child] = pair;
            (parent == nullptr ? groups : additions[parent]).push_back(child);
        }

        // Publish new groups before their children so visible parents exist for each batch.
        m_rootItem->AddDupeItemChildren(groups);
        for (const auto& [parent, children] : additions) parent->AddDupeItemChildren(children);

    }

    CTreeListControl::SortItems();
}

void CFileDupeControl::RemoveItems(std::span<CItem* const> items)
{
    // Exit immediately if duplicate detection is disabled
    if (!COptions::ScanForDuplicates || items.empty()) return;

    // Publish queued nodes before pruning references to items that will be refreshed.
    SortItems();

    // Clear hash state throughout the refreshed branches.
    std::unordered_set<CItem*> removedItems;
    std::unordered_set<ULONGLONG> sizes;
    std::vector stack(std::from_range, items);
    while (!stack.empty())
    {
        auto* item = stack.back();
        stack.pop_back();
        if (item->IsTypeOrFlag(IT_FILE))
        {
            item->SetHashType(ITHASH_NONE, false);
            removedItems.insert(item);
            sizes.insert(item->GetSizeLogical());
        }
        else if (!item->IsLeaf()) stack.append_range(item->GetChildren());
    }
    if (removedItems.empty()) return;

    // All digest maps are ordered by size first. Visit only buckets that can contain a removed file.
    const auto removedFile = [&](CItem* file) { return removedItems.contains(file); };
    std::erase_if(m_pendingHashes, [&](const auto& pending) { return removedFile(pending.item); });
    if (std::erase_if(m_mediumHashes, [&](const auto& pending) { return removedFile(pending.item); }) > 0)
        std::ranges::make_heap(m_mediumHashes, std::ranges::greater{}, &MediumEntry::bytes);
    std::erase_if(m_heavyHashes, [&](const auto& pending) { return removedFile(pending.item); });
    for (const auto size : sizes)
    {
        if (auto it = m_sizeTracker.find(size); it != m_sizeTracker.end())
        {
            std::erase_if(it->second, removedFile);
            if (it->second.empty()) m_sizeTracker.erase(it);
        }
        for (auto& tracker : m_hashTrackers)
        {
            auto it = tracker.lower_bound({ size, {} });
            while (it != tracker.end() && it->first.first == size)
            {
                std::erase_if(it->second, removedFile);
                if (it->second.empty()) it = tracker.erase(it);
                else ++it;
            }
        }
    }

    // Remove groups with fewer than two remaining files and prune stale children from larger groups.
    const ScopedRedrawPause lock(this);
    std::unordered_set<const CTreeListItem*> removed;
    std::vector<CItemDupe*> changed;
    {
        std::scoped_lock nodeLock(m_nodeTrackerMutex);
        const auto clearDuplicate = [&](CItem* item)
        {
            item->SetFlag(ITF_DUPLICATE, true);
            m_itemToGroup.erase(item);
        };
        std::ranges::for_each(removedItems, clearDuplicate);
        for (const auto size : sizes)
        for (auto nodeIter = m_nodeTracker.lower_bound({ size, {} });
            nodeIter != m_nodeTracker.end() && nodeIter->first.first == size; )
        {
            auto* dupeParent = nodeIter->second;

            // Remove from child tracker
            auto& childItems = m_childTracker[dupeParent];
            std::erase_if(childItems, removedFile);
            if (childItems.size() <= 1)
            {
                std::ranges::for_each(childItems, clearDuplicate);
                removed.insert(dupeParent);
                m_childTracker.erase(dupeParent);
                nodeIter = m_nodeTracker.erase(nodeIter);
            }
            else
            {
                changed.push_back(dupeParent);
                for (auto* child : dupeParent->GetChildren())
                    if (!childItems.contains(child->GetLinkedItem())) removed.insert(child);
                ++nodeIter;
            }
        }
    }

    // Detach visible rows once, then compact each surviving group's children and the root.
    if (removed.empty()) return;
    OnItemsRemoved(removed);
    for (auto* parent : changed) parent->RemoveDupeItemChildren(removed);
    m_rootItem->RemoveDupeItemChildren(removed);
}

void CFileDupeControl::AfterDeleteAllItems()
{
    // Snapshot hashing and warning options before new scan workers start.
    m_sampleLargeFiles = COptions::SampleLargeFiles;
    m_sampleLargeFileCount = static_cast<uint32_t>(std::clamp(
        COptions::SampleLargeFilesCount.Obj(),
        COptions::SampleLargeFilesCount.Min(), COptions::SampleLargeFilesCount.Max()));
    m_showCloudWarningOnThisScan = COptions::ShowDupeDetectionCloudLinksWarning;

    // Clean up support lists
    m_pendingListAdds.clear();
    m_nodeTracker.clear();
    for (auto& tracker : m_hashTrackers) tracker.clear();
    m_pendingHashes.clear();
    m_mediumHashes.clear();
    m_heavyHashes.clear();
    m_cancelledOwners.clear();
    m_inodeHashes.clear();
    m_sizeTracker.clear();
    m_childTracker.clear();
    m_itemToGroup.clear();
    m_seenLargeSizes.clear();
    ClearDeferredLocked();

    // Delete and recreate root item
    delete m_rootItem;
    m_rootItem = new CItemDupe();
    InsertItem(0, m_rootItem);
    m_rootItem->SetExpanded(true);
}

size_t CFileDupeControl::GetDuplicateCount(const CItem* item) const
{
    std::scoped_lock lock(m_nodeTrackerMutex);
    const auto groupIt = m_itemToGroup.find(item);
    if (groupIt == m_itemToGroup.end()) return 0;

    const auto childIt = m_childTracker.find(groupIt->second);
    return childIt != m_childTracker.end() ? childIt->second.size() : 0;
}

void CFileDupeControl::SelectDuplicateItem(const CItem* item)
{
    auto* const tabbedView = CMainFrame::Get()->GetFileTabbedView();
    if (tabbedView == nullptr || !tabbedView->IsTabVisible(FileTab::Duplicates)) return;

    CItemDupe* group = nullptr;
    {
        std::scoped_lock lock(m_nodeTrackerMutex);
        if (const auto it = m_itemToGroup.find(item); it != m_itemToGroup.end()) group = it->second;
    }
    if (group == nullptr) return;

    // Switching tabs flushes pending duplicate nodes via SortItems().
    tabbedView->SetActiveTab(FileTab::Duplicates);

    const auto& children = group->GetChildren();
    const auto it = std::ranges::find(children, item, &CItemDupe::GetLinkedItem);
    const CTreeListItem* target = it != children.end() ? *it : group;

    ExpandPathToItem(target);
    SelectItem(target, true, true, true);
    SetFocus();
}

std::vector<CItemDupe*> CFileDupeControl::GetVerifiableSelectedGroups()
{
    std::vector<CItemDupe*> result;
    std::unordered_set<CItemDupe*> seen;
    const auto addGroup = [&](CItemDupe* group)
    {
        if (group != nullptr && group->IsSampled() && seen.insert(group).second)
            result.push_back(group);
    };

    for (auto* node : GetAllSelected<CItemDupe>(true))
    {
        if (node->GetParent() == nullptr)
        {
            for (CItemDupe* group : m_rootItem->GetChildren()) addGroup(group);
        }
        else if (node->GetLinkedItem() != nullptr)
        {
            addGroup(static_cast<CItemDupe*>(node->GetParent()));
        }
        else
        {
            addGroup(node);
        }
    }
    return result;
}

void CFileDupeControl::VerifyDuplicateGroups(std::span<CItemDupe* const> groups, CWnd* parent)
{
    struct GroupSnapshot
    {
        bool expanded = false;
        std::vector<CItem*> files;
    };
    struct VerifiedGroup
    {
        bool expanded = false;
        std::vector<CItem*> files;
        std::map<HashKey, std::vector<CItem*>> buckets;
    };

    std::vector<GroupSnapshot> snapshots;
    snapshots.reserve(groups.size());
    ULONGLONG totalBytes = 0;
    size_t totalFiles = 0;
    for (const CItemDupe* group : groups)
    {
        GroupSnapshot snap{ group->IsExpanded(), {} };
        for (CItemDupe* child : group->GetChildren())
        {
            if (CItem* file = child->GetLinkedItem())
            {
                snap.files.push_back(file);
                totalBytes += file->GetSizeLogical();
                ++totalFiles;
            }
        }
        if (!snap.files.empty()) snapshots.push_back(std::move(snap));
    }
    if (snapshots.empty()) return;

    const std::wstring baseMessage = Localization::Lookup(IDS_PROGRESS);
    std::vector<VerifiedGroup> completedGroups;
    CProgressDlg(totalBytes, CProgressDlg::Flags::PercentageOnly, parent, [&](CProgressDlg* progress)
    {
        size_t filesDone = 0;
        progress->SetMessage(std::format(L"{} ({} / {})", baseMessage, FormatCount(0), FormatCount(totalFiles)));
        BlockingQueue<CItem*> queue(false);
        std::mutex doneMutex;
        std::condition_variable doneCv;
        std::atomic<bool> done = false;

        queue.StartThreads(1, [&]
        {
            for (auto& snap : snapshots)
            {
                if (progress->IsCancelled()) break;
                VerifiedGroup verified{ snap.expanded, snap.files, {} };
                bool completed = true;
                for (CItem* file : snap.files)
                {
                    if (progress->IsCancelled())
                    {
                        completed = false;
                        break;
                    }
                    std::vector<BYTE> hash;
                    try { hash = file->GetFileHash(std::numeric_limits<ULONGLONG>::max(), &queue, 0, progress); }
                    catch (...)
                    {
                        completed = false;
                        break;
                    }
                    if (!hash.empty())
                        verified.buckets[{ file->GetSizeLogical(), std::move(hash) }].push_back(file);
                    progress->SetMessage(std::format(L"{} ({} / {})", baseMessage, FormatCount(++filesDone), FormatCount(totalFiles)));
                }
                if (!completed) break;
                completedGroups.push_back(std::move(verified));
            }
            done = true;
            doneCv.notify_all();
        });

        std::unique_lock lk(doneMutex);
        while (!doneCv.wait_for(lk, std::chrono::milliseconds(25), [&] { return done.load(); }))
        {
            if (progress->IsCancelled())
            {
                queue.CancelExecution();
                break;
            }
        }
        queue.JoinThreads();
    }).ShowModal();

    if (completedGroups.empty()) return;

    std::vector<CItemDupe*> toExpand;
    for (const auto& result : completedGroups)
    {
        RemoveItems(result.files);
        for (const auto& [key, bucketItems] : result.buckets)
        {
            if (bucketItems.size() < 2) continue;
            {
                std::scoped_lock lock(m_trackerMutex);
                for (CItem* file : bucketItems)
                    m_sizeTracker[file->GetSizeLogical()].emplace_back(file);
            }
            CItemDupe* const newGroup = PublishMatch(key, bucketItems, false);
            if (result.expanded && newGroup != nullptr) toExpand.push_back(newGroup);
        }
    }

    SortItems();
    for (CItemDupe* group : toExpand)
        if (!group->IsExpanded()) ExpandItem(group);
}

size_t CFileDupeControl::InodeKeyHash::operator()(const InodeKey& k) const noexcept
{
    constexpr auto mix = [](size_t& h, size_t v) noexcept
    {
        h ^= v + static_cast<size_t>(0x9e3779b97f4a7c15ull) + (h << 6) + (h >> 2);
    };
    size_t h = std::hash<const void*>{}(k.vol);
    mix(h, std::hash<ULONGLONG>{}(k.idx));
    mix(h, std::hash<ULONGLONG>{}(k.size));
    mix(h, std::hash<size_t>{}(k.level));
    return h;
}

CFileDupeControl::InodeKey CFileDupeControl::MakeInodeKey(const CItem* item, ULONGLONG size, size_t level) noexcept
{
    const ULONGLONG idx = item->IsTypeOrFlag(ITF_MTP, ITF_WSL) ? 0 : item->GetIndex();
    if (idx == 0) return {};
    const CItem* vol = item->GetVolumeRoot();
    for (const CItem* p = item->GetParent(); p != nullptr && p != vol; p = p->GetParent())
        if (p->IsTypeOrFlag(ITRP_JUNCTION, ITRP_SYMLINK)) return {};
    return { vol, idx, size, level };
}

unsigned int CFileDupeControl::HeavyWorkersFor(StorageMedia media) noexcept
{
    const auto user = static_cast<unsigned int>(std::max(1, COptions::ScanningThreads.Obj()));
    if (media == StorageMedia::Mtp || media == StorageMedia::Hdd) return 1u;
    const bool crypto = static_cast<HashAlgorithm>(COptions::FileHashAlgorithm.Obj()) != HASH_XXHASH;
    if (media == StorageMedia::SataSsd) return std::min(user, crypto ? 2u : 1u);
    if (media == StorageMedia::Nvme)
    {
        const auto hw = std::max(4u, std::thread::hardware_concurrency());
        return std::min(user, crypto ? std::clamp(hw / 2u, 4u, 8u) : 2u);
    }
    return std::min(user, crypto ? 4u : 2u);
}

CItem* CFileDupeControl::AcquireReadJob(CItem* item, bool reopenDone) noexcept
{
    if (item == nullptr) return nullptr;
    CItem* owner = item->GetParent();
    if (!reopenDone)
    {
        while (owner != nullptr && (owner->IsLeaf() || owner->IsDone())) owner = owner->GetParent();
        if (owner == nullptr) return nullptr;
        owner->UpwardAddReadJobs(1);
        return owner;
    }
    if (owner == nullptr || owner->IsLeaf()) return nullptr;
    owner->UpwardAddReadJobs(1);
    if (owner->IsDone()) owner->UpwardSetUndone();
    return owner;
}

void CFileDupeControl::MarkFolderCancelled(CItem* item)
{
    CItem* folder = item != nullptr ? item->GetParent() : nullptr;
    if (folder == nullptr || folder->IsLeaf()) return;
    const auto outcome = folder->GetScanResult().outcome;
    if (outcome == ScanOutcome::Complete || outcome == ScanOutcome::NotStarted)
        folder->SetScanResult({ ScanOutcome::Cancelled, {} });
}

void CFileDupeControl::HashItem(CItem* item, size_t level, BlockingQueue<CItem*>* queue, bool deferHeavy)
{
    static constexpr std::array hashLevels{ ITHASH_SMALL, ITHASH_MEDIUM, ITHASH_LARGE };
    const ITEMTYPE hashLevel = hashLevels[level];
    const auto size = item->GetSizeLogical();
    const uint32_t sampleCount = (m_sampleLargeFiles && hashLevel == ITHASH_LARGE && size > HeavyThresholdBytes)
        ? m_sampleLargeFileCount : 0;
    const size_t maxHashLevel = size <= HashThreshold(ITHASH_SMALL) ? 0 :
        size <= HashThreshold(ITHASH_MEDIUM) ? 1 : 2;
    const InodeKey inodeKey = MakeInodeKey(item, size, level);

    const HashKey* publishKey = nullptr;
    std::vector<CItem*> publishItems;
    auto record = [&](HashTracker::value_type* trackerEntry, CItem* target)
    {
        if (trackerEntry == nullptr)
        {
            target->SetFlag(ITHASH_SKIP);
            ReleaseDeferredLocked(target);
            return;
        }
        auto& entry = trackerEntry->second;
        entry.emplace_back(target);
        if (entry.size() < 2) return;

        if (level != maxHashLevel)
        {
            const size_t nextLevel = level + 1;
            const auto enqueueNext = [&](CItem* nextItem)
            {
                if (deferHeavy && nextLevel == 2 && !m_sampleLargeFiles && size > HeavyThresholdBytes)
                {
                    m_heavyHashes.push_back({ nextItem, AcquireReadJob(nextItem, true), false });
                    m_heavyRemaining.fetch_add(1, std::memory_order_relaxed);
                }
                else if (nextLevel == 1) m_pendingHashes.push_front({ nextItem, AcquireReadJob(nextItem, false), nextLevel });
                else
                {
                    const ULONGLONG readBytes = (m_sampleLargeFiles && size > HeavyThresholdBytes)
                        ? static_cast<ULONGLONG>(m_sampleLargeFileCount) * wds::Mi : size;
                    m_mediumHashes.push_back({ nextItem, AcquireReadJob(nextItem, true), readBytes });
                    std::ranges::push_heap(m_mediumHashes, std::ranges::greater{}, &MediumEntry::bytes);
                }
            };
            enqueueNext(target);
            if (entry.size() == 2) enqueueNext(entry.front());
            return;
        }

        publishKey = &trackerEntry->first;
        if (entry.size() == 2) publishItems.push_back(entry.front());
        publishItems.push_back(target);
    };

    bool cacheHit = false;
    {
        std::scoped_lock lock(m_trackerMutex);
        if (item->IsTypeOrFlag(ITHASH_SKIP, hashLevel)) return;
        item->SetFlag(hashLevel);
        if (inodeKey.idx != 0)
        {
            const auto [it, first] = m_inodeHashes.try_emplace(inodeKey);
            if (!first)
            {
                if (!it->second.done)
                {
                    it->second.waiters.push_back(item);
                    return;
                }
                record(it->second.entry, item);
                cacheHit = true;
            }
        }
    }
    if (cacheHit)
    {
        if (publishKey != nullptr) PublishMatch(*publishKey, publishItems, sampleCount > 0);
        return;
    }

    // Compute the hash for the file outside tracker locks
    std::vector<BYTE> hash;
    try { hash = item->GetFileHash(HashThreshold(hashLevel), queue, sampleCount); }
    catch (...)
    {
        std::scoped_lock lock(m_trackerMutex);
        item->SetFlag(hashLevel, true);
        if (inodeKey.idx != 0)
        {
            if (const auto it = m_inodeHashes.find(inodeKey); it != m_inodeHashes.end())
            {
                for (CItem* w : it->second.waiters) w->SetFlag(hashLevel, true);
                m_inodeHashes.erase(it);
            }
        }
        throw;
    }

    {
        std::scoped_lock lock(m_trackerMutex);
        HashTracker::value_type* trackerEntry = nullptr;
        if (!hash.empty())
            trackerEntry = &*m_hashTrackers[level].try_emplace(HashKey{ size, std::move(hash) }).first;

        std::vector<CItem*> waiters;
        if (inodeKey.idx != 0)
        {
            auto& cached = m_inodeHashes[inodeKey];
            cached.done = true;
            cached.entry = trackerEntry;
            waiters = std::move(cached.waiters);
        }
        record(trackerEntry, item);
        for (CItem* w : waiters) record(trackerEntry, w);
    }

    if (publishKey != nullptr) PublishMatch(*publishKey, publishItems, sampleCount > 0);
}

void CFileDupeControl::StartHashing()
{
    if (m_singleton == nullptr) return;
    auto& self = *m_singleton;
    {
        std::scoped_lock hLock(self.m_heavyMutex);
        self.m_heavySuspended = false;
        self.m_heavyCancelled = false;
        self.m_heavyStopReason = 0;
        self.m_heavyQueues.clear();
    }
    {
        std::scoped_lock tLock(self.m_trackerMutex);
        self.m_mediumHashes.clear();
        self.m_heavyHashes.clear();
        self.m_cancelledOwners.clear();
        self.m_inodeHashes.clear();
        self.m_seenLargeSizes.clear();
        for (auto it = self.m_sizeTracker.upper_bound(HeavyThresholdBytes); it != self.m_sizeTracker.end(); ++it)
            self.m_seenLargeSizes.insert(it->first);
        self.ClearDeferredLocked();
    }
    self.m_heavyRemaining.store(0, std::memory_order_relaxed);
    self.m_hashingActive.store(COptions::ScanForDuplicates, std::memory_order_release);
}

void CFileDupeControl::SuspendHashing()
{
    if (m_singleton == nullptr) return;
    std::vector<std::shared_ptr<BlockingQueue<CItem*>>> queues;
    {
        std::scoped_lock hLock(m_singleton->m_heavyMutex);
        m_singleton->m_heavySuspended = true;
        queues = m_singleton->m_heavyQueues;
    }
    for (const auto& q : queues) q->SuspendExecution();
}

void CFileDupeControl::ResumeHashing()
{
    if (m_singleton == nullptr) return;
    std::vector<std::shared_ptr<BlockingQueue<CItem*>>> queues;
    {
        std::scoped_lock hLock(m_singleton->m_heavyMutex);
        m_singleton->m_heavySuspended = false;
        queues = m_singleton->m_heavyQueues;
    }
    for (const auto& q : queues) q->ResumeExecution();
}

void CFileDupeControl::CancelHashing(int stopReason)
{
    if (m_singleton == nullptr) return;
    auto& self = *m_singleton;
    std::vector<std::shared_ptr<BlockingQueue<CItem*>>> queues;
    {
        std::scoped_lock hLock(self.m_heavyMutex);
        if (self.m_heavyStopReason == 0 && stopReason != 0) self.m_heavyStopReason = stopReason;
        self.m_heavyCancelled = true;
        queues = self.m_heavyQueues;
    }
    {
        std::scoped_lock tLock(self.m_trackerMutex);
        self.ClearDeferredLocked();
    }
    self.m_heavyRemaining.store(0, std::memory_order_relaxed);
    for (const auto& q : queues) q->CancelExecution(stopReason);
}

int CFileDupeControl::FinalizeHashing(int stopReason)
{
    if (m_singleton == nullptr) return stopReason;
    auto& self = *m_singleton;

    std::vector<HeavyEntry> heavy;
    {
        std::scoped_lock tLock(self.m_trackerMutex);
        heavy = std::exchange(self.m_heavyHashes, {});
        if (!self.m_deferredItems.empty())
        {
            std::unordered_set<const CItem*> heavyItems;
            heavyItems.reserve(heavy.size());
            for (const auto& e : heavy) if (e.item != nullptr) heavyItems.insert(e.item);
            std::erase_if(self.m_deferredItems, [&](const CItem* f) { return !heavyItems.contains(f); });
            ULONGLONG remaining = 0;
            for (const CItem* f : self.m_deferredItems) remaining += f->GetSizePhysical();
            self.m_deferredBytes.store(remaining, std::memory_order_relaxed);
        }
    }

    int effectiveStop = stopReason;
    {
        std::scoped_lock hLock(self.m_heavyMutex);
        if (self.m_heavyStopReason != 0 && stopReason == 0) effectiveStop = self.m_heavyStopReason;
    }

    if (effectiveStop == 0 && !self.m_heavyCancelled && !heavy.empty())
    {
        struct DiskGroup
        {
            StorageMedia media = StorageMedia::Unknown;
            std::vector<CItem*> items;
        };
        std::unordered_map<CItem*, HeavyEntry*> entryByItem;
        std::unordered_map<const CItem*, StorageDeviceInfo> deviceCache;
        std::unordered_map<std::wstring, DiskGroup> byDisk;
        for (auto& entry : heavy)
        {
            if (entry.owner != nullptr && entry.owner->IsDone()) entry.owner->UpwardSetUndone();
            if (entry.item == nullptr || !entryByItem.try_emplace(entry.item, &entry).second) continue;
            const CItem* vol = entry.item->GetVolumeRoot();
            auto [volIt, inserted] = deviceCache.try_emplace(vol);
            if (inserted) volIt->second = QueryVolumeDeviceInfo(vol);
            auto& group = byDisk[volIt->second.key];
            group.media = volIt->second.media;
            group.items.push_back(entry.item);
        }

        std::vector<std::pair<std::shared_ptr<BlockingQueue<CItem*>>, unsigned int>> pendingQueues;
        pendingQueues.reserve(byDisk.size());
        for (auto& group : byDisk | std::views::values)
        {
            if (group.items.empty()) continue;
            // BlockingQueue::Push is LIFO, so push largest->smallest to pop smallest->largest.
            std::ranges::sort(group.items, std::ranges::greater{}, &CItem::GetSizeLogical);
            auto q = std::make_shared<BlockingQueue<CItem*>>();
            for (CItem* file : group.items) q->Push(file);
            const unsigned int workers = std::min<unsigned int>(
                HeavyWorkersFor(group.media), static_cast<unsigned int>(group.items.size()));
            pendingQueues.emplace_back(std::move(q), std::max(1u, workers));
        }

        bool started = false;
        {
            std::scoped_lock hLock(self.m_heavyMutex);
            if (!self.m_heavyCancelled)
            {
                started = true;
                for (const auto& [q, workers] : pendingQueues)
                {
                    self.m_heavyQueues.push_back(q);
                    if (self.m_heavySuspended) q->SuspendExecution();
                    q->StartThreads(workers, [&self, q, &entryByItem]
                    {
                        for (auto itemOpt = q->Pop(); itemOpt.has_value(); itemOpt = q->Pop())
                        {
                            CItem* const file = itemOpt.value();
                            self.HashItem(file, 2, q.get(), false);
                            if (self.m_deferredBytes.load(std::memory_order_relaxed) > 0)
                            {
                                std::scoped_lock tLock(self.m_trackerMutex);
                                self.ReleaseDeferredLocked(file);
                            }
                            if (const auto it = entryByItem.find(file); it != entryByItem.end())
                            {
                                HeavyEntry* const entry = it->second;
                                entry->done = true;
                                if (entry->owner != nullptr)
                                {
                                    entry->owner->UpwardSubtractReadJobs(1);
                                    entry->owner->UpwardDrivePacman();
                                }
                            }
                            for (size_t cur = self.m_heavyRemaining.load(std::memory_order_relaxed);
                                cur > 0 && !self.m_heavyRemaining.compare_exchange_weak(cur, cur - 1, std::memory_order_relaxed);) {}
                        }
                    });
                }
            }
        }
        if (started)
        {
            for (const auto& [q, _] : pendingQueues)
                stopReason = std::max(stopReason, q->WaitForCompletion());
            for (const auto& [q, _] : pendingQueues)
                q->JoinThreads();
        }
    }

    self.m_hashingActive.store(false, std::memory_order_release);
    {
        std::scoped_lock hLock(self.m_heavyMutex);
        effectiveStop = (self.m_heavyStopReason != 0 && stopReason == 0) ? self.m_heavyStopReason : stopReason;
        self.m_heavyQueues.clear();
    }
    for (const auto& entry : heavy)
    {
        if (entry.done) continue;
        if (effectiveStop != CWinDirStatModel::Abort && entry.owner != nullptr)
        {
            entry.owner->UpwardSubtractReadJobs(1);
            entry.owner->UpwardDrivePacman();
        }
        if (effectiveStop == CWinDirStatModel::Stop && entry.item != nullptr &&
            !entry.item->IsTypeOrFlag(ITHASH_LARGE, ITHASH_SKIP))
            MarkFolderCancelled(entry.item);
    }
    std::vector<CItem*> cancelledOwners;
    std::deque<PendingEntry> leftoverPending;
    std::vector<MediumEntry> leftoverMedium;
    {
        std::scoped_lock tLock(self.m_trackerMutex);
        self.m_inodeHashes.clear();
        self.ClearDeferredLocked();
        cancelledOwners = std::exchange(self.m_cancelledOwners, {});
        if (effectiveStop != 0)
        {
            leftoverPending = std::exchange(self.m_pendingHashes, {});
            leftoverMedium = std::exchange(self.m_mediumHashes, {});
        }
    }
    if (effectiveStop != CWinDirStatModel::Abort)
    {
        const auto releaseOwner = [](CItem* owner)
        {
            if (owner == nullptr) return;
            owner->UpwardSubtractReadJobs(1);
            owner->UpwardDrivePacman();
        };
        for (CItem* owner : cancelledOwners) releaseOwner(owner);
        for (const auto& entry : leftoverPending) releaseOwner(entry.owner);
        for (const auto& entry : leftoverMedium) releaseOwner(entry.owner);
    }
    self.m_heavyRemaining.store(0, std::memory_order_relaxed);
    return effectiveStop;
}

bool CFileDupeControl::HasPendingHashes() noexcept
{
    return m_singleton != nullptr &&
        m_singleton->m_hashingActive.load(std::memory_order_acquire) &&
        !m_singleton->m_heavyCancelled.load(std::memory_order_relaxed) &&
        m_singleton->m_heavyRemaining.load(std::memory_order_relaxed) > 0;
}

void CFileDupeControl::DeferProgressBatch(std::span<CItem* const> items) noexcept
{
    auto* const self = m_singleton;
    if (self == nullptr || !COptions::ScanForDuplicates || self->m_sampleLargeFiles ||
        !self->m_hashingActive.load(std::memory_order_acquire) || items.empty() ||
        items.front() == nullptr || items.front()->GetParentDrive() == nullptr) return;

    const bool skipCloud = COptions::SkipDupeDetectionCloudLinks;
    const auto isCandidate = [skipCloud](const CItem* item) noexcept
    {
        return item != nullptr && !item->IsTypeOrFlag(ITF_REMOTE) &&
            !(skipCloud && item->IsTypeOrFlag(ITRP_CLOUD)) &&
            item->GetSizeLogical() > HeavyThresholdBytes && item->GetSizePhysical() > 0;
    };
    if (!std::ranges::any_of(items, isCandidate)) return;

    std::scoped_lock lock(self->m_trackerMutex);
    if (self->m_heavyCancelled.load(std::memory_order_relaxed)) return;
    ULONGLONG added = 0;
    for (const CItem* item : items | std::views::filter(isCandidate))
    {
        if (self->m_seenLargeSizes.insert(item->GetSizeLogical()).second) continue;
        if (self->m_deferredItems.insert(item).second) added += item->GetSizePhysical();
    }
    if (added > 0) self->m_deferredBytes.fetch_add(added, std::memory_order_relaxed);
}

void CFileDupeControl::ReleaseDeferredLocked(const CItem* item) noexcept
{
    if (item == nullptr || !m_deferredItems.erase(item)) return;
    const ULONGLONG bytes = item->GetSizePhysical();
    const ULONGLONG cur = m_deferredBytes.load(std::memory_order_relaxed);
    m_deferredBytes.store(cur > bytes ? cur - bytes : 0, std::memory_order_relaxed);
}

void CFileDupeControl::ClearDeferredLocked() noexcept
{
    m_deferredItems.clear();
    m_deferredBytes.store(0, std::memory_order_relaxed);
}

ULONGLONG CFileDupeControl::AdjustProgressPos(ULONGLONG rawPos, ULONGLONG prevPos) noexcept
{
    const ULONGLONG deferred = (m_singleton != nullptr && m_singleton->m_hashingActive.load(std::memory_order_acquire))
        ? m_singleton->m_deferredBytes.load(std::memory_order_relaxed) : 0;
    return deferred == 0 ? rawPos : std::max(prevPos, rawPos > deferred ? rawPos - deferred : 0);
}
