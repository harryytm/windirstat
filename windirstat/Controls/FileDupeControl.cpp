// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "ItemDupe.h"
#include "FileTreeView.h"
#include "HashCache.h"

CFileDupeControl::CFileDupeControl() : CTreeListControl(COptions::DupeViewColumnOrder.Ptr(), COptions::DupeViewColumnWidths.Ptr(), COptions::DupeViewColumnVisibility.Ptr(), LF_DUPELIST, false)
{
    m_singleton = this;
}

CFileDupeControl::~CFileDupeControl()
{
    delete m_folderTree.root;
    delete m_rootItem;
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
        const uint32_t sampleCount = (m_sampleLargeFiles && hashLevel == ITHASH_LARGE && size > 64ull * wds::Mi)
            ? m_sampleLargeFileCount : 0;
        const size_t maxHashLevel = size <= HashThreshold(ITHASH_SMALL) ? 0 :
            size <= HashThreshold(ITHASH_MEDIUM) ? 1 : 2;

        // Hash without the tracker lock and requeue the claimed level if the read is interrupted.
        lock.unlock();
        bool fromCache = false;
        std::vector<BYTE> hash;
        try { hash = itemToHash->GetFileHash(HashThreshold(hashLevel), queue, sampleCount, &fromCache); }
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
            tracker.emplace_hint(match, std::move(key), HashBucket{ { itemToHash }, fromCache });
            continue;
        }

        auto& bucket = match->second;
        bucket.cached |= fromCache;
        bucket.items.emplace_back(itemToHash);

        // Promote the first matching pair once, then only each new arrival.
        if (level != maxHashLevel)
        {
            m_pendingHashes.emplace_back(itemToHash, level + 1);
            if (bucket.items.size() == 2) m_pendingHashes.emplace_back(bucket.items.front(), level + 1);
            continue;
        }

        // Publish completed matches before another hash can be cancelled.
        const bool publishCached = bucket.cached;
        std::array<CItem*, 2> pair{ bucket.items.size() == 2 ? bucket.items.front() : nullptr, itemToHash };
        lock.unlock();
        PublishMatch(key, pair, sampleCount > 0, publishCached);
    }
}

