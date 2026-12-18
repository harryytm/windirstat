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
        auto& sameSize = m_sizeTracker[item->GetSizeLogical()];
        sameSize.emplace_back(item);
        if (sameSize.size() >= 2) m_pendingHashes.emplace_back(item, 0);
        if (sameSize.size() == 2) m_pendingHashes.emplace_back(sameSize.front(), 0);
    }

    // Each worker drains the shared stack, including hashes deferred by other workers.
    static constexpr std::array hashLevels{ ITHASH_SMALL, ITHASH_MEDIUM, ITHASH_LARGE };
    while (true)
    {
        queue->WaitIfSuspended();
        std::unique_lock lock(m_trackerMutex);
        if (m_pendingHashes.empty()) return;
        const auto [itemToHash, level] = m_pendingHashes.back();
        m_pendingHashes.pop_back();
        const ITEMTYPE hashLevel = hashLevels[level];

        // Claim this hash level before unlocking so another worker cannot repeat the read.
        if (itemToHash->IsTypeOrFlag(ITHASH_SKIP, hashLevel)) continue;
        itemToHash->SetFlag(hashLevel);

        const auto size = itemToHash->GetSizeLogical();
        const bool sampled = m_sampleLargeFiles && hashLevel == ITHASH_LARGE && size > 64ull * wds::Mi;
        const size_t maxHashLevel = size <= HashThreshold(ITHASH_SMALL) ? 0 :
            size <= HashThreshold(ITHASH_MEDIUM) ? 1 : 2;

        // Hash without the tracker lock and requeue the claimed level if the read is interrupted.
        lock.unlock();
        std::vector<BYTE> hash;
        try { hash = itemToHash->GetFileHash(HashThreshold(hashLevel), queue, sampled); }
        catch (...)
        {
            lock.lock();
            itemToHash->SetFlag(hashLevel, true);
            m_pendingHashes.emplace_back(itemToHash, level);
            throw;
        }
        lock.lock();

        // An unreadable file cannot participate at any subsequent hash level.
        if (hash.empty())
        {
            itemToHash->SetFlag(ITHASH_SKIP);
            continue;
        }

        // Only a new group takes the digest, so a matching key stays available for publishing duplicates.
        HashKey key{ size, std::move(hash) };
        auto& tracker = m_hashTrackers[level];
        const auto match = tracker.lower_bound(key);
        if (match == tracker.end() || match->first != key)
        {
            tracker.emplace_hint(match, std::move(key), std::vector{ itemToHash });
            continue;
        }

        auto& entry = match->second;
        entry.emplace_back(itemToHash);

        // Promote the first matching pair once, then only each new arrival.
        if (level != maxHashLevel)
        {
            m_pendingHashes.emplace_back(itemToHash, level + 1);
            if (entry.size() == 2) m_pendingHashes.emplace_back(entry.front(), level + 1);
            continue;
        }

        // Publish completed matches before another hash can be cancelled.
        std::array<CItem*, 2> pair{ entry.size() == 2 ? entry.front() : nullptr, itemToHash };
        lock.unlock();
        PublishMatch(key, pair, sampled);
    }
}

CItemDupe* CFileDupeControl::PublishMatch(const HashKey& key, std::span<CItem* const> items, const bool sampled)
{
    std::scoped_lock lock(m_nodeTrackerMutex);
    auto& [groupKey, dupeParent] = *m_nodeTracker.try_emplace(key, nullptr).first;
    if (dupeParent == nullptr)
    {
        // Build the group caption from the stored digest.
        dupeParent = new CItemDupe(groupKey.second, sampled);
        m_pendingListAdds.push(std::make_pair(nullptr, dupeParent));
    }

    for (CItem* item : items)
    {
        if (item == nullptr) continue;
        auto& group = m_itemToGroup[item];
        if (group == dupeParent) continue;
        group = dupeParent;
        ++m_groupCounts[dupeParent];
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
    std::erase_if(m_pendingHashes, [&](const auto& pending) { return removedFile(pending.first); });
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

            // The pending rows have been drained, so the group owns its complete membership.
            const auto& children = dupeParent->GetChildren();
            size_t remaining = children.size();
            for (auto* child : children)
            {
                if (!removedFile(child->GetLinkedItem())) continue;
                removed.insert(child);
                --remaining;
            }
            if (remaining < 2)
            {
                for (auto* child : children)
                    if (!removedFile(child->GetLinkedItem())) clearDuplicate(child->GetLinkedItem());
                removed.insert(dupeParent);
                m_groupCounts.erase(dupeParent);
                nodeIter = m_nodeTracker.erase(nodeIter);
            }
            else
            {
                if (remaining != children.size())
                {
                    m_groupCounts[dupeParent] = remaining;
                    changed.push_back(dupeParent);
                }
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
    m_showCloudWarningOnThisScan = !CDirStatApp::Get()->GetReportCommand().IsExport() &&
        COptions::ShowDupeDetectionCloudLinksWarning;

    // Clean up support lists
    m_pendingListAdds.clear();
    m_nodeTracker.clear();
    for (auto& tracker : m_hashTrackers) tracker.clear();
    m_pendingHashes.clear();
    m_sizeTracker.clear();
    m_itemToGroup.clear();
    m_groupCounts.clear();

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
    const auto countIt = m_groupCounts.find(groupIt->second);
    return countIt != m_groupCounts.end() ? countIt->second : 0;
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
                    try { hash = file->GetFileHash(std::numeric_limits<ULONGLONG>::max(), &queue, false, progress); }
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
