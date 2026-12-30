// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "TreeListControl.h"
#include "FileDupeControl.h"
#include "FileTreeControl.h"

static constexpr int AutoResizeColumnPadding = 3;

HICON CTreeListItem::GetIcon()
{
    auto* viewState = GetViewState();
    return viewState ? viewState->icon : nullptr;
}

bool CTreeListItem::DrawSubItem(const int subitem, CDC* pdc, const CRect rc, const UINT state, int* width, int* focusLeft)
{
    if (subitem != 0)
    {
        return false;
    }

    auto* viewState = GetViewState();
    if (viewState == nullptr || viewState->control == nullptr) return false;

    CRect rcNode = rc;
    CRect rcPlusMinus;
    viewState->control->DrawNode(pdc, rcNode, rcPlusMinus, this, width);

    CRect rcLabel = rc;
    rcLabel.left = rcNode.right;
    DrawLabel(viewState->control, pdc, rcLabel, state, width, focusLeft, false);

    if (width)
    {
        *width = rcLabel.right - rc.left;
    }
    else
    {
        SetPlusMinusRect(rcPlusMinus - rc.TopLeft());
        SetTitleRect(rcLabel - rc.TopLeft());
    }

    return true;
}

std::wstring CTreeListItem::GetText(int /*subitem*/) const
{
    return {};
}

void CTreeListItem::DrawPacman(CDC* pdc, const CRect& rc) const
{
    std::unique_lock lock(CTreeListControl::s_viewStateMutex);
    const auto it = CTreeListControl::s_viewStates.find(this);
    assert(it != CTreeListControl::s_viewStates.end());
    if (it != CTreeListControl::s_viewStates.end()) it->second.pacman.Draw(pdc, rc);
}

void CTreeListItem::StopPacman() const
{
    std::unique_lock lock(CTreeListControl::s_viewStateMutex);
    const auto it = CTreeListControl::s_viewStates.find(this);
    if (it != CTreeListControl::s_viewStates.end()) it->second.pacman.Stop();
}

void CTreeListItem::DrivePacman() const
{
    std::unique_lock lock(CTreeListControl::s_viewStateMutex);
    const auto it = CTreeListControl::s_viewStates.find(this);
    if (it != CTreeListControl::s_viewStates.end()) it->second.pacman.UpdatePosition();
}

int CTreeListItem::Compare(const CWdsListItem* baseOther, const int subitem) const
{
    const auto* other = static_cast<const CTreeListItem*>(baseOther);

    if (other == this) return 0;

    const auto* parent = GetTreeListParent();
    const auto* otherParent = other->GetTreeListParent();
    if (parent == otherParent) return CompareSibling(other, subitem);

    // A root always precedes its descendants regardless of the column's sort direction.
    if (!parent) return -2;
    if (!otherParent) return 2;

    // Bring both rows to the same depth before comparing their parents.
    const int depth = GetIndent();
    const int otherDepth = other->GetIndent();
    if (depth < otherDepth) return Compare(otherParent, subitem);
    if (depth > otherDepth) return parent->Compare(other, subitem);

    return parent->Compare(otherParent, subitem);
}

bool CTreeListItem::IsAncestorOf(const CTreeListItem* item) const
{
    for (auto* current = item; current; current = current->GetParent())
    {
        if (current == this) return true;
    }
    return false;
}

VIEWSTATE* CTreeListItem::GetViewState() const
{
    std::shared_lock lock(CTreeListControl::s_viewStateMutex);
    const auto it = CTreeListControl::s_viewStates.find(this);
    return it != CTreeListControl::s_viewStates.end() ? &it->second : nullptr;
}

bool CTreeListItem::IsVisible() const
{
    std::shared_lock lock(CTreeListControl::s_viewStateMutex);
    return CTreeListControl::s_viewStates.contains(this);
}

bool CTreeListItem::IsExpanded() const
{
    std::shared_lock lock(CTreeListControl::s_viewStateMutex);
    const auto it = CTreeListControl::s_viewStates.find(this);
    return it != CTreeListControl::s_viewStates.end() && it->second.isExpanded;
}

void CTreeListItem::SetExpanded(const bool expanded) const
{
    std::unique_lock lock(CTreeListControl::s_viewStateMutex);
    const auto it = CTreeListControl::s_viewStates.find(this);
    if (it != CTreeListControl::s_viewStates.end()) it->second.isExpanded = expanded;
}

void CTreeListItem::SetVisible(CTreeListControl* control, const bool visible)
{
    if (visible)
    {
        assert(control != nullptr);
        const CTreeListItem* parent = GetTreeListParent();
        const int indent = parent == nullptr ? 0 : parent->GetIndent() + 1;
        std::unique_lock lock(CTreeListControl::s_viewStateMutex);
        [[maybe_unused]] const bool inserted = CTreeListControl::s_viewStates.try_emplace(this, indent, control).second;
        assert(inserted);
        return;
    }

    std::unique_lock lock(CTreeListControl::s_viewStateMutex);
    CTreeListControl::s_viewStates.erase(this);
    lock.unlock();
    GetIconHandler()->ForgetAsyncShellInfoLookup(this);
}

int CTreeListItem::GetIndent() const
{
    auto* viewState = GetViewState();
    assert(viewState != nullptr);
    return viewState ? viewState->indent : 0;
}

