// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "ItemSearch.h"
#include "FileSearchControl.h"
#include "FileTabbedView.h"

CFileSearchControl::CFileSearchControl() : MessageTarget(COptions::SearchViewColumnOrder.Ptr(), COptions::SearchViewColumnWidths.Ptr(), COptions::SearchViewColumnVisibility.Ptr(), LF_SEARCHLIST, false)
{
    m_singleton = this;
}

bool CFileSearchControl::GetAscendingDefault(const int column)
{
    return column == COL_ITEMSEARCH_NAME || column == COL_ITEMSEARCH_LAST_CHANGE;
}

bool SearchCriteria::CompilePattern()
{
    // Only regex and glob syntax, including bracket escapes, need a compiled pattern.
    termRegex.reset();
    requiredText.clear();
    if (term.empty() || (!regex && term.find_first_of(L"*?[") == term.npos)) return true;

    // Use the last literal run in a glob or a required regex prefix to reject impossible matches.
    if (!regex)
    {
        const auto pattern = std::wstring_view(term).substr(0, term.find_last_not_of(L"*?") + 1);
        requiredText = pattern.substr(pattern.find_last_of(L"*?[]") + 1);
    }
    else if (!term.contains(L'|'))
    {
        const auto pattern = std::wstring_view(term).substr(term.starts_with(L'^'));
        size_t length = 0;
        while (length < pattern.size() && pattern[length] < 128 && std::iswalnum(pattern[length])) ++length;
        if (length && length < pattern.size() && std::wstring_view(L"*?{").contains(pattern[length])) --length;
        requiredText = pattern.substr(0, length);
    }

    auto flags = std::regex_constants::optimize;
    if (!caseSensitive) flags |= std::regex_constants::icase;

    try
    {
        if (regex) termRegex.emplace(term, flags);
        else termRegex.emplace(GlobToRegex(term), flags);
        return true;
    }
    catch (const std::regex_error&) { return false; }
}

bool SearchCriteria::MatchesSize(const CItem* item) const
{
    if (sizeMinimum || sizeMaximum)
    {
        const auto logical = item->GetSizeLogical();
        if ((sizeMinimum && logical < *sizeMinimum) || (sizeMaximum && logical > *sizeMaximum)) return false;
    }

    // Remote items can match a logical size range even when their physical size is unknown.
    if (!physicalMinimum && !physicalMaximum) return true;
    if (!item->HasSizePhysical()) return false;
    const auto physical = item->GetSizePhysical();
    return (!physicalMinimum || physical >= *physicalMinimum) && (!physicalMaximum || physical <= *physicalMaximum);
}

bool SearchCriteria::Matches(const CItem* item, CWinDirStatModel::EmptyFolderCache* emptyFolderCache) const
{
    if (emptyFoldersOnly)
        return emptyFolderCache ? emptyFolderCache->IsEmpty(item) :
            CWinDirStatModel::EmptyFolderCache{}.IsEmpty(item);

    // Apply type and size filters before decoding remote names or matching a pattern.
    const bool fileLike = item->IsFileLike();
    const bool typeWanted = (includeFiles && fileLike) ||
        (includeFolders && item->IsTypeOrFlag(IT_DRIVE, IT_DIRECTORY) && !fileLike);
    [[msvc::forceinline_calls]] if (!typeWanted || !MatchesSize(item)) return false;

    if (!term.empty())
    {
        const auto matchesName = [this](const std::wstring_view name)
        {
            // Keep non-ASCII case folding in the regex engine.
            if (!requiredText.empty())
            {
                const auto possible = [](wchar_t a, wchar_t b)
                {
                    return a >= 128 || b >= 128 || AsciiLower(a) == AsciiLower(b);
                };
                const auto search = regex && (wholePhrase || term.front() == L'^')
                    ? name.substr(0, requiredText.size()) : name;
                [[msvc::flatten]] if (!std::ranges::contains_subrange(search, requiredText, possible)) return false;
            }

            if (termRegex) return MatchesRegex(name, *termRegex, wholePhrase);

            // Keep the common ASCII comparisons inline while preserving wide-character case mapping.
            if (wholePhrase && name.size() != term.size()) return false;
            if (caseSensitive) return name.contains(term);
            const auto lower = [](wchar_t c) { return c < 128 ? AsciiLower(c) : std::towlower(c); };
            if (term.size() > name.size()) return false;
            const auto first = lower(term.front());
            for (size_t i = 0; i <= name.size() - term.size(); ++i) [[msvc::flatten]]
            {
                if (lower(name[i]) != first) continue;
                if (std::ranges::equal(name.substr(i + 1, term.size() - 1),
                    std::wstring_view(term).substr(1), {}, lower, lower)) return true;
            }
            return false;
        };
        [[msvc::forceinline_calls]]
        if (item->IsTypeOrFlag(ITF_REMOTE) ? !matchesName(item->GetName()) : !matchesName(item->GetNameView()))
            return false;
    }

    // Query the security descriptor only after the cheaper filters have passed.
    return owner.empty() || FindStringOrdinal(FIND_FROMSTART,
        item->GetOwner(true).c_str(), -1, owner.c_str(), -1, TRUE) >= 0;
}

