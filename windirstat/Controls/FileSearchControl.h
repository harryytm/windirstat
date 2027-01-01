// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
#include "ItemSearch.h"
#include "TreeListControl.h"

struct SearchCriteria
{
    std::wstring term;
    bool caseSensitive = false;
    bool wholePhrase = false;
    bool regex = false;
    bool includeFiles = true;
    bool includeFolders = true;
    std::optional<ULONGLONG> sizeMinimum;
    std::optional<ULONGLONG> sizeMaximum;
    std::optional<ULONGLONG> physicalMinimum;
    std::optional<ULONGLONG> physicalMaximum;
    std::wstring owner;
    std::optional<std::wregex> termRegex;
    std::wstring requiredText;
    bool emptyFoldersOnly = false;

    bool CompilePattern();
    bool MatchesSize(const CItem* item) const;
    bool Matches(const CItem* item, CWinDirStatModel::EmptyFolderCache* emptyFolderCache = nullptr) const;
};

class CFileSearchControl final : public MessageTarget<CFileSearchControl, CTreeListControl>
{
public:
    CFileSearchControl();
    ~CFileSearchControl() override { m_singleton = nullptr; }
    bool GetAscendingDefault(int column) override;
    static CFileSearchControl* Get() { return m_singleton; }
    CItemSearch* GetRootItem() const { return m_rootItem; }
    void ProcessSearch(SearchCriteria criteria, CItem* scopeRoot = nullptr);
    void SearchEmptyFolders(std::vector<CItem*> items);
    bool HasResults() const { return !m_itemTracker.empty(); }
    void SelectAllResults();
    void RemoveItems(std::span<CItem* const> items);
    void RestoreItems();
    void AfterDeleteAllItems() override;
    static std::span<const RouteEntry> Routes();

protected:
    int GetHardlinkSubitem() const override { return COL_ITEMSEARCH_SIZE_PHYSICAL; }
    int GetDuplicateLinkSubitem() const override { return COL_ITEMSEARCH_SIZE_LOGICAL; }

    void PopulateSearchResults(SearchCriteria criteria, const std::vector<CItem*>& matchedItems,
        const std::optional<CItemSearch::SizeTotals>& totals, bool limitExceeded);
    void OnKeyDown(UINT nChar, UINT nRepCnt, UINT nFlags);
    inline static CFileSearchControl* m_singleton = nullptr;
    CItemSearch* m_rootItem = nullptr;
    std::unordered_map<CItem*, CItemSearch*> m_itemTracker;
    SearchCriteria m_criteria;
    struct RemovedItem
    {
        std::wstring path;
        ITEMTYPE type;
        bool selected;
        CItem* item;
    };
    std::vector<RemovedItem> m_removedItems;

};

inline std::span<const RouteEntry> CFileSearchControl::Routes()
{
    static constexpr std::array entries
    {
        Route::Window<&OnKeyDown>(WM_KEYDOWN),
    };
    return entries;
}