CRect CTreeListItem::GetPlusMinusRect() const
{
    auto* viewState = GetViewState();
    assert(viewState != nullptr);
    return viewState ? viewState->rcPlusMinus : CRect{};
}

void CTreeListItem::SetPlusMinusRect(const CRect& rc) const
{
    auto* viewState = GetViewState();
    assert(viewState != nullptr);
    if (viewState != nullptr) viewState->rcPlusMinus = rc;
}

CRect CTreeListItem::GetTitleRect() const
{
    auto* viewState = GetViewState();
    assert(viewState != nullptr);
    return viewState ? viewState->rcTitle : CRect{};
}

void CTreeListItem::SetTitleRect(const CRect& rc) const
{
    auto* viewState = GetViewState();
    assert(viewState != nullptr);
    if (viewState != nullptr) viewState->rcTitle = rc;
}

/////////////////////////////////////////////////////////////////////////////
// CTreeListControl

CTreeListControl::CTreeListControl(std::vector<int>* columnOrder, std::vector<int>* columnWidths, std::vector<int>* columnVisibility, const LOGICAL_FOCUS logicalFocus, const bool blockFirstColumnReorder)
    : MessageTarget(columnOrder, columnWidths, columnVisibility)
    , m_logicalFocus(logicalFocus)
    , m_blockFirstColumnReorder(blockFirstColumnReorder)
{
}

CTreeListControl::~CTreeListControl()
{
    ClearViewStates();
}

bool CTreeListControl::DeleteAllItems()
{
    ClearViewStates();
    return CWdsListControl::DeleteAllItems();
}

void CTreeListControl::ClearViewStates()
{
    m_expandedWidths.clear();
    std::unique_lock lock(s_viewStateMutex);
    std::erase_if(s_viewStates, [this](const auto& entry) { return entry.second.control == this; });
}

bool CTreeListControl::CreateExtended(const DWORD dwExStyle, DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, const UINT nID)
{
    dwStyle |= LVS_OWNERDRAWFIXED;

    const bool bRet = Create(dwStyle, rect, pParentWnd, nID);
    if (bRet && dwExStyle)
    {
        SetExtendedStyle(GetExtendedStyle() | dwExStyle);
    }
    return bRet;
}

bool CTreeListControl::IsItemSelected(const CTreeListItem* item) const
{
    const int itempos = FindTreeItem(item);
    return itempos != -1 && (GetItemState(itempos, LVIS_SELECTED) & LVIS_SELECTED) != 0;
}

void CTreeListControl::SelectItem(const CTreeListItem* item, const bool deselect, const bool focus, const bool scroll)
{
    const int itempos = FindTreeItem(item);
    if (itempos == -1) return;

    if (deselect) DeselectAll();
    SetItemState(itempos, LVIS_SELECTED, LVIS_SELECTED);
    if (focus)
    {
        SetItemState(itempos, LVIS_FOCUSED, LVIS_FOCUSED);
        SetSelectionMark(itempos);
    }
    if (scroll) EnsureItemVisible(GetItem(itempos));
}

void CTreeListControl::SetRootItem(CTreeListItem* root)
{
    DeleteAllItems();
    AfterDeleteAllItems();
    Invalidate();

    if (root != nullptr)
    {
        InsertItem(0, root);
        ExpandItem(0);
        AutoShrinkColumn();
    }
}

void CTreeListControl::ExpandPathToItem(const CTreeListItem* item)
{
    if (item == nullptr)
    {
        return;
    }

    // Create vector containing all path components
    std::vector<const CTreeListItem*> paths;
    for (const CTreeListItem* p = item; p != nullptr; p = p->GetTreeListParent())
    {
        paths.push_back(p);
    }

    int parent = 0;
    for (const auto* path : paths | std::views::reverse)
    {
        int index = FindTreeItem(path);
        if (index == -1)
        {
            ExpandItem(parent, false);
            index = FindTreeItem(path);

            // The expansion can show a node that groups the item, such as a folder's <Files>
            if (const CTreeListItem* group = path->GetTreeListParent(); index == -1 && group != GetItem(parent))
            {
                ExpandItem(FindTreeItem(group), false);
                index = FindTreeItem(path);
            }
        }
        else
        {
            for (int k = parent + 1; k < index; k++)
            {
                // Do not collapse if in multiple selection mode (holding control)
                if (!IsKeyDown(VK_CONTROL)) CollapseItem(k);
                index = FindTreeItem(path);
            }
        }
        parent = index;
    }

    AutoResizeProportionColumn(nullptr, {}, true);
    const int targetIndex = FindTreeItem(paths[0]);
    if (targetIndex != -1) EnsureItemVisible(GetItem(targetIndex));
    if (targetIndex == -1 || !COptions::AutomaticallyResizeColumns || IsStretchSnapped()) return;

    auto* targetItem = GetItem(targetIndex);
    const int w = GetSubItemWidth(targetItem, 0);
    if (const auto* targetParent = targetItem->GetTreeListParent(); targetParent != nullptr)
    {
        if (const auto it = m_expandedWidths.find(targetParent); it != m_expandedWidths.end() && it->second > 0)
        {
            it->second = std::max(it->second, w);
        }
        else if (const int parentIndex = FindTreeItem(targetParent); parentIndex != -1)
        {
            m_expandedWidths[targetParent] = std::max(MeasureExpandedWidth(GetItem(parentIndex)), w);
        }
    }
    if (GetColumnWidth(0) < w + 5)
    {
        SetColumnWidthKeepSnap(0, w + 5, false);
    }
}