CItemDupe* CFileDupeControl::PublishMatch(const HashKey& key, std::span<CItem* const> items, const bool sampled, const bool cached)
{
    std::scoped_lock lock(m_nodeTrackerMutex);
    auto& [groupKey, dupeParent] = *m_nodeTracker.try_emplace(key, nullptr).first;
    if (dupeParent == nullptr)
    {
        // Build the group caption from the stored digest.
        dupeParent = new CItemDupe(groupKey.second, sampled, cached);
        m_pendingListAdds.push(std::make_pair(nullptr, dupeParent));
    }
    else if (cached && !dupeParent->IsCached())
    {
        dupeParent->SetCached(true);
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

size_t CFileDupeControl::InodeKeyHash::operator()(const InodeKey& k) const noexcept
{
    size_t h = std::hash<const void*>{}(k.vol);
    h ^= std::hash<ULONGLONG>{}(k.idx) + static_cast<size_t>(0x9e3779b97f4a7c15ull) + (h << 6) + (h >> 2);
    return h;
}

CFileDupeControl::InodeKey CFileDupeControl::MakeInodeKey(const CItem* item) noexcept
{
    const ULONGLONG idx = item->IsTypeOrFlag(ITF_MTP, ITF_WSL) ? 0 : item->GetIndex();
    if (idx == 0) return {};
    const CItem* vol = item->GetVolumeRoot();
    for (const CItem* p = item->GetParent(); p != nullptr && p != vol; p = p->GetParent())
        if (p->IsTypeOrFlag(ITRP_JUNCTION, ITRP_SYMLINK)) return {};
    return { vol, idx };
}

static void CollectFolderAncestors(CItem* file, std::vector<CItem*>& out)
{
    for (CItem* dir = file->GetParent(); dir != nullptr && !dir->IsTypeOrFlag(IT_MYCOMPUTER); dir = dir->GetParent())
        out.push_back(dir);
}

static void AddFolderAncestors(const CItem* item, std::unordered_set<const CItem*>& out)
{
    for (const CItem* dir = item->GetParent(); dir != nullptr && !dir->IsTypeOrFlag(IT_MYCOMPUTER); dir = dir->GetParent())
        if (!out.insert(dir).second) break;
}

void CFileDupeControl::RecordFilteredGroup(CItemDupe* group, FilterMatchState& state,
    std::unordered_set<const CItem*>& groupAncestors)
{
    groupAncestors.clear();
    std::unordered_map<InodeKey, const CItem*, InodeKeyHash> inodes;
    std::unordered_map<InodeKey, std::vector<const CItem*>, InodeKeyHash> extraInodes;
    std::unordered_set<const CItem*> priorAncestors;

    for (CItemDupe* child : group->GetChildren())
    {
        const CItem* file = child->GetLinkedItem();
        if (file == nullptr) continue;
        if (!state.items.insert(file).second) continue;

        const ULONGLONG logical = file->GetSizeLogical();
        const ULONGLONG physical = file->GetSizePhysicalRaw();
        const InodeKey inode = physical != 0 ? MakeInodeKey(file) : InodeKey{};
        bool alreadyCounted = false;
        if (inode.idx != 0)
        {
            const auto [it, inserted] = inodes.try_emplace(inode, file);
            if (!inserted)
            {
                alreadyCounted = true;
                priorAncestors.clear();
                AddFolderAncestors(it->second, priorAncestors);
                auto& extras = extraInodes[inode];
                for (const CItem* extra : extras)
                    AddFolderAncestors(extra, priorAncestors);
                extras.push_back(file);
            }
        }

        for (const CItem* dir = file->GetParent(); dir != nullptr && !dir->IsTypeOrFlag(IT_MYCOMPUTER); dir = dir->GetParent())
        {
            state.items.insert(dir);
            groupAncestors.insert(dir);
            auto& stats = state.stats[dir];
            ++stats.files;
            stats.sizeLogical += logical;
            if (!alreadyCounted || !priorAncestors.contains(dir)) stats.sizePhysical += physical;
        }
    }
    if (groupAncestors.empty()) return;
    ++state.groupTotal;
    for (const CItem* dir : groupAncestors) ++state.stats[dir].groups;
}

std::pair<const CFileDupeControl::FolderFilterStats*, ULONG> CFileDupeControl::GetFolderFilterStats(const CItem* folder) const
{
    if (folder == nullptr || m_folderTree.filter.groupTotal == 0) return { nullptr, 0 };
    const auto it = m_folderTree.filter.stats.find(folder);
    return { it != m_folderTree.filter.stats.end() ? &it->second : nullptr, m_folderTree.filter.groupTotal };
}

static void FinalizeSelectionTargets(std::vector<CItem*>& targets, const CItem* focusedItem)
{
    CItem::PruneNested(targets);
    if (focusedItem == nullptr) return;
    if (const auto it = std::ranges::find(targets, focusedItem); it != targets.end())
        std::swap(targets.front(), *it);
}

bool CFileDupeControl::IsGroupHidden(CItemDupe* group) const
{
    if (!HasGroupFilter()) return false;
    if (group == nullptr || group->GetKind() != CItemDupe::NodeKind::HashGroup) return false;
    const auto& children = group->GetChildren();
    if (children.empty()) return false;

    if (COptions::HideZeroByteDuplicates)
    {
        if (const CItem* first = children.front()->GetLinkedItem(); first != nullptr && first->GetSizeLogical() == 0)
            return true;
    }

    if (COptions::HideHardlinkDuplicates)
    {
        InodeKey firstInode{};
        for (CItemDupe* child : children)
        {
            const CItem* item = child->GetLinkedItem();
            if (item == nullptr) return false;
            const InodeKey inode = MakeInodeKey(item);
            if (inode.idx == 0) return false;
            if (firstInode.idx == 0) firstInode = inode;
            else if (inode != firstInode) return false;
        }
        return firstInode.idx != 0;
    }

    return false;
}

bool CFileDupeControl::IsVisibleInFilter(CItemDupe* node) const
{
    if (node == nullptr || node->GetKind() == CItemDupe::NodeKind::Root) return true;
    if (!m_groupByFolder) return !IsGroupHidden(node);
    return m_folderTree.filter.items.empty() || m_folderTree.filter.items.contains(node->GetLinkedItem());
}

bool CFileDupeControl::HasVisibleChildren(const CTreeListItem* item) const
{
    if (item == nullptr) return false;
    const auto* dupe = static_cast<const CItemDupe*>(item);
    if (!m_groupByFolder && dupe->GetKind() == CItemDupe::NodeKind::Root && HasGroupFilter())
        return std::ranges::any_of(dupe->GetChildren(), [this](CItemDupe* g) { return !IsGroupHidden(g); });
    return item->HasChildren();
}

std::vector<CWdsListItem*> CFileDupeControl::GetTreeChildren(CTreeListItem* item)
{
    if (m_groupByFolder ? m_folderTree.filter.items.empty() : !HasGroupFilter())
        return CTreeListControl::GetTreeChildren(item);

    std::vector<CWdsListItem*> children;
    for (CItemDupe* child : static_cast<CItemDupe*>(item)->GetChildren())
        if (IsVisibleInFilter(child)) children.push_back(child);
    return children;
}

bool CFileDupeControl::OnEscapeKey()
{
    if (!IsFolderFilterActive()) return false;
    ClearFolderFilter();
    return true;
}

void CFileDupeControl::RebuildFilterAncestors()
{
    if (m_folderTree.filter.items.empty()) return;

    FilterMatchState next;
    std::unordered_set<const CItem*> groupAncestors;
    if (m_rootItem != nullptr)
    {
        for (CItemDupe* group : m_rootItem->GetChildren())
        {
            if (IsGroupHidden(group)) continue;
            if (std::ranges::any_of(group->GetChildren(), [&](CItemDupe* child) {
                    return m_folderTree.filter.items.contains(child->GetLinkedItem());
                }))
                RecordFilteredGroup(group, next, groupAncestors);
        }
    }
    for (const CItem* item : m_folderTree.filter.selection)
        if (next.items.contains(item)) next.selection.insert(item);
    m_folderTree.filter = std::move(next);
}

void CFileDupeControl::ExpandNodeQuiet(CItemDupe* node)
{
    if (node == nullptr || node->IsExpanded()) return;
    const int pos = FindTreeItem(node);
    if (pos < 0) return;

    const auto& children = node->GetChildren();
    if (!children.empty())
    {
        std::vector<CWdsListItem*> rows;
        rows.reserve(children.size());
        for (CItemDupe* child : children)
        {
            if (!IsVisibleInFilter(child)) continue;
            child->SetVisible(this, true);
            rows.push_back(child);
        }
        if (!rows.empty()) InsertListItem(pos + 1, rows);
    }
    node->SetExpanded(true);
}

void CFileDupeControl::AddFilesToFolderTree(std::span<CItem* const> files, const bool publishVisible)
{
    if (files.empty() || m_folderTree.root == nullptr) return;

    std::unordered_map<CItemDupe*, std::vector<CTreeListItem*>> visibleAdditions;
    std::vector<CItemDupe*> newRoots;
    std::vector<CItem*> chain;
    std::unordered_set<const CItem*> priorAncestors;

    for (CItem* file : files)
    {
        if (file == nullptr) continue;
        chain.clear();
        CollectFolderAncestors(file, chain);
        if (chain.empty()) continue;

        const ULONGLONG logical = file->GetSizeLogical();
        const ULONGLONG physical = file->GetSizePhysicalRaw();
        const InodeKey inode = physical != 0 ? MakeInodeKey(file) : InodeKey{};
        bool alreadyCounted = false;
        if (inode.idx != 0)
        {
            const auto [it, inserted] = m_folderTree.inodes.try_emplace(inode, file);
            if (!inserted)
            {
                alreadyCounted = true;
                priorAncestors.clear();
                AddFolderAncestors(it->second, priorAncestors);
                auto& extras = m_folderTree.extraInodes[inode];
                for (CItem* extra : extras)
                    AddFolderAncestors(extra, priorAncestors);
                extras.push_back(file);
            }
        }

        CItemDupe* parentNode = m_folderTree.root;
        for (CItem* ancestor : chain | std::views::reverse)
        {
            auto& folderNode = m_folderTree.nodes[ancestor];
            if (folderNode == nullptr)
            {
                folderNode = new CItemDupe(ancestor, CItemDupe::NodeKind::Folder);
                parentNode->AttachFolderChild(folderNode);
                if (publishVisible && IsVisibleInFilter(folderNode))
                {
                    if (parentNode == m_folderTree.root) newRoots.push_back(folderNode);
                    if (parentNode->IsVisible() && parentNode->IsExpanded())
                        visibleAdditions[parentNode].push_back(folderNode);
                }
            }
            if (alreadyCounted) alreadyCounted = priorAncestors.contains(ancestor);
            folderNode->AddFolderStats(logical, alreadyCounted ? 0 : physical);
            parentNode = folderNode;
        }

        auto* fileNode = new CItemDupe(file, CItemDupe::NodeKind::FolderFile);
        parentNode->AttachFolderChild(fileNode);
        if (publishVisible && IsVisibleInFilter(fileNode) && parentNode->IsVisible() && parentNode->IsExpanded())
            visibleAdditions[parentNode].push_back(fileNode);
    }

    if (!publishVisible) return;
    for (const auto& [parent, children] : visibleAdditions) OnChildrenAdded(parent, children);
    for (CItemDupe* top : newRoots) ExpandNodeQuiet(top);
}

void CFileDupeControl::DrainPendingAdds()
{
    if (m_pendingListAdds.empty()) return;

    const ScopedRedrawPause lock(this);
    std::vector<CItemDupe*> groups;
    std::unordered_map<CItemDupe*, std::vector<CItemDupe*>> additions;
    std::vector<CItem*> newFiles;
    std::pair<CItemDupe*, CItemDupe*> pair;
    while (m_pendingListAdds.pop(pair))
    {
        const auto& [parent, child] = pair;
        (parent == nullptr ? groups : additions[parent]).push_back(child);
    }

    // Publish groups only after their children are attached so visibility filters see full membership.
    m_rootItem->AddDupeItemChildren(groups, false);
    std::vector<CItemDupe*> shownGroups;
    bool needFolderRebuild = false;
    for (const auto& [parent, children] : additions)
    {
        const bool wasHidden = !parent->GetChildren().empty() && IsGroupHidden(parent);
        parent->AddDupeItemChildren(children, parent->IsVisible());
        const bool hidden = IsGroupHidden(parent);
        if (wasHidden && !hidden) needFolderRebuild = true;
        if (!hidden)
        {
            if (!parent->IsVisible()) shownGroups.push_back(parent);
            for (CItemDupe* child : children)
                if (CItem* file = child->GetLinkedItem()) newFiles.push_back(file);
        }
    }

    if (!m_groupByFolder && !shownGroups.empty() && m_rootItem->IsVisible() && m_rootItem->IsExpanded())
    {
        const std::vector<CTreeListItem*> rows(shownGroups.begin(), shownGroups.end());
        OnChildrenAdded(m_rootItem, rows);
    }

    const bool filterHit = IsFolderFilterActive() && !newFiles.empty() && std::ranges::any_of(additions, [&](const auto& entry) {
        return std::ranges::any_of(entry.first->GetChildren(), [&](CItemDupe* child) {
            return m_folderTree.filter.items.contains(child->GetLinkedItem());
        });
    });
    if (needFolderRebuild || filterHit)
        m_folderTree.dirty = true;
    else if (!newFiles.empty())
    {
        if (m_groupByFolder && !m_folderTree.NeedsRebuild())
            AddFilesToFolderTree(newFiles, true);
        else
            m_folderTree.dirty = true;
    }
}

bool CFileDupeControl::EnsureFolderTreeReady()
{
    DrainPendingAdds();
    if (!m_groupByFolder || !m_folderTree.NeedsRebuild()) return false;
    DisplayRoot(true, CollectExpandedFolders(), GetAllSelected<CItem>());
    return true;
}

void CFileDupeControl::NotifyViewStateChanged()
{
    Invalidate();
    if (auto* model = CWinDirStatModel::Get()) model->InvalidateSelectionCache();
    if (auto* frame = CMainFrame::Get()) frame->UpdateToolBarCommands();
}

void CFileDupeControl::RebuildFolderTree()
{
    m_folderTree.ClearTree();
    m_folderTree.root = new CItemDupe();
    if (m_rootItem != nullptr)
    {
        std::vector<CItem*> files;
        for (CItemDupe* group : m_rootItem->GetChildren())
        {
            if (IsGroupHidden(group)) continue;
            for (CItemDupe* fileNode : group->GetChildren())
                if (CItem* file = fileNode->GetLinkedItem()) files.push_back(file);
        }
        AddFilesToFolderTree(files, false);
    }
    m_folderTree.dirty = false;
}

std::unordered_set<const CItem*> CFileDupeControl::CollectExpandedFolders() const
{
    std::unordered_set<const CItem*> expandedFolders;
    for (auto* row : m_items)
    {
        auto* node = static_cast<CItemDupe*>(row);
        if (node->IsFolderNode() && node->IsExpanded()) expandedFolders.insert(node->GetLinkedItem());
    }
    return expandedFolders;
}

void CFileDupeControl::SelectResolvedTargets(std::span<CItem* const> selectedItems, const bool sort)
{
    const auto targets = ExpandSelectionTargets(selectedItems);
    if (sort) CTreeListControl::SortItems();
    for (const auto [i, target] : std::views::enumerate(targets))
        SelectItem(target, i == 0, i == 0, i == 0);
}

void CFileDupeControl::DisplayRoot(const bool rebuildFolderTree,
    const std::unordered_set<const CItem*>& expandedFolders,
    std::span<CItem* const> selectedItems,
    const bool sort)
{
    const ScopedRedrawPause lock(this);

    // Swap without calling SetRootItem(), which invokes AfterDeleteAllItems() and wipes duplicate state.
    EndDragSelect();
    m_lButtonDownItem = -1;
    DeleteAllItems();
    if (rebuildFolderTree)
    {
        RebuildFolderTree();
        RebuildFilterAncestors();
    }
    CItemDupe* root = m_groupByFolder ? m_folderTree.root : m_rootItem;
    if (root != nullptr)
    {
        std::vector<CWdsListItem*> rows;
        std::vector<CItemDupe*> stack{ root };
        while (!stack.empty())
        {
            CItemDupe* node = stack.back();
            stack.pop_back();
            node->SetVisible(this, true);
            rows.push_back(node);
            const bool shouldExpand = node == root || (m_groupByFolder && node->IsFolderNode() &&
                (node->GetTreeListParent() == root || expandedFolders.contains(node->GetLinkedItem())));
            if (!shouldExpand) continue;
            node->SetExpanded(true);
            const auto& children = node->GetChildren();
            for (auto it = children.rbegin(); it != children.rend(); ++it)
                if (IsVisibleInFilter(*it)) stack.push_back(*it);
        }
        InsertListItem(0, rows);
    }

    UpdateColumns();
    SelectResolvedTargets(selectedItems, sort);
    NotifyViewStateChanged();
}

std::vector<CTreeListItem*> CFileDupeControl::ExpandSelectionTargets(std::span<CItem* const> selectedItems)
{
    std::vector<CTreeListItem*> targets;
    if (selectedItems.empty()) return targets;

    if (!m_groupByFolder)
    {
        for (const CItem* item : selectedItems)
        {
            CItemDupe* group = GetDuplicateGroup(item);
            if (group == nullptr || !IsVisibleInFilter(group)) continue;
            const auto& children = group->GetChildren();
            if (const auto it = std::ranges::find(children, item, &CItemDupe::GetLinkedItem); it != children.end())
                targets.push_back(*it);
        }
    }
    else if (m_folderTree.root != nullptr)
    {
        for (CItem* item : selectedItems)
        {
            if (const auto it = m_folderTree.nodes.find(item); it != m_folderTree.nodes.end())
            {
                if (IsVisibleInFilter(it->second)) targets.push_back(it->second);
                continue;
            }
            const auto parentIt = m_folderTree.nodes.find(item->GetParent());
            if (parentIt == m_folderTree.nodes.end()) continue;
            const auto& children = parentIt->second->GetChildren();
            if (const auto it = std::ranges::find(children, item, &CItemDupe::GetLinkedItem);
                it != children.end() && IsVisibleInFilter(*it))
                targets.push_back(*it);
        }
    }

    std::vector<CItemDupe*> chain;
    for (CTreeListItem* target : targets)
    {
        chain.clear();
        for (CTreeListItem* p = target->GetTreeListParent(); p != nullptr; p = p->GetTreeListParent())
            chain.push_back(static_cast<CItemDupe*>(p));
        for (CItemDupe* p : chain | std::views::reverse)
            ExpandNodeQuiet(p);
    }
    return targets;
}

bool CFileDupeControl::HasSelectableDuplicateNode()
{
    for (const auto* node : GetAllSelected<CItemDupe>(true))
        if (node != nullptr && node->GetKind() != CItemDupe::NodeKind::Root) return true;
    return false;
}

CFileDupeControl::SelectedDuplicateGroups CFileDupeControl::CollectSelectedGroups(const bool visibleOnly)
{
    SelectedDuplicateGroups result;
    if (const int focused = GetNextItem(-1, LVNI_FOCUSED); focused >= 0)
        if (auto* row = GetItem(focused)) result.focusedItem = row->GetLinkedItem();

    const auto selected = GetAllSelected<CItemDupe>(true);
    std::scoped_lock lock(m_nodeTrackerMutex);
    for (CItemDupe* node : selected)
    {
        if (node == nullptr) continue;
        const auto kind = node->GetKind();
        if (kind == CItemDupe::NodeKind::HashGroup)
        {
            result.fileGroups.insert(node);
        }
        else if (kind == CItemDupe::NodeKind::HashFile || kind == CItemDupe::NodeKind::FolderFile)
        {
            if (CItem* file = node->GetLinkedItem())
            {
                result.selectedFiles.push_back(file);
                if (const auto it = m_itemToGroup.find(file); it != m_itemToGroup.end())
                    result.fileGroups.insert(it->second);
            }
        }
        else if (kind == CItemDupe::NodeKind::Folder)
        {
            if (CItem* folder = node->GetLinkedItem()) result.selectedFolders.push_back(folder);
            std::vector<CItemDupe*> stack{ node };
            while (!stack.empty())
            {
                CItemDupe* cur = stack.back();
                stack.pop_back();
                for (CItemDupe* child : cur->GetChildren())
                {
                    if (visibleOnly && !IsVisibleInFilter(child)) continue;
                    if (child->IsFolderNode()) stack.push_back(child);
                    else if (const auto it = m_itemToGroup.find(child->GetLinkedItem()); it != m_itemToGroup.end())
                        result.folderGroups.insert(it->second);
                }
            }
        }
    }
    return result;
}

void CFileDupeControl::SelectDuplicateCopies()
{
    const ScopedRedrawPause lock(this);
    EnsureFolderTreeReady();

    auto selected = CollectSelectedGroups(true);
    std::vector<CItem*> targets = std::move(selected.selectedFolders);
    for (CItemDupe* group : selected.folderGroups)
    {
        for (CItemDupe* child : group->GetChildren())
        {
            CItem* copy = child->GetLinkedItem();
            CItem* parent = copy != nullptr ? copy->GetParent() : nullptr;
            if (parent != nullptr && !parent->IsTypeOrFlag(IT_MYCOMPUTER)) targets.push_back(parent);
        }
    }
    for (CItemDupe* group : selected.fileGroups)
    {
        for (CItemDupe* child : group->GetChildren())
            if (CItem* copy = child->GetLinkedItem()) targets.push_back(copy);
    }

    FinalizeSelectionTargets(targets, selected.focusedItem);
    if (targets.empty()) return;

    EndDragSelect();
    SelectResolvedTargets(targets);
    NotifyViewStateChanged();
}

void CFileDupeControl::ClearFolderFilter()
{
    if (!IsFolderFilterActive()) return;
    const auto expanded = CollectExpandedFolders();
    const auto selected = GetAllSelected<CItem>();
    m_folderTree.filter = {};
    DisplayRoot(m_folderTree.NeedsRebuild(), expanded, selected);
}

void CFileDupeControl::ApplyFolderFilter(const SelectedDuplicateGroups& selected)
{
    FilterMatchState next;
    std::unordered_set<const CItem*> groupAncestors;
    std::vector<CItem*> partnerFolders;
    if (!selected.folderGroups.empty()) partnerFolders = selected.selectedFolders;
    std::vector<CItem*> targets = selected.selectedFolders;
    targets.append_range(selected.selectedFiles);
    std::unordered_set<const CItem*> expanded;

    for (CItemDupe* group : selected.folderGroups)
    {
        if (!selected.fileGroups.contains(group)) RecordFilteredGroup(group, next, groupAncestors);
        for (CItemDupe* child : group->GetChildren())
        {
            CItem* copy = child->GetLinkedItem();
            CItem* parent = copy != nullptr ? copy->GetParent() : nullptr;
            if (parent != nullptr && !parent->IsTypeOrFlag(IT_MYCOMPUTER)) partnerFolders.push_back(parent);
        }
    }
    for (CItemDupe* group : selected.fileGroups)
    {
        RecordFilteredGroup(group, next, groupAncestors);
        for (CItemDupe* child : group->GetChildren())
            if (const CItem* copy = child->GetLinkedItem()) AddFolderAncestors(copy, expanded);
    }

    if (next.items.empty())
    {
        ClearFolderFilter();
        return;
    }

    if (!partnerFolders.empty())
    {
        CItem::PruneNested(partnerFolders);
        for (const CItem* folder : partnerFolders) AddFolderAncestors(folder, expanded);
    }
    FinalizeSelectionTargets(targets, selected.focusedItem);

    if (!m_groupByFolder)
    {
        m_groupByFolder = true;
        COptions::GroupDuplicatesByFolder = true;
    }
    next.selection.insert_range(targets);
    m_folderTree.filter = std::move(next);
    if (m_folderTree.NeedsRebuild()) RebuildFolderTree();
    DisplayRoot(false, expanded, targets);
}

void CFileDupeControl::ToggleFolderFilter()
{
    const ScopedRedrawPause lock(this);
    EnsureFolderTreeReady();

    if (IsFolderFilterActive())
    {
        const std::unordered_set<const CItem*> selected(std::from_range, GetAllSelected<CItem>());
        if (selected.empty() || selected == m_folderTree.filter.selection)
        {
            ClearFolderFilter();
            return;
        }
    }

    ApplyFolderFilter(CollectSelectedGroups(false));
}

void CFileDupeControl::RefreshViewFilter()
{
    DrainPendingAdds();
    const auto expanded = m_groupByFolder ? CollectExpandedFolders() : std::unordered_set<const CItem*>{};
    const auto selected = GetAllSelected<CItem>();
    if (!m_groupByFolder) m_folderTree.dirty = true;
    DisplayRoot(m_groupByFolder, expanded, selected);
}

void CFileDupeControl::SavePercentColumnWidth()
{
    if (!m_groupByFolder) return;
    if (const int pctCol = SubItemToColumn(COL_ITEMDUP_PERCENT);
        pctCol >= 0 && IsColumnVisible(COL_ITEMDUP_PERCENT) && std::cmp_less(pctCol, m_columnWidths->size()))
        (*m_columnWidths)[pctCol] = GetColumnWidth(pctCol);
}

void CFileDupeControl::SetGroupByFolder(const bool enable)
{
    if (enable == m_groupByFolder && (!enable || m_folderTree.root != nullptr)) return;

    std::vector<CItem*> selected;
    for (CItemDupe* node : GetAllSelected<CItemDupe>(true))
    {
        if (enable && node->GetKind() == CItemDupe::NodeKind::HashGroup)
        {
            for (CItemDupe* child : node->GetChildren())
                if (CItem* file = child->GetLinkedItem()) selected.push_back(file);
        }
        else if (CItem* item = node->GetLinkedItem())
        {
            selected.push_back(item);
        }
    }

    DrainPendingAdds();
    if (!enable) SavePercentColumnWidth();
    m_groupByFolder = enable;
    COptions::GroupDuplicatesByFolder = enable;
    if (!enable) m_folderTree.filter = {};

    DisplayRoot(enable && m_folderTree.NeedsRebuild(), {}, selected);
}

void CFileDupeControl::UpdateColumns()
{
    if (Handle() == nullptr) return;

    std::array headers
    {
        std::pair{ static_cast<int>(COL_ITEMDUP_NAME), m_groupByFolder
            ? Localization::Lookup(IDS_COL_NAME)
            : Localization::Lookup(IDS_COL_HASH) + L" / " + Localization::Lookup(IDS_COL_NAME) },
        std::pair{ static_cast<int>(COL_ITEMDUP_PERCENT),
            Localization::Lookup(IsFolderFilterActive() ? IDS_COL_MATCH_PERCENT : IDS_COL_DUPLICATE_PERCENT) },
    };
    for (auto& [subitem, title] : headers)
    {
        const int col = SubItemToColumn(subitem);
        if (col < 0) continue;
        LVCOLUMNW lvc{ .mask = LVCF_TEXT, .pszText = title.data() };
        SendMessage(LVM_SETCOLUMNW, col, &lvc);
    }

    const int pctCol = SubItemToColumn(COL_ITEMDUP_PERCENT);
    if (pctCol < 0) return;
    const bool visible = IsColumnVisible(COL_ITEMDUP_PERCENT);
    if ((GetColumnWidth(pctCol) > 0) != visible) ApplyColumnVisibility(pctCol);

    if (visible) return;
    if (m_sorting.subitem1 == COL_ITEMDUP_PERCENT)
    {
        const int physCol = SubItemToColumn(COL_ITEMDUP_SIZE_PHYSICAL);
        const int fallbackCol = physCol >= 0 && IsColumnVisible(COL_ITEMDUP_SIZE_PHYSICAL) ? physCol : 0;
        const bool ascending = fallbackCol == 0 ? GetAscendingDefault(ColumnToSubItem(0)) : false;
        SetSorting(fallbackCol, ascending, fallbackCol, ascending);
        UpdateSortIndicator();
    }
    else if (m_sorting.subitem2 == COL_ITEMDUP_PERCENT)
    {
        SetSorting(m_sorting.column1, m_sorting.ascending1);
    }
}

CItemDupe* CFileDupeControl::GetDuplicateGroup(const CItem* item) const
{
    if (item == nullptr) return nullptr;
    std::scoped_lock lock(m_nodeTrackerMutex);
    const auto it = m_itemToGroup.find(item);
    return it != m_itemToGroup.end() ? it->second : nullptr;
}

bool CFileDupeControl::HasPartiallyDuplicatedFolderSelection()
{
    if (!m_groupByFolder) return false;
    for (const auto* node : GetAllSelected<CItemDupe>(true))
        if (node->IsFolderNode() && !node->IsFullyDuplicated()) return true;
    return false;
}

void CFileDupeControl::SortItems()
{
    if (EnsureFolderTreeReady()) return;
    CTreeListControl::SortItems();
}

void CFileDupeControl::RemoveItems(std::span<CItem* const> items, const bool deferFolderRebuild)
{
    // Exit immediately if duplicate detection is disabled
    if (!COptions::ScanForDuplicates || items.empty()) return;

    // Publish queued nodes before pruning references to items that will be refreshed.
    DrainPendingAdds();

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
                std::erase_if(it->second.items, removedFile);
                if (it->second.items.empty()) it = tracker.erase(it);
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
    if (!m_groupByFolder)
    {
        OnItemsRemoved(removed);
        for (auto* parent : changed) parent->RemoveDupeItemChildren(removed);
        m_rootItem->RemoveDupeItemChildren(removed);
        if (COptions::HideHardlinkDuplicates)
        {
            std::unordered_set<const CTreeListItem*> newlyHidden;
            for (auto* parent : changed)
                if (parent->IsVisible() && IsGroupHidden(parent)) newlyHidden.insert(parent);
            OnItemsRemoved(newlyHidden);
        }
        m_folderTree.ClearTree();
        return;
    }

    for (auto* parent : changed) parent->RemoveDupeItemChildren(removed);
    m_rootItem->RemoveDupeItemChildren(removed);
    if (deferFolderRebuild)
    {
        m_folderTree.dirty = true;
        return;
    }

    const auto expandedFolders = CollectExpandedFolders();
    auto selected = GetAllSelected<CItem>();
    std::erase_if(selected, removedFile);
    DisplayRoot(true, expandedFolders, selected);
}

void CFileDupeControl::AfterDeleteAllItems()
{
    // Snapshot hashing and warning options before new scan workers start.
    m_sampleLargeFiles = COptions::SampleLargeFiles;
    m_sampleLargeFileCount = static_cast<uint32_t>(std::clamp(
        COptions::SampleLargeFilesCount.Obj(),
        COptions::SampleLargeFilesCount.Min(), COptions::SampleLargeFilesCount.Max()));
    CHashCache::AdvanceScanEpoch();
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
    m_folderTree.ClearAll();
    UpdateColumns();

    // Delete and recreate root item
    delete m_rootItem;
    m_rootItem = new CItemDupe();
    CItemDupe* activeRoot = m_rootItem;
    if (m_groupByFolder)
    {
        m_folderTree.root = new CItemDupe();
        m_folderTree.dirty = false;
        activeRoot = m_folderTree.root;
    }
    InsertItem(0, activeRoot);
    activeRoot->SetExpanded(true);
}

size_t CFileDupeControl::GetDuplicateCount(const CItem* item) const
{
    std::scoped_lock lock(m_nodeTrackerMutex);
    const auto groupIt = m_itemToGroup.find(item);
    if (groupIt == m_itemToGroup.end()) return 0;
    const auto countIt = m_groupCounts.find(groupIt->second);
    return countIt != m_groupCounts.end() ? countIt->second : 0;
}

bool CFileDupeControl::SelectDuplicateItem(const CItem* item, const bool filterInFolderMode)
{
    auto* const tabbedView = CMainFrame::Get()->GetFileTabbedView();
    if (tabbedView == nullptr || !tabbedView->IsTabVisible(FileTab::Duplicates)) return false;

    CItemDupe* const group = GetDuplicateGroup(item);
    if (group == nullptr) return false;

    if (filterInFolderMode && m_groupByFolder)
    {
        const ScopedRedrawPause lock(this);
        EnsureFolderTreeReady();
        if (IsFolderFilterActive() && m_folderTree.filter.selection.size() == 1 &&
            m_folderTree.filter.selection.contains(item))
        {
            ClearFolderFilter();
            SetFocus();
            return true;
        }
        const auto& children = group->GetChildren();
        const auto it = std::ranges::find(children, item, &CItemDupe::GetLinkedItem);
        CItem* const file = it != children.end() ? (*it)->GetLinkedItem() : nullptr;
        if (file == nullptr) return false;
        SelectedDuplicateGroups selected;
        selected.focusedItem = file;
        selected.selectedFiles.push_back(file);
        selected.fileGroups.insert(group);
        ApplyFolderFilter(selected);
        SetFocus();
        return true;
    }

    // Clear any active hide toggle matching this group before swapping out of folder mode.
    bool clearedFilter = false;
    if (IsGroupHidden(group))
    {
        if (item->GetSizeLogical() == 0) COptions::HideZeroByteDuplicates = false;
        if (IsGroupHidden(group)) COptions::HideHardlinkDuplicates = false;
        m_folderTree.dirty = true;
        clearedFilter = true;
    }
    if (m_groupByFolder || clearedFilter)
    {
        DrainPendingAdds();
        SavePercentColumnWidth();
        m_groupByFolder = false;
        COptions::GroupDuplicatesByFolder = false;
        m_folderTree.filter = {};
        DisplayRoot(false, {}, {}, tabbedView->IsActive(FileTab::Duplicates));
    }
    tabbedView->SetActiveTab(FileTab::Duplicates);

    const auto& children = group->GetChildren();
    const auto it = std::ranges::find(children, item, &CItemDupe::GetLinkedItem);
    const CTreeListItem* target = it != children.end() ? *it : group;

    ExpandPathToItem(target);
    SelectItem(target, true, true, true);
    SetFocus();
    return true;
}

std::vector<CItemDupe*> CFileDupeControl::GetVerifiableSelectedGroups()
{
    std::vector<CItemDupe*> result;
    std::unordered_set<CItemDupe*> seen;
    const auto addGroup = [&](CItemDupe* group)
    {
        if (group != nullptr && (group->IsSampled() || group->IsCached()) && seen.insert(group).second)
            result.push_back(group);
    };

    const auto rows = GetAllSelected<CItemDupe>(true);
    std::scoped_lock lock(m_nodeTrackerMutex);
    const auto addItemGroup = [&](const CItem* item)
    {
        if (const auto it = m_itemToGroup.find(item); it != m_itemToGroup.end()) addGroup(it->second);
    };
    for (auto* node : rows)
    {
        switch (node->GetKind())
        {
        case CItemDupe::NodeKind::Root:
            for (CItemDupe* group : m_rootItem->GetChildren())
                if (!IsGroupHidden(group)) addGroup(group);
            break;
        case CItemDupe::NodeKind::HashGroup:
            addGroup(node);
            break;
        case CItemDupe::NodeKind::HashFile:
            addGroup(static_cast<CItemDupe*>(node->GetParent()));
            break;
        case CItemDupe::NodeKind::FolderFile:
            addItemGroup(node->GetLinkedItem());
            break;
        case CItemDupe::NodeKind::Folder:
        {
            std::vector<CItemDupe*> stack(node->GetChildren().begin(), node->GetChildren().end());
            while (!stack.empty())
            {
                CItemDupe* desc = stack.back();
                stack.pop_back();
                if (!IsVisibleInFilter(desc)) continue;
                if (desc->IsFolderNode()) stack.append_range(desc->GetChildren());
                else if (desc->GetKind() == CItemDupe::NodeKind::FolderFile) addItemGroup(desc->GetLinkedItem());
            }
            break;
        }
        }
    }
    return result;
}

void CFileDupeControl::VerifyDuplicateGroups(std::span<CItemDupe* const> groups, CWnd* parent)
{
    struct GroupSnapshot
    {
        CItemDupe* node = nullptr;
        bool sampled = false;
        bool expanded = false;
        std::wstring originalHash;
        std::vector<CItem*> files;
    };
    struct DiskGroup
    {
        StorageMedia media = StorageMedia::Unknown;
        std::vector<CItem*> items;
        std::shared_ptr<BlockingQueue<CItem*>> queue = std::make_shared<BlockingQueue<CItem*>>();
    };

    std::vector<GroupSnapshot> snapshots;
    snapshots.reserve(groups.size());
    ULONGLONG totalBytes = 0;
    std::unordered_map<const CItem*, StorageDeviceInfo> deviceCache;
    std::unordered_map<std::wstring, DiskGroup> byDisk;
    std::unordered_set<CItem*> queuedFiles;
    for (CItemDupe* group : groups)
    {
        GroupSnapshot snap{ group, group->IsSampled(), group->IsExpanded(), std::wstring(group->GetHash()), {} };
        for (CItemDupe* child : group->GetChildren())
        {
            CItem* const file = child->GetLinkedItem();
            if (file == nullptr) continue;
            snap.files.push_back(file);
            if (!queuedFiles.insert(file).second) continue;
            totalBytes += file->GetSizeLogical();

            const CItem* const vol = file->GetVolumeRoot();
            const auto [device, inserted] = deviceCache.try_emplace(vol);
            if (inserted) device->second = QueryVolumeDeviceInfo(vol);
            auto& disk = byDisk[device->second.key];
            disk.media = device->second.media;
            disk.items.push_back(file);
        }
        if (!snap.files.empty()) snapshots.push_back(std::move(snap));
    }
    if (queuedFiles.empty()) return;

    const std::wstring baseMessage = Localization::Lookup(IDS_PROGRESS);
    std::mutex hashesMutex;
    std::unordered_map<CItem*, std::vector<BYTE>> hashes;
    hashes.reserve(queuedFiles.size());

    CProgressDlg(totalBytes, CProgressDlg::Flags::PercentageOnly | CProgressDlg::Flags::ShowByteRate, parent, [&](CProgressDlg* progress)
    {
        std::atomic<size_t> filesDone = 0;
        progress->SetMessage(std::format(L"{}: {} / {}", baseMessage, FormatCount(0), FormatCount(queuedFiles.size())));
        std::atomic<size_t> remaining = byDisk.size();
        std::mutex doneMutex;
        std::condition_variable doneCv;

        for (auto& disk : byDisk | std::views::values)
        {
            for (CItem* file : disk.items) disk.queue->Push(file);
            const auto& q = disk.queue;
            q->StartThreads(std::min(HeavyWorkersFor(disk.media), static_cast<unsigned int>(disk.items.size())),
                [&progress, &hashesMutex, &hashes, &remaining, &doneCv, &baseMessage, &filesDone, totalFiles = queuedFiles.size(), q]
            {
                for (auto itemOpt = q->Pop(); itemOpt.has_value(); itemOpt = q->Pop())
                {
                    if (progress->IsCancelled()) break;
                    CItem* const file = itemOpt.value();
                    std::vector<BYTE> hash;
                    try { hash = file->GetFileHash(std::numeric_limits<ULONGLONG>::max(), q.get(), 0, nullptr, true, progress); }
                    catch (...) { break; }
                    {
                        std::scoped_lock lk(hashesMutex);
                        hashes.emplace(file, std::move(hash));
                    }
                    const size_t doneCount = ++filesDone;
                    progress->SetMessage(std::format(L"{}: {} / {}", baseMessage, FormatCount(doneCount), FormatCount(totalFiles)));
                }
            });
        }

        std::thread waiter([&]
        {
            for (auto& disk : byDisk | std::views::values)
            {
                disk.queue->WaitForCompletion();
                disk.queue->JoinThreads();
            }
            remaining = 0;
            doneCv.notify_all();
        });

        std::unique_lock lk(doneMutex);
        while (!doneCv.wait_for(lk, std::chrono::milliseconds(25), [&] { return remaining.load() == 0; }))
        {
            if (progress->IsCancelled())
                for (auto& disk : byDisk | std::views::values) disk.queue->CancelExecution();
        }
        waiter.join();
    }).ShowModal();

    struct PendingGroup
    {
        HashKey key;
        std::vector<CItem*> items;
        bool expanded = false;
    };
    std::vector<CItem*> filesToRemove;
    std::vector<PendingGroup> pendingGroups;
    for (const auto& snap : snapshots)
    {
        if (std::ranges::any_of(snap.files, [&](CItem* f) { return !hashes.contains(f); })) continue;

        if (!snap.sampled && std::ranges::all_of(snap.files, [&](CItem* f)
        {
            const auto& h = hashes.at(f);
            return !h.empty() && FormatHex(h, false) == snap.originalHash;
        }))
        {
            snap.node->SetCached(false);
            if (const int idx = FindTreeItem(snap.node); idx >= 0) RedrawItems(idx, idx);
            continue;
        }

        std::map<HashKey, std::vector<CItem*>> buckets;
        for (CItem* file : snap.files)
        {
            const auto& h = hashes.at(file);
            if (!h.empty()) buckets[{ file->GetSizeLogical(), h }].push_back(file);
        }

        filesToRemove.append_range(snap.files);
        for (auto& [key, bucketItems] : buckets)
            if (bucketItems.size() >= 2)
                pendingGroups.push_back({ key, std::move(bucketItems), snap.expanded });
    }
    if (filesToRemove.empty()) return;

    std::unordered_set<const CItem*> expandedFolders;
    std::vector<CItem*> selected;
    if (m_groupByFolder)
    {
        expandedFolders = CollectExpandedFolders();
        selected = GetAllSelected<CItem>();
    }

    // Batch removal across all verified snapshots so folder mode rebuilds at most once.
    RemoveItems(filesToRemove, m_groupByFolder);

    std::vector<CItemDupe*> toExpand;
    if (!pendingGroups.empty())
    {
        {
            std::scoped_lock lock(m_trackerMutex);
            for (const auto& pending : pendingGroups)
                for (CItem* file : pending.items)
                    m_sizeTracker[file->GetSizeLogical()].emplace_back(file);
        }
        for (const auto& pending : pendingGroups)
        {
            CItemDupe* const newGroup = PublishMatch(pending.key, pending.items, false, false);
            if (pending.expanded && newGroup != nullptr) toExpand.push_back(newGroup);
        }
    }

    if (m_groupByFolder)
    {
        DrainPendingAdds();
        DisplayRoot(true, expandedFolders, selected);
        return;
    }

    SortItems();
    for (CItemDupe* group : toExpand)
        if (!group->IsExpanded()) ExpandItem(group);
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