void CFileSearchControl::ProcessSearch(SearchCriteria criteria, CItem* scopeRoot)
{
    const auto* model = CWinDirStatModel::Get();
    if (!model->IsScanSettled()) return;
    CItem* root = scopeRoot != nullptr ? scopeRoot : model->GetRootItem();

    // Keep the previous results and their refresh criteria until matching succeeds.
    std::vector<CItem*> matchedItems;
    bool limitExceeded = false;
    std::optional<CItemSearch::SizeTotals> totals;
    const auto result = CProgressDlg(root->GetItemsCount(),
        CProgressDlg::Flags::None, GetMainWindow(),
        [&](CProgressDlg* pdlg)
    {
        // Retain the largest matches once the result limit is reached.
        const size_t maxResults = COptions::SearchMaxResults;
        const auto bySize = [](const CItem* lhs, const CItem* rhs)
        {
            return lhs->GetSizeLogical() > rhs->GetSizeLogical();
        };
        std::vector stack{ root };
        while (!stack.empty() && !pdlg->IsCancelled())
        {
            pdlg->Increment();
            CItem* current = stack.back();
            stack.pop_back();

            if (criteria.Matches(current))
            {
                if (matchedItems.size() < maxResults) matchedItems.push_back(current);
                else
                {
                    if (!std::exchange(limitExceeded, true)) std::ranges::make_heap(matchedItems, bySize);
                    if (bySize(current, matchedItems.front()))
                    {
                        std::ranges::pop_heap(matchedItems, bySize);
                        matchedItems.back() = current;
                        std::ranges::push_heap(matchedItems, bySize);
                    }
                }
            }

            // Skip hardlink summaries so files are matched only under their own folders.
            if (!current->IsLeaf() && !current->IsTypeOrFlag(IT_HLINKS)) stack.append_range(current->GetChildren());
        }
        totals = CItemSearch::CalculateTotals(matchedItems, [pdlg] { return pdlg->IsCancelled(); });

    }).ShowModal();
    if (result == -1) return;

    // Populate the collapsed tree before sorting and expanding the results.
    PopulateSearchResults(std::move(criteria), matchedItems, totals, limitExceeded || result == IDCANCEL);
}

void CFileSearchControl::PopulateSearchResults(SearchCriteria criteria, const std::vector<CItem*>& matchedItems,
    const std::optional<CItemSearch::SizeTotals>& totals, const bool limitExceeded)
{
    {
        CWaitCursor wait;
        const ScopedRedrawPause lock(this);
        SetRootItem();
        m_criteria = std::move(criteria);
        m_rootItem->SetLimitExceeded(limitExceeded);
        CollapseItem(0);
        m_itemTracker.reserve(matchedItems.size());
        for (CItem* matchedItem : matchedItems)
        {
            auto searchItem = new CItemSearch(matchedItem);
            m_itemTracker.emplace(matchedItem, searchItem);
            m_rootItem->AddSearchItemChild(searchItem);
        }

        if (totals) m_rootItem->SetTotals(*totals);
        SortItems();
        ExpandItem(0);
    }

    auto* tabs = CMainFrame::Get()->GetFileTabbedView();
    tabs->SetTabVisible(FileTab::Search, true);
    tabs->SetActiveTab(FileTab::Search);
    CMainFrame::Get()->MoveFocus(LF_SEARCHLIST);
}

void CFileSearchControl::SearchEmptyFolders(std::vector<CItem*> items)
{
    if (!CWinDirStatModel::Get()->IsScanSettled()) return;

    // Keep previous results and criteria intact until verification succeeds.
    const auto candidates = CWinDirStatModel::CollectEmptyFolders(std::move(items));
    if (candidates.empty())
    {
        PopulateSearchResults({ .emptyFoldersOnly = true }, {}, CItemSearch::SizeTotals{}, false);
        return;
    }

    std::vector<CItem*> results;
    bool limitExceeded = false;
    const auto result = CProgressDlg(candidates.size(), CProgressDlg::Flags::None, GetMainWindow(),
        [&](CProgressDlg* pdlg)
    {
        // Verify bottom-up so children are already cached before their parents are checked.
        CWinDirStatModel::EmptyFolderCache emptyFolderCache(candidates.size());
        for (CItem* item : candidates | std::views::reverse)
        {
            if (pdlg->IsCancelled()) break;
            pdlg->Increment();
            if (!emptyFolderCache.IsEmpty(item)) continue;

            if (results.size() >= COptions::SearchMaxResults)
            {
                limitExceeded = true;
                break;
            }
            results.push_back(item);
        }
    }).ShowModal();
    if (result == -1) return;

    // Verified empty folders contain no files, so their total size is zero.
    const auto totals = result == IDCANCEL ? std::nullopt : std::optional{ CItemSearch::SizeTotals{} };
    PopulateSearchResults({ .emptyFoldersOnly = true }, results, totals, limitExceeded || result == IDCANCEL);
}