void CTreeListControl::OnItemDoubleClick(const int i)
{
    auto* treeItem = GetItem(i);
    if (treeItem == nullptr) return;

    // Get the linked item (for most controls this is the same as the tree item)
    const auto* item = treeItem->GetLinkedItem();

    // If it's a file or archive container, open it unless deletions still run
    if (item != nullptr && item->IsRealFile())
    {
        if (!CWinDirStatModel::Get()->IsDeleting()) CWinDirStatModel::OpenItem(item);
    }
    else
    {
        // Otherwise, toggle expansion
        ToggleExpansion(i);
    }
}

void CTreeListControl::InsertItem(const int i, CTreeListItem* item)
{
    item->SetVisible(this, true);
    InsertListItem(i, { item });
}

bool CTreeListControl::DeleteItem(const int i)
{
    auto* item = GetItem(i);
    if (item == nullptr) return false;

    const CTreeListItem* focusAfterDelete = nullptr;
    if ((GetItemState(i, LVIS_SELECTED | LVIS_FOCUSED) & (LVIS_SELECTED | LVIS_FOCUSED)) != 0)
    {
        const int itemIndent = item->GetIndent();
        for (int j = i + 1; j < GetItemCount(); ++j)
        {
            const auto* candidate = GetItem(j);
            if (candidate == nullptr || candidate->GetIndent() < itemIndent) break;
            if (candidate->GetIndent() == itemIndent && candidate->GetTreeListParent() == item->GetTreeListParent())
            {
                focusAfterDelete = candidate;
                break;
            }
        }

        if (focusAfterDelete == nullptr)
        {
            focusAfterDelete = item->GetTreeListParent();
        }
    }

    auto* parent = item->GetTreeListParent();
    bool shrink = m_expandedWidths.erase(item) > 0;
    item->SetExpanded(false);
    item->SetVisible(this, false);
    const bool deleted = CWdsListControl::DeleteItem(i);

    if (const int target = FindTreeItem(focusAfterDelete); target != -1)
    {
        SetItemState(target, LVIS_FOCUSED, LVIS_FOCUSED);
        SetSelectionMark(target);
    }
    if (COptions::AutomaticallyResizeColumns && COptions::AutomaticallyResizeColumnsShrink &&
        !IsStretchSnapped() && parent != nullptr && m_expandedWidths.contains(parent))
    {
        m_expandedWidths[parent] = MeasureExpandedWidth(parent);
        shrink = true;
    }
    if (shrink) AutoShrinkColumn();
    return deleted;
}

void CTreeListControl::DrawNode(CDC* pDC, CRect& rcRest, CRect& rcPlusMinus, const CTreeListItem* item, int* width) const
{
    if (item == nullptr) return;

    const int rowHeight = GetRowHeight();
    const int indentStep = rowHeight * 7 / 8;
    const int indentationLevel = item->GetIndent();
    CRect remainingRect = rcRest;
    constexpr int expanderPadding = 3;
    remainingRect.left += GetGeneralLeftIndent() + expanderPadding;

    // Handle root item (depth 0) - no indent or expander
    if (indentationLevel == 0)
    {
        rcRest.right = remainingRect.left;
        if (width != nullptr) *width = rcRest.Width();
        return;
    }

    remainingRect.left += (indentationLevel - 1) * indentStep;

    rcRest.right = remainingRect.left + rowHeight;
    if (width != nullptr)
    {
        *width = rcRest.Width();
        return;
    }

    if (HasVisibleChildren(item))
    {
        const CRect nodeRect(remainingRect.left, remainingRect.top, rcRest.right, remainingRect.bottom);
        pDC->DrawTreeExpander(nodeRect, item->IsExpanded());
    }

    // Set up plus/minus hit rect for click detection
    const int boxHalf = ((rowHeight / 2) | 1) / 2;
    const int lineCenterX = remainingRect.left + rowHeight / 2;
    const int centerY = remainingRect.top + rowHeight / 2;
    rcPlusMinus = CRect(lineCenterX - boxHalf, centerY - boxHalf,
        lineCenterX + boxHalf + 1, centerY + boxHalf + 1);
}

void CTreeListControl::OnLButtonDown(const UINT nFlags, const CPoint point)
{
    SuppressHoverToolTip(point);
    m_lButtonDownItem = -1;

    const int i = HitTest(point);
    if (i == -1)
    {
        return;
    }

    const CRect rc = GetWholeSubitemRect(i, 0);
    const CPoint pt = point - rc.TopLeft();

    const CTreeListItem* item = GetItem(i);
    if (item == nullptr) return;

    m_lButtonDownItem = i;

    if (item->GetPlusMinusRect().Contains(pt))
    {
        m_lButtonDownOnPlusMinusRect = true;
        ToggleExpansion(i);
        return;
    }

    m_lButtonDownOnPlusMinusRect = false;
    if (CItem* hardlink = HitTestHardlink(point); hardlink != nullptr && NavigateHardlink(hardlink)) return;
    if (CItem* dupe = HitTestDuplicate(point); dupe != nullptr && CFileDupeControl::Get() != nullptr &&
        CFileDupeControl::Get()->SelectDuplicateItem(dupe, this == CFileDupeControl::Get()))
    {
        m_lButtonDownItem = -1;
        return;
    }
    CListCtrl::OnLButtonDown(nFlags, point);
}

CTreeListItem* CTreeListControl::HitTestSubitem(const CPoint point, const int subitem) const
{
    const int row = HitTest(point);
    if (row < 0) return nullptr;
    const int column = SubItemToColumn(subitem);
    return column >= 0 && GetWholeSubitemRect(row, column).Contains(point) ? GetItem(row) : nullptr;
}

CItem* CTreeListControl::HitTestHardlink(const CPoint point) const
{
    const int subitem = GetHardlinkSubitem();
    if (subitem < 0) return nullptr;
    const auto* model = CWinDirStatModel::Get();
    if (model == nullptr || !model->IsScanSettled()) return nullptr;
    CTreeListItem* const treeItem = HitTestSubitem(point, subitem);
    if (treeItem == nullptr) return nullptr;
    // Keep raw CItem* in All Files so IT_HLINKS_FILE retains its identity instead of unwrapping.
    CItem* const item = m_logicalFocus == LF_FILETREE ? static_cast<CItem*>(treeItem) : treeItem->GetLinkedItem();
    return item != nullptr && item->IsTypeOrFlag(ITF_HARDLINK, IT_HLINKS_FILE) ? item : nullptr;
}

bool CTreeListControl::NavigateHardlink(CItem* item)
{
    // A file leads to its expanded hardlink index; an index entry leads back to the file.
    const bool toIndex = item->IsTypeOrFlag(ITF_HARDLINK);
    CItem* target = toIndex ? item->FindHardlinksIndexItem() : item->GetLinkedItem();
    auto* tree = CFileTreeControl::Get();
    if (target == nullptr || tree == nullptr || (!toIndex && target == item)) return false;

    m_lButtonDownItem = -1;

    auto* model = CWinDirStatModel::Get();
    model->ClearReselectChildStack();
    CMainFrame::Get()->MoveFocus(LF_FILETREE);
    tree->ExpandPathToItem(target);
    if (toIndex)
    {
        tree->ExpandItem(target);
        if (const int pos = tree->FindTreeItem(target), count = target->GetTreeListChildCount(); pos >= 0 && count > 0)
            tree->EnsureVisible(std::min(pos + count, tree->GetItemCount() - 1), false);
    }
    tree->SelectItem(target, true, true, true);
    model->NotifyPanes(MODEL_CHANGE_SELECTION_REFRESH);
    return true;
}

CItem* CTreeListControl::HitTestDuplicate(const CPoint point) const
{
    const int subitem = GetDuplicateLinkSubitem();
    if (subitem < 0 || !CWinDirStatModel::Get()->IsScanSettled()) return nullptr;
    const auto* const tabbedView = CMainFrame::Get()->GetFileTabbedView();
    if (tabbedView == nullptr || !tabbedView->IsTabVisible(FileTab::Duplicates)) return nullptr;
    auto* const treeItem = HitTestSubitem(point, subitem);
    CItem* const item = treeItem != nullptr ? treeItem->GetLinkedItem() : nullptr;
    return item != nullptr && item->IsTypeOrFlag(ITF_DUPLICATE) ? item : nullptr;
}

bool CTreeListControl::OnSetCursor(WindowRef /*pWnd*/, const UINT nHitTest, UINT /*message*/)
{
    if (const auto point = nHitTest == HTCLIENT ? GetClientCursorPos() : std::nullopt; point && HasLinkAt(*point))
    {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return true;
    }
    return CallDefaultHandler() != 0;
}

void CTreeListControl::OnLButtonDblClk(UINT /*nFlags*/, const CPoint point)
{
    SuppressHoverToolTip(point);
    CallDefaultHandler();

    if (m_lButtonDownItem == -1)
    {
        return;
    }

    if (m_lButtonDownOnPlusMinusRect) return;

    OnItemDoubleClick(m_lButtonDownItem);
}