void CFileSearchControl::SelectAllResults()
{
    EndDragSelect();
    if (!m_rootItem->IsExpanded()) ExpandItem(0, false);

    // Select every result row, leaving out the summary header at row 0.
    SetItemState(-1, LVIS_SELECTED, LVIS_SELECTED);
    SetItemState(0, 0, LVIS_SELECTED);
}

void CFileSearchControl::OnKeyDown(const UINT nChar, const UINT nRepCnt, const UINT nFlags)
{
    if (nChar == 'A' && IsKeyDown(VK_CONTROL) && !IsKeyDown(VK_MENU) && !IsKeyDown(VK_SHIFT))
    {
        if (HasResults() && !CWinDirStatModel::Get()->IsDeleting()) SelectAllResults();
        return;
    }

    CTreeListControl::OnKeyDown(nChar, nRepCnt, nFlags);
}

void CFileSearchControl::RemoveItems(std::span<CItem* const> items)
{
    if (items.empty() || m_itemTracker.empty()) return;

    const ScopedRedrawPause lock(this);

    // A refreshed descendant can move an ancestor across a size or empty-folder boundary.
    const bool recheckAncestors = m_criteria.emptyFoldersOnly || m_criteria.sizeMinimum ||
        m_criteria.sizeMaximum || m_criteria.physicalMinimum || m_criteria.physicalMaximum;
    const std::unordered_set<CItem*> refreshed(std::from_range, items);
    std::unordered_set<CItem*> ancestors;
    if (recheckAncestors) for (auto* item : items)
        for (auto* parent = item->GetParent(); parent != nullptr; parent = parent->GetParent())
            if (!ancestors.insert(parent).second) break;

    // Check each result against the entire refresh selection before detaching any rows.
    std::unordered_set<const CTreeListItem*> removed;
    std::erase_if(m_itemTracker, [&](const auto& pair)
    {
        const auto& [item, row] = pair;
        if (item == nullptr) return false;

        auto* root = item;
        while (root != nullptr && !refreshed.contains(root)) root = root->GetParent();
        const bool insideRefresh = root != nullptr;
        if (!insideRefresh && (!recheckAncestors || !ancestors.contains(item))) return false;

        // Preserve untouched ancestors and distinguish directories from marker objects at the same URI.
        m_removedItems.push_back({ insideRefresh ? item->GetPath() : std::wstring{},
            item->GetRawType() & IT_MASK, IsItemSelected(row), insideRefresh ? nullptr : item });
        removed.insert(row);
        return true;
    });
    m_rootItem->RemoveSearchItemChildren(removed);
}

void CFileSearchControl::RestoreItems()
{
    if (m_removedItems.empty()) return;

    // Rebind surviving results to the refreshed tree and reapply the original criteria.
    const ScopedRedrawPause lock(this);
    auto selected = GetAllSelected<CItemSearch>(true);
    const bool expanded = m_rootItem->IsExpanded();
    CollapseItem(0);
    CItem* root = CWinDirStatModel::Get()->GetRootItem();
    CItem::ChildNameIndex childNames;
    std::optional<CWinDirStatModel::EmptyFolderCache> emptyFolderCache;
    if (m_criteria.emptyFoldersOnly) emptyFolderCache.emplace(m_removedItems.size());
    for (const auto& removed : m_removedItems)
    {
        CItem* item = removed.item ? removed.item :
            root->FindItemByPath(removed.path, false, removed.type, &childNames);
        if (item == nullptr || !m_criteria.Matches(item, emptyFolderCache ? &*emptyFolderCache : nullptr)) continue;
        const auto [iter, inserted] = m_itemTracker.try_emplace(item, nullptr);
        if (inserted)
        {
            iter->second = new CItemSearch(item);
            m_rootItem->AddSearchItemChild(iter->second);
        }
        if (removed.selected) selected.push_back(iter->second);
    }
    m_removedItems.clear();
    if (expanded) ExpandItem(0, false);
    for (const auto* item : selected) SelectItem(item, false, true);
}

void CFileSearchControl::AfterDeleteAllItems()
{
    // Delete previous search results
    m_itemTracker.clear();
    m_removedItems.clear();
    m_criteria = {};

    // Delete and recreate root item
    delete m_rootItem;
    m_rootItem = new CItemSearch();
    InsertItem(0, m_rootItem);
    m_rootItem->SetExpanded(true);
}