void CTreeListControl::EmulateInteractiveSelection(const CTreeListItem* item)
{
    // see if any special keys are set so we can emulate them
    const auto vkFlag =
        (IsKeyDown(VK_SHIFT) ? MK_SHIFT : 0) |
        (IsKeyDown(VK_CONTROL) ? MK_CONTROL : 0);

    // make sure the item is selectable
    ExpandPathToItem(item);
    EnsureItemVisible(item);

    // get the item's relative offset
    const int itemIndex = FindTreeItem(item);
    if (itemIndex == -1) return;

    // The native list only deselects on a drag-free release, which emulated clicks never produce
    if (vkFlag == MK_CONTROL && (GetItemState(itemIndex, LVIS_SELECTED) & LVIS_SELECTED) != 0)
    {
        SetItemState(itemIndex, LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SetSelectionMark(itemIndex);
        return;
    }

    RECT rect = {};
    GetItemRect(itemIndex, rect, LVIR_BOUNDS);
    const CRect clientRect = GetClientRect();
    IntersectRect(&rect, &rect, &clientRect);
    const LPARAM lparam = MAKELPARAM(rect.left, rect.top);

    // send the selection message
    if (vkFlag == 0) DeselectAll();
    (void)SendMessage(WM_LBUTTONDOWN, MK_LBUTTON | vkFlag, lparam);
    (void)SendMessage(WM_LBUTTONUP, MK_LBUTTON | vkFlag, lparam);
}

void CTreeListControl::ToggleExpansion(const int i)
{
    const auto* item = GetItem(i);
    if (item == nullptr) return;

    if (item->IsExpanded()) CollapseItem(i);
    else ExpandItem(i);
}

int CTreeListControl::MeasureExpandedWidth(CTreeListItem* parent)
{
    CClientDC dc(this);
    const GdiObjectSelection sofont(&dc, GetFont());
    int maxwidth = GetSubItemWidth(parent, 0, &dc);
    const int parentIndent = parent->GetIndent();
    if (const int start = FindTreeItem(parent); start != -1)
    {
        for (int k = start + 1, c = 0, limit = GetItemCount(); k < limit && c < 50; ++k)
        {
            auto* child = GetItem(k);
            if (child == nullptr || child->GetIndent() <= parentIndent) break;
            if (child->GetIndent() == parentIndent + 1)
            {
                maxwidth = std::max(maxwidth, GetSubItemWidth(child, 0, &dc));
                ++c;
            }
        }
    }
    return maxwidth;
}

void CTreeListControl::OnFontSizeChanged(const int oldPercent, const int newPercent)
{
    CWdsListControl::OnFontSizeChanged(oldPercent, newPercent);
    for (auto& expandedWidth : m_expandedWidths | std::views::values) expandedWidth = 0;
}

void CTreeListControl::RefreshColumnWidth()
{
    if (!IsWindow(m_hWnd)) return;
    AutoResizeProportionColumn(nullptr, {}, true);
    if (IsStretchSnapped())
    {
        for (auto& expandedWidth : m_expandedWidths | std::views::values) expandedWidth = 0;
        FitStretchColumn();
        return;
    }
    if (!COptions::AutomaticallyResizeColumns || GetItemCount() == 0) return;

    int maxWidth = 0;
    for (auto& [expandedItem, expandedWidth] : m_expandedWidths)
    {
        if (const int index = FindTreeItem(expandedItem); index != -1)
        {
            expandedWidth = MeasureExpandedWidth(GetItem(index));
            maxWidth = std::max(maxWidth, expandedWidth);
        }
    }
    if (auto* root = GetItem(0); root != nullptr)
    {
        maxWidth = std::max(maxWidth, GetSubItemWidth(root, 0));
    }

    if (COptions::AutomaticallyResizeColumnsShrink) AutoShrinkColumn();
    else if (maxWidth > 0 && GetColumnWidth(0) < maxWidth + AutoResizeColumnPadding)
    {
        SetColumnWidthKeepSnap(0, maxWidth + AutoResizeColumnPadding, false);
    }
}

void CTreeListControl::AutoShrinkColumn()
{
    if (!COptions::AutomaticallyResizeColumns || !COptions::AutomaticallyResizeColumnsShrink || IsStretchSnapped()) return;

    int width = m_defaultColumnWidths.empty() ? ScaleForDpi(100) : m_defaultColumnWidths[0];
    for (auto& [expandedItem, expandedWidth] : m_expandedWidths)
    {
        if (expandedWidth <= 0)
        {
            if (const int index = FindTreeItem(expandedItem); index != -1)
            {
                expandedWidth = MeasureExpandedWidth(GetItem(index));
            }
        }
        width = std::max(width, expandedWidth);
    }
    if (auto* root = GetItem(0); root != nullptr)
    {
        width = std::max(width, GetSubItemWidth(root, 0));
    }

    if (GetColumnWidth(0) != width + AutoResizeColumnPadding)
    {
        SetColumnWidthKeepSnap(0, width + AutoResizeColumnPadding, false);
    }
}

void CTreeListControl::AutoResizeProportionColumn(const CTreeListItem* contextItem, const std::vector<CWdsListItem*>& children, const bool checkShrink)
{
    if (m_logicalFocus != LF_FILETREE || !COptions::AutomaticallyResizeColumns) return;

    const int colIndex = SubItemToColumn(COL_SIZE_PROPORTION);
    if (colIndex < 0) return;

    int maxIndent = 0;
    if (!children.empty())
    {
        maxIndent = static_cast<const CItem*>(contextItem)->GetIndent();
        for (const auto* child : children)
        {
            maxIndent = std::max(maxIndent, static_cast<const CItem*>(child)->GetIndent());
        }
    }
    else
    {
        for (int row = 0, count = GetItemCount(); row < count; ++row)
        {
            maxIndent = std::max(maxIndent, static_cast<const CItem*>(GetItem(row))->GetIndent());
        }
    }

    const int targetWidth = CItem::GetSizeProportionWidth() + 30 + maxIndent * ScaleForDpi(COptions::SizeProportionIndent);
    if ((checkShrink && COptions::AutomaticallyResizeColumnsShrink) ? GetColumnWidth(colIndex) != targetWidth : GetColumnWidth(colIndex) < targetWidth)
    {
        SetColumnWidthKeepSnap(colIndex, targetWidth);
    }
}

void CTreeListControl::CollapseItem(const int i)
{
    const CTreeListItem* item = GetItem(i);
    if (item == nullptr || !item->IsExpanded()) return;

    CWaitCursor wc;
    const int parentIndent = item->GetIndent();
    int descendants = 0;
    bool hadWidth = false;
    for (int k = i + 1, count = GetItemCount(); k < count; ++k)
    {
        CTreeListItem* child = GetItem(k);
        if (child->GetIndent() <= parentIndent) break;
        hadWidth |= m_expandedWidths.erase(child) > 0;
        child->SetVisible(this, false);
        descendants++;
    }
    hadWidth |= m_expandedWidths.erase(item) > 0;

    // Move focus to the parent before removing a focused descendant.
    if (descendants > 0)
    {
        const int focused = GetNextItem(-1, LVNI_FOCUSED);
        if (focused > i && focused <= i + descendants) SetItemState(i, LVIS_FOCUSED, LVIS_FOCUSED);
        RemoveListItem(i + 1, descendants);
    }
    item->SetExpanded(false);
    RedrawItems(i, i);
    if (hadWidth) AutoShrinkColumn();
    AutoResizeProportionColumn(nullptr, {}, true);
}

bool CTreeListControl::SelectedItemCanToggle()
{
    bool found = false;
    for (int i = GetFirstSelectedIndex(); i >= 0; i = GetNextSelectedIndex(i))
    {
        const auto* item = GetItem(i);
        if (!item) continue;
        if (!HasVisibleChildren(item)) return false;
        found = true;
    }
    return found;
}

void CTreeListControl::ToggleSelectedItem()
{
    for (const auto& item : GetAllSelected(true))
    {
        ToggleExpansion(FindTreeItem(item));
    }
}

void CTreeListControl::ExpandItem(const int i, const bool scroll)
{
    CTreeListItem* item = GetItem(i);
    if (item == nullptr || item->IsExpanded()) return;

    CWaitCursor wc;

    std::vector<CWdsListItem*> children = GetTreeChildren(item);
    for (auto* child : children)
    {
        static_cast<CTreeListItem*>(child)->SetVisible(this, true);
    }

    if (COptions::AutomaticallyResizeColumns && scroll && !IsStretchSnapped())
    {
        CClientDC dc(this);
        GdiObjectSelection sofont(&dc, GetFont());
        int maxwidth = GetSubItemWidth(item, 0, &dc);
        for (const auto [c, child] : std::views::enumerate(children))
        {
            // Limit text measurement to the first 50 rows for large folders.
            if (c >= 50) break;
            maxwidth = std::max(maxwidth, GetSubItemWidth(child, 0, &dc));
        }

        m_expandedWidths[item] = maxwidth;
        if (GetColumnWidth(0) < maxwidth)
        {
            SetColumnWidthKeepSnap(0, maxwidth + AutoResizeColumnPadding, false);
        }
    }
    else
    {
        m_expandedWidths.try_emplace(item, 0);
    }

    const bool sortChildrenOnly = m_logicalFocus == LF_FILETREE && CWinDirStatModel::Get()->IsScanSettled();
    if (sortChildrenOnly) std::ranges::stable_sort(children, std::cref(m_sorting));
    InsertListItem(i + 1, children);
    item->SetExpanded(true);

    // Sort at end so we do not invalidate position data
    if (!children.empty() && !sortChildrenOnly) SortItems();

    if (scroll) AutoResizeProportionColumn(item, children, false);
}

std::vector<CWdsListItem*> CTreeListControl::GetTreeChildren(CTreeListItem* item)
{
    const int count = item->GetTreeListChildCount();
    std::vector<CWdsListItem*> children;
    children.reserve(count);
    for (int i = 0; i < count; ++i) children.push_back(item->GetTreeListChild(i));
    return children;
}

void CTreeListControl::OnKeyDown(const UINT nChar, UINT /*nRepCnt*/, UINT /*nFlags*/)
{
    ClearHoverToolTip();
    // Handle common key navigation if logical focus is set
    if (m_logicalFocus != LF_NONE)
    {
        if (nChar == VK_TAB)
        {
            CMainFrame::Get()->MoveFocus(LF_EXTLIST);
            return;
        }
        if (nChar == VK_ESCAPE)
        {
            if (!OnEscapeKey()) CMainFrame::Get()->MoveFocus(LF_NONE);
            return;
        }
    }

    if (nChar != VK_RIGHT && nChar != VK_LEFT && nChar != VK_SPACE)
    {
        CallDefaultHandler();
        return;
    }
    if (const auto* selected = GetFirstSelectedItem())
    {
        if (nChar == VK_RIGHT)
        {
            const int selectedIndex = FindTreeItem(selected);
            if (selectedIndex == -1) return;

            if (selected->IsExpanded() && HasVisibleChildren(selected))
            {
                const CTreeListItem* child = GetItem(selectedIndex + 1);
                SelectItem(child, true, true);
                EnsureItemVisible(child);
            }
            else if (HasVisibleChildren(selected))
            {
                ExpandItem(selectedIndex);
                if (const int expandedIndex = FindTreeItem(selected); expandedIndex != -1)
                {
                    EnsureItemVisible(GetItem(expandedIndex + 1));
                }
            }
            return;
        }
        if (nChar == VK_LEFT)
        {
            if (selected->IsExpanded())
            {
                CollapseItem(FindTreeItem(selected));
                EnsureItemVisible(selected);
            }
            else if (const CTreeListItem* parent = selected->GetTreeListParent(); parent != nullptr)
            {
                SelectItem(parent, true, true);
                EnsureItemVisible(parent);
            }
            return;
        }
        if (nChar == VK_SPACE)
        {
            if (HasVisibleChildren(selected))
            {
                ToggleExpansion(FindTreeItem(selected));
                return;
            }
        }
    }

    CallDefaultHandler();
}

LRESULT CTreeListControl::OnSelectionChanged(const WPARAM wParam, const LPARAM lParam)
{
    const auto selectedItems = GetAllSelected(true);
    if (selectedItems.size() >= 2)
    {
        const ScopedRedrawPause lock(this);
        std::unordered_set<CTreeListItem*> selectedSet;
        selectedSet.reserve(selectedItems.size());
        for (auto* item : selectedItems)
        {
            if (auto* checkItem = item->GetAncestorCheckItem())
                selectedSet.insert(checkItem);
        }

        for (auto* item : selectedItems)
        {
            auto* checkItem = item->GetAncestorCheckItem();
            if (checkItem == nullptr || !selectedSet.contains(checkItem)) continue;

            for (auto* parent = checkItem->GetTreeListParent(); parent != nullptr; parent = parent->GetTreeListParent())
            {
                if (!selectedSet.contains(parent)) continue;
                const int idx = FindTreeItem(item);
                if (idx != -1) ExcludeFromSelection(idx);
                selectedSet.erase(checkItem);
                break;
            }
        }
    }

    return CWdsListControl::OnSelectionChanged(wParam, lParam);
}

void CTreeListControl::OnChildAdded(const CTreeListItem* parent, CTreeListItem* child)
{
    OnChildrenAdded(parent, std::span<CTreeListItem* const>(&child, 1));
}

void CTreeListControl::OnChildrenAdded(const CTreeListItem* parent, std::span<CTreeListItem* const> children)
{
    if (children.empty() || !parent->IsExpanded()) return;

    const int parentPos = FindTreeItem(parent);
    if (parentPos == -1) return;

    // Every visible row belongs to the single root. Only nested branches need a boundary search.
    const int itemCount = GetItemCount();
    int insertPos = parentPos == 0 ? itemCount : parentPos + 1;
    const int parentIndent = parent->GetIndent();
    while (insertPos < itemCount)
    {
        const auto* item = GetItem(insertPos);
        if (item == nullptr || item->GetIndent() <= parentIndent) break;

        ++insertPos;
    }

    std::vector<CWdsListItem*> items;
    items.reserve(children.size());
    for (CTreeListItem* child : children)
    {
        child->SetVisible(this, true);
        items.push_back(child);
    }
    InsertListItem(insertPos, items);
    RedrawItems(parentPos, parentPos);
}

void CTreeListControl::OnChildRemoved(const CTreeListItem* parent, const CTreeListItem* child)
{
    if (!parent->IsVisible())
    {
        return;
    }

    if (parent->IsExpanded())
    {
        for (const int i : std::views::iota(0, child->GetTreeListChildCount()))
        {
            OnChildRemoved(child, child->GetTreeListChild(i));
        }

        const int c = FindTreeItem(child);
        assert(c != -1);
        DeleteItem(c);
    }

    const int p = FindTreeItem(parent);
    assert(p != -1);
    RedrawItems(p, p);
}

void CTreeListControl::OnItemsRemoved(const std::unordered_set<const CTreeListItem*>& items)
{
    if (items.empty()) return;

    const auto* focused = GetItem(GetNextItem(-1, LVNI_FOCUSED));
    const CTreeListItem* focusParent = nullptr;
    const CTreeListItem* focusAfterDelete = nullptr;
    std::unordered_set<CTreeListItem*> affectedParents;
    bool hadWidth = false;
    int removedIndent = -1;

    // Visible descendants follow their parent, so whole branches can be detached in one pass.
    RemoveListItems([&](CWdsListItem* row)
    {
        auto* item = static_cast<CTreeListItem*>(row);
        const int indent = item->GetIndent();
        if (removedIndent >= 0 && indent <= removedIndent) removedIndent = -1;
        if (removedIndent == -1 && items.contains(item)) removedIndent = indent;
        if (removedIndent == -1)
        {
            if (focusParent != nullptr && focusAfterDelete == nullptr && item->GetTreeListParent() == focusParent)
                focusAfterDelete = item;
            return false;
        }

        if (item == focused)
        {
            focusParent = item->GetTreeListParent();
            while (focusParent != nullptr && !focusParent->IsVisible()) focusParent = focusParent->GetTreeListParent();
        }
        if (auto* parent = item->GetTreeListParent(); parent != nullptr && m_expandedWidths.contains(parent))
        {
            affectedParents.insert(parent);
        }
        hadWidth |= m_expandedWidths.erase(item) > 0;
        item->SetVisible(this, false);
        return true;
    });

    // Keep keyboard navigation on the next surviving sibling or its parent.
    if (const int target = FindTreeItem(focusAfterDelete != nullptr ? focusAfterDelete : focusParent); target != -1)
    {
        SetItemState(target, LVIS_FOCUSED, LVIS_FOCUSED);
        SetSelectionMark(target);
    }
    if (COptions::AutomaticallyResizeColumns && COptions::AutomaticallyResizeColumnsShrink && !IsStretchSnapped())
    {
        for (auto* parent : affectedParents)
        {
            if (m_expandedWidths.contains(parent)) m_expandedWidths[parent] = MeasureExpandedWidth(parent);
        }
    }
    if (hadWidth || !affectedParents.empty()) AutoShrinkColumn();
}

void CTreeListControl::OnRemovingAllChildren(const CTreeListItem* parent)
{
    if (!parent->IsVisible())
    {
        return;
    }

    const int p = FindTreeItem(parent);
    assert(p != -1);

    CollapseItem(p);
}

void CTreeListControl::EnsureItemVisible(const CTreeListItem* item)
{
    if (!item) return;
    const int i = FindTreeItem(item);
    if (i == -1) return;
    EnsureVisible(i, false);

    // Scroll to show the beginning of the Name column.
    if (const int nameLeft = GetWholeSubitemRect(i, 0).left; nameLeft != 0)
    {
        Scroll(CSize(nameLeft, 0));
    }
}

void CTreeListControl::OnItemContextMenu(const CPoint pt)
{
    CPoint point = pt;
    const bool fromKeyboard = point == CPoint(-1, -1);
    int i = fromKeyboard ? GetNextItem(-1, LVNI_FOCUSED) : -1;
    if (i == -1) i = GetSelectionMark();
    if (i == -1) return;

    const CTreeListItem* item = GetItem(i);
    if (item == nullptr) return;
    const CRect rc = GetWholeSubitemRect(i, 0);
    const CRect rcTitle = item->GetTitleRect() + rc.TopLeft();

    if (fromKeyboard) point = ToScreen(CPoint(rcTitle.left, rcTitle.bottom));

    m_contextMenu = CMenu::LoadResource(IDR_POPUP_TREE);
    Localization::UpdateMenu(m_contextMenu);
    const auto sub = m_contextMenu.GetSubMenu(0);
    if (sub == nullptr) return;

    if (CWinDirStatModel::Get()->GetTreeSelectionTarget() == nullptr) sub.Remove(ID_TREELIST_SELECT, MF_BYCOMMAND);

    // Populate default menu items
    if (!HasVisibleChildren(item))
    {
        sub.Remove(0); // Remove "Expand/Collapse" item
        sub.Remove(0); // Remove separator
        sub.SetDefaultItem(ID_CLEANUP_OPEN_SELECTED);
    }
    else
    {
        const auto& command = Localization::Lookup(item->IsExpanded() && HasVisibleChildren(item) ?
            IDS_COLLAPSE : IDS_EXPAND);
        sub.Modify(ID_POPUP_TOGGLE, MF_BYCOMMAND | MF_STRING, ID_POPUP_TOGGLE, command);
        sub.SetDefaultItem(ID_POPUP_TOGGLE);
    }

    // Duplicate-only commands stay hidden outside the duplicate list.
    if (m_logicalFocus != LF_DUPELIST)
    {
        for (const UINT id : { ID_CLEANUP_VERIFY_DUPLICATES, ID_CLEANUP_CREATE_HARDLINK,
            ID_VIEW_GROUP_DUPLICATES_BY_FOLDER, ID_DUPE_SELECT_COPIES, ID_DUPE_FILTER_BRANCHES,
            ID_DUPE_HIDE_ZERO_BYTE, ID_DUPE_HIDE_HARDLINKS })
            sub.Remove(id, MF_BYCOMMAND);
    }

    // Search result selection applies only in the search results list.
    if (m_logicalFocus != LF_SEARCHLIST)
    {
        sub.Remove(ID_SEARCH_SELECT_ALL, MF_BYCOMMAND);
    }

    // Update dynamic menu items
    CMainFrame::Get()->UpdateDynamicMenuItems(sub, m_contextMenu);

    // Keep the popup off the label: horizontally at the cursor and vertically
    // above or below the label. ShowPopup() achieves this when we exclude the
    // label rectangle extended to full screen width.

    TPMPARAMS tp{ .cbSize = sizeof(tp) };
    tp.rcExclude = ToScreen(rcTitle);

    const CRect desktop(::GetDesktopWindow());

    tp.rcExclude.left = desktop.left;
    tp.rcExclude.right = desktop.right;

    constexpr int overlap = 2; // a little vertical overlapping
    tp.rcExclude.top += overlap;
    tp.rcExclude.bottom -= overlap;

    sub.ShowPopup(TPM_LEFTALIGN | TPM_LEFTBUTTON, point, GetMainWindow(), &tp);
}

void CTreeListControl::OnSetFocus(WindowRef /*pOldWnd*/)
{
    CallDefaultHandler();
    if (m_logicalFocus != LF_NONE && CMainFrame::Get() != nullptr)
    {
        CMainFrame::Get()->SetLogicalFocus(m_logicalFocus);
    }
}

bool CTreeListControl::OnHeaderEndDrag(NMHDR* pNMHDR, LRESULT* pResult) const
{
    if (!m_blockFirstColumnReorder)
    {
        *pResult = false;
        return false;
    }

    // Do not allow first column to be re-ordered
    const LPNMHEADERW hdr = reinterpret_cast<LPNMHEADERW>(pNMHDR);
    const bool block = (hdr->iItem == 0 || hdr->pitem->iOrder == 0);
    *pResult = block;
    return block;
}
