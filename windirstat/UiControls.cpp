// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"

// -----------------------------------------------------------------------------
// List selection
// -----------------------------------------------------------------------------
std::span<const RouteEntry> CListCtrl::Routes()
{
    static constexpr std::array routes
    {
        Route::Window<&OnWindowPosChanging>(WM_WINDOWPOSCHANGING),
        Route::Window<&OnWindowPosChanged>(WM_WINDOWPOSCHANGED),
        Route::Window<&OnFitStretch>(WmFitStretch),
        Route::Window<&OnLButtonDown>(WM_LBUTTONDOWN),
        Route::Window<&OnMouseMove>(WM_MOUSEMOVE),
        Route::Window<&OnLButtonUp>(WM_LBUTTONUP),
        Route::Window<&OnRButtonDown>(WM_RBUTTONDOWN),
        Route::Window<&OnCaptureChanged>(WM_CAPTURECHANGED),
        Route::Window<&OnTimer>(WM_TIMER),
        Route::Window<&OnDestroy>(WM_DESTROY),
    };
    return routes;
}

CListCtrl::DragMetrics CListCtrl::GetDragMetrics() const
{
    int top = 0;
    if (const auto header = GetHeader(); header.Handle() != nullptr && header.IsWindowVisible())
    {
        if (const CRect hr = header.GetWindowRect(); hr.Height() > 0) top = hr.Height();
    }
    const int bottom = std::max<int>(top + 1, GetClientRect().bottom);
    RECT r{};
    const int rowHeight = GetItemRect(0, r, LVIR_BOUNDS) && r.bottom > r.top ? (r.bottom - r.top) : 20;
    return { top, bottom, rowHeight };
}

int CListCtrl::DragAutoScrollDelta(const int y, const int top, const int bottom, const int rowHeight)
{
    const int step = std::max(rowHeight, 1);
    if (y < top) return -std::clamp((top - y) / step + 1, 1, 5);
    if (y >= bottom) return std::clamp((y - bottom) / step + 1, 1, 5);
    return 0;
}

void CListCtrl::SyncDragScrollTimer(const int delta)
{
    if (Handle() == nullptr) return;
    if (delta != 0 && !m_dragScrollTimer)
    {
        ::SetTimer(Handle(), DragScrollTimerId, 50, nullptr);
        m_dragScrollTimer = true;
    }
    else if (delta == 0 && m_dragScrollTimer)
    {
        ::KillTimer(Handle(), DragScrollTimerId);
        m_dragScrollTimer = false;
    }
}

bool CListCtrl::BeginDragSelect(const int row, const UINT nFlags, const bool toggleMode)
{
    if ((GetStyle() & LVS_SINGLESEL) != 0 || row < 0 || row >= GetItemCount()) return false;

    EndDragSelect();
    SetFocus();

    const int prevFocus = GetNextItem(-1, LVNI_FOCUSED);
    const bool ctrl = (nFlags & MK_CONTROL) != 0;
    const bool shift = (nFlags & MK_SHIFT) != 0;
    if (shift)
    {
        int anchor = GetSelectionMark();
        if (anchor < 0 || anchor >= GetItemCount()) anchor = row;
        if (!ctrl) SetItemState(-1, 0, LVIS_SELECTED);
        const auto [first, last] = std::minmax({ anchor, row });
        for (int r = first; r <= last; ++r)
        {
            if (ctrl) m_dragSavedState.try_emplace(r, (GetItemState(r, LVIS_SELECTED) & LVIS_SELECTED) != 0);
            SetItemState(r, LVIS_SELECTED, LVIS_SELECTED);
        }
        SetItemState(row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        m_dragAnchor = anchor;
        m_dragCurrent = row;
        m_dragAdditive = ctrl;
        m_dragInvert = false;
    }
    else if (ctrl || toggleMode)
    {
        const bool wasSelected = (GetItemState(row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        const bool target = !wasSelected;
        m_dragSavedState[row] = wasSelected;
        SetItemState(row, target ? (LVIS_SELECTED | LVIS_FOCUSED) : LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SetSelectionMark(row);
        m_dragAnchor = row;
        m_dragCurrent = row;
        m_dragAdditive = true;
        m_dragInvert = true;
    }
    else
    {
        SetItemState(-1, 0, LVIS_SELECTED);
        SetItemState(row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SetSelectionMark(row);
        m_dragAnchor = row;
        m_dragCurrent = row;
        m_dragAdditive = false;
        m_dragInvert = false;
    }

    // Owner-drawn ListView does not always repaint the previous focused row when LVIS_FOCUSED moves.
    if (prevFocus >= 0 && prevFocus != row) RedrawItems(prevFocus, prevFocus);

    // Synthetic clicks (e.g. EmulateInteractiveSelection) arrive without physical LMB down.
    if (::GetKeyState(VK_LBUTTON) < 0)
    {
        SetCapture();
    }
    else
    {
        m_dragAnchor = -1;
        m_dragCurrent = -1;
        m_dragSavedState.clear();
    }
    return true;
}

void CListCtrl::ExcludeFromSelection(const int row)
{
    if (IsDragSelecting()) m_dragExcludedRows.push_back(row);
    SetItemState(row, 0, LVIS_SELECTED);
}

void CListCtrl::UpdateDragSelect(const CPoint point)
{
    if (m_dragAnchor < 0) return;
    const int count = GetItemCount();
    if (count <= 0 || m_dragAnchor >= count)
    {
        EndDragSelect();
        return;
    }

    const CRect client = GetClientRect();
    const auto [top, bottom, rowHeight] = GetDragMetrics();
    const CPoint hitPt(client.left + 1, std::clamp<int>(point.y, top, bottom - 1));
    int row = HitTest(hitPt);
    if (row < 0) row = point.y < top ? std::clamp(GetTopIndex(), 0, count - 1) : count - 1;

    if (row >= 0 && row != m_dragCurrent)
    {
        const auto [oldFirst, oldLast] = std::minmax({ m_dragAnchor, m_dragCurrent });
        const auto [newFirst, newLast] = std::minmax({ m_dragAnchor, row });
        m_dragCurrent = row;

        // Restore hidden selected descendants before a span shrinks or Ctrl toggles a previously selected row.
        if (m_dragAdditive || newFirst > oldFirst || newLast < oldLast)
        {
            for (const int r : m_dragExcludedRows) SetItemState(r, LVIS_SELECTED, LVIS_SELECTED);
            m_dragExcludedRows.clear();
        }

        auto applySpan = [&](const int first, const int last, const bool entered)
        {
            const int clampedLast = std::min(last, count - 1);
            for (int r = first; r <= clampedLast; ++r)
            {
                if (entered)
                {
                    const bool saved = m_dragAdditive ?
                        m_dragSavedState.try_emplace(r, (GetItemState(r, LVIS_SELECTED) & LVIS_SELECTED) != 0).first->second :
                        false;
                    SetItemState(r, (!m_dragInvert || !saved) ? LVIS_SELECTED : 0, LVIS_SELECTED);
                }
                else
                {
                    const auto it = m_dragAdditive ? m_dragSavedState.find(r) : m_dragSavedState.end();
                    const bool restore = it != m_dragSavedState.end() && it->second;
                    SetItemState(r, restore ? LVIS_SELECTED : 0, LVIS_SELECTED);
                }
            }
        };

        if (oldFirst < newFirst) applySpan(oldFirst, std::min(oldLast, newFirst - 1), false);
        if (oldLast > newLast) applySpan(std::max(oldFirst, newLast + 1), oldLast, false);
        if (newFirst < oldFirst) applySpan(newFirst, std::min(newLast, oldFirst - 1), true);
        if (newLast > oldLast) applySpan(std::max(newFirst, oldLast + 1), newLast, true);
        const int prevFocus = GetNextItem(-1, LVNI_FOCUSED);
        SetItemState(row, LVIS_FOCUSED, LVIS_FOCUSED);
        if (prevFocus >= 0 && prevFocus != row) RedrawItems(prevFocus, prevFocus);
    }

    SyncDragScrollTimer(DragAutoScrollDelta(point.y, top, bottom, rowHeight));
}

void CListCtrl::EndDragSelect()
{
    if (!IsDragSelecting()) return;

    if (m_dragScrollTimer)
    {
        if (Handle() != nullptr) ::KillTimer(Handle(), DragScrollTimerId);
        m_dragScrollTimer = false;
    }
    m_dragAnchor = -1;
    m_dragCurrent = -1;
    m_dragSavedState.clear();
    m_dragExcludedRows.clear();
    if (Handle() != nullptr && ::GetCapture() == Handle()) ::ReleaseCapture();
}

void CListCtrl::OnLButtonDown(const UINT nFlags, const CPoint point)
{
    if (const int row = HitTest(point); row >= 0 && BeginDragSelect(row, nFlags)) return;
    CallDefaultHandler();
}

void CListCtrl::OnMouseMove(const UINT nFlags, const CPoint point)
{
    if (IsDragSelecting())
    {
        if ((nFlags & MK_LBUTTON) == 0) EndDragSelect();
        else UpdateDragSelect(point);
        return;
    }
    CallDefaultHandler();
}

void CListCtrl::OnLButtonUp(UINT, const CPoint point)
{
    if (IsDragSelecting())
    {
        // Mouse movement may be coalesced before the button release reaches the list.
        UpdateDragSelect(point);
        EndDragSelect();
        return;
    }
    CallDefaultHandler();
}

void CListCtrl::OnRButtonDown(UINT, CPoint)
{
    if (IsDragSelecting()) EndDragSelect();
    CallDefaultHandler();
}

void CListCtrl::OnCaptureChanged(WindowRef)
{
    if (IsDragSelecting()) EndDragSelect();
    CallDefaultHandler();
}

void CListCtrl::OnTimer(const UINT_PTR nIDEvent)
{
    if (nIDEvent == DragScrollTimerId)
    {
        if (!IsDragSelecting() || ::GetKeyState(VK_LBUTTON) >= 0)
        {
            EndDragSelect();
            return;
        }
        const auto pt = GetClientCursorPos();
        if (!pt)
        {
            EndDragSelect();
            return;
        }
        const auto [top, bottom, rowHeight] = GetDragMetrics();
        if (const int delta = DragAutoScrollDelta(pt->y, top, bottom, rowHeight); delta != 0)
        {
            Scroll(CSize(0, delta * rowHeight));
            UpdateDragSelect(*pt);
        }
        else
        {
            SyncDragScrollTimer(0);
        }
        return;
    }
    CallDefaultHandler();
}

void CListCtrl::OnDestroy()
{
    EndDragSelect();
    CallDefaultHandler();
}

void CListCtrl::SetStretchColumn(const int column, const int minWidth, const int snapThreshold)
{
    m_stretchColumn = column;
    m_minStretchWidth = std::max(0, minWidth);
    m_snapThreshold = std::max(0, snapThreshold);
    m_snapped = true;
    m_pendingSnapColumn = -1;
    if (m_stretchColumn >= 0) FitStretchColumn();
}

void CListCtrl::SetColumnWidthKeepSnap(const int column, const int width, const bool refit)
{
    if (Handle() == nullptr) return;
    const int oldWidth = GetColumnWidth(column);
    if (oldWidth == width) return;

    if (!refit || !m_snapped || m_stretchColumn < 0 || column == m_stretchColumn)
    {
        const ScopedValue guard(m_fittingColumns, true);
        SetColumnWidth(column, width);
        return;
    }

    const ScopedRedrawPause listPause(this);
    const auto header = GetHeader();
    if (header.Handle() != nullptr) header.SetRedraw(false);
    {
        const ScopedValue guard(m_fittingColumns, true);
        // Shrink the stretch column before widening another column so SB_HORZ never flashes.
        if (width > oldWidth && m_stretchColumn < header.GetItemCount())
        {
            SetColumnWidth(m_stretchColumn, std::max(m_minStretchWidth, GetColumnWidth(m_stretchColumn) - (width - oldWidth)));
        }
        SetColumnWidth(column, width);
    }
    FitStretchColumn();
    if (header.Handle() != nullptr)
    {
        header.SetRedraw(true);
        header.Invalidate(false);
    }
}

void CListCtrl::UpdateStretchSnap()
{
    if (m_stretchColumn < 0 || Handle() == nullptr) return;
    const int count = GetHeader().GetItemCount();
    const int clientWidth = GetClientRect().Width();
    int totalWidth = 0;
    for (int col = 0; col < count; ++col) totalWidth += GetColumnWidth(col);
    m_pendingSnapColumn = -1;
    m_snapped = (clientWidth > 0 && totalWidth == clientWidth);
    if (m_snapped) m_lastFitClientWidth = clientWidth;
}

void CListCtrl::FitStretchColumn(const int clientWidthOverride)
{
    if (!m_snapped || m_stretchColumn < 0 || m_fittingColumns || Handle() == nullptr) return;
    const int count = GetHeader().GetItemCount();
    const int clientWidth = clientWidthOverride > 0 ? clientWidthOverride : GetClientRect().Width();
    if (m_stretchColumn >= count || clientWidth <= 0) return;

    m_lastFitClientWidth = clientWidth;
    const ScopedValue guard(m_fittingColumns, true);

    auto sumOtherWidth = [&]
    {
        int total = 0;
        for (int col = 0; col < count; ++col)
        {
            if (col != m_stretchColumn) total += GetColumnWidth(col);
        }
        return total;
    };

    int otherWidth = sumOtherWidth();
    if (m_snapThreshold == 0)
    {
        const int maxOtherWidth = std::max(0, clientWidth - m_minStretchWidth);
        if (otherWidth > maxOtherWidth)
        {
            const int clampCol = m_stretchColumn > 0 ? m_stretchColumn - 1 : 1;
            if (clampCol < count)
            {
                const int adjusted = std::max(0, GetColumnWidth(clampCol) - (otherWidth - maxOtherWidth));
                if (GetColumnWidth(clampCol) != adjusted) SetColumnWidth(clampCol, adjusted);
                otherWidth = sumOtherWidth();
            }
        }
    }

    const int target = std::max(m_minStretchWidth, clientWidth - otherWidth);
    if (GetColumnWidth(m_stretchColumn) == target) return;

    // Suppress ScrollWindowEx blits when static columns sit to the right of the stretch column.
    const bool pauseRedraw = m_stretchColumn < count - 1 && IsWindowVisible();
    const auto header = pauseRedraw ? GetHeader() : CHeaderCtrl{};
    const bool pauseHeader = header.Handle() != nullptr && header.IsWindowVisible();
    if (pauseRedraw) SetRedraw(false);
    if (pauseHeader) header.SetRedraw(false);
    SetColumnWidth(m_stretchColumn, target);
    if (pauseHeader)
    {
        header.SetRedraw(true);
        header.Invalidate(false);
    }
    if (pauseRedraw)
    {
        SetRedraw(true);
        Invalidate();
    }
}

void CListCtrl::ScheduleFitStretch(const bool force)
{
    // Defer column resize out of WM_SIZE so LVM_SETCOLUMNWIDTH never re-enters LVM_SETITEMCOUNT.
    if ((!force && !m_snapped) || m_stretchColumn < 0 || m_fittingColumns || m_fitPending || Handle() == nullptr) return;
    m_fitPending = true;
    ::PostMessageW(Handle(), WmFitStretch, 0, 0);
}

void CListCtrl::OnFitStretch()
{
    m_fitPending = false;
    const int col = std::exchange(m_pendingSnapColumn, -1);
    if (col >= 0 && Handle() != nullptr && !m_fittingColumns && col < GetHeader().GetItemCount())
    {
        const ScopedValue guard(m_fittingColumns, true);
        SetColumnWidth(col, m_pendingSnapWidth);
        m_snapped = true;
        m_lastFitClientWidth = GetClientRect().Width();
        return;
    }
    FitStretchColumn();
}

LRESULT CListCtrl::OnWindowPosChanging(WPARAM, const LPARAM lParam)
{
    auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
    if (wp != nullptr && (wp->flags & SWP_NOSIZE) == 0 &&
        m_snapped && m_stretchColumn >= 0 && !m_fittingColumns && Handle() != nullptr)
    {
        // Shrink the stretch column before SysListView32 processes WM_SIZE so SB_HORZ never flashes.
        // Checking SWP_NOSIZE skips LVM_SETITEMCOUNT scrollbar-toggle resizes, avoiding comctl32 re-entrancy.
        const int currentClientWidth = GetClientRect().Width();
        const int newClientWidth = wp->cx - (GetWindowRect().Width() - currentClientWidth);
        if (newClientWidth > 0 && newClientWidth < currentClientWidth) FitStretchColumn(newClientWidth);

        // Suppress stale bit-copy when static columns sit to the right of the stretch column.
        if (m_stretchColumn < GetHeader().GetItemCount() - 1) wp->flags |= SWP_NOCOPYBITS;
    }
    return CallDefaultHandler();
}

LRESULT CListCtrl::OnWindowPosChanged(WPARAM, const LPARAM lParam)
{
    const LRESULT result = CallDefaultHandler();
    if (Handle() != nullptr && GetClientRect().Width() != m_lastFitClientWidth)
    {
        const auto* wp = reinterpret_cast<const WINDOWPOS*>(lParam);
        if (wp != nullptr && (wp->flags & SWP_NOSIZE) == 0)
            FitStretchColumn();
        else
            ScheduleFitStretch();
    }
    return result;
}

MessageResult CListCtrl::OnNotify(const WPARAM wParam, const LPARAM lParam)
{
    const auto header = reinterpret_cast<NMHDR*>(lParam);
    if (header == nullptr || header->hwndFrom != GetHeader().Handle() ||
        m_stretchColumn < 0 || m_fittingColumns ||
        (header->code != HDN_ITEMCHANGINGW && header->code != HDN_ITEMCHANGEDW &&
         header->code != HDN_ENDTRACKW && header->code != HDN_DIVIDERDBLCLICKW))
    {
        return CWnd::OnNotify(wParam, lParam);
    }

    const int count = GetHeader().GetItemCount();
    const auto* nmh = reinterpret_cast<NMHEADERW*>(header);
    if (header->code == HDN_DIVIDERDBLCLICKW && m_snapped &&
        nmh->iItem >= 0 && nmh->iItem < count && nmh->iItem != m_stretchColumn)
    {
        const ScopedRedrawPause listPause(this);
        const auto headerCtrl = GetHeader();
        if (headerCtrl.Handle() != nullptr) headerCtrl.SetRedraw(false);
        MessageResult result{};
        {
            const ScopedValue guard(m_fittingColumns, true);
            result = CWnd::OnNotify(wParam, lParam);
            if (!result) result = CallDefaultHandler();
        }
        FitStretchColumn();
        if (headerCtrl.Handle() != nullptr)
        {
            headerCtrl.SetRedraw(true);
            headerCtrl.Invalidate(false);
        }
        return result;
    }
    const bool hasWidth = count >= 2 && nmh->pitem != nullptr && (nmh->pitem->mask & HDI_WIDTH) != 0;

    auto totalColumnWidth = [&](const int overrideCol = -1, const int overrideWidth = 0)
    {
        int total = 0;
        for (int col = 0; col < count; ++col) total += (col == overrideCol) ? overrideWidth : GetColumnWidth(col);
        return total;
    };

    if (m_snapThreshold == 0 && hasWidth)
    {
        if (header->code == HDN_ITEMCHANGINGW)
        {
            if (nmh->iItem == m_stretchColumn && m_stretchColumn == count - 1) return 1;
            if (nmh->iItem >= 0 && nmh->iItem < count && nmh->iItem != m_stretchColumn)
            {
                int otherNonStretch = 0;
                for (int col = 0; col < count; ++col)
                {
                    if (col != m_stretchColumn && col != nmh->iItem) otherNonStretch += GetColumnWidth(col);
                }
                const int maxWidth = std::max(0, GetClientRect().Width() - otherNonStretch - m_minStretchWidth);
                if (nmh->pitem->cxy > maxWidth && GetColumnWidth(nmh->iItem) >= maxWidth) return 1;
            }
        }
        else if (header->code == HDN_ITEMCHANGEDW && nmh->iItem >= 0 && nmh->iItem < count && nmh->iItem != m_stretchColumn)
        {
            const MessageResult result = CWnd::OnNotify(wParam, lParam);
            FitStretchColumn();
            return result;
        }
    }
    else if (m_snapThreshold > 0 && count >= 2)
    {
        if (header->code == HDN_ITEMCHANGINGW && hasWidth &&
            nmh->iItem >= 0 && nmh->iItem < count && GetColumnWidth(nmh->iItem) > 0)
        {
            const int clientWidth = GetClientRect().Width();
            const int proposedTotal = totalColumnWidth(nmh->iItem, nmh->pitem->cxy);
            const int delta = clientWidth - proposedTotal;
            if (clientWidth > 0 && std::abs(delta) <= m_snapThreshold)
            {
                const int snappedWidth = std::max(0, nmh->pitem->cxy + delta);
                if (GetColumnWidth(nmh->iItem) != snappedWidth)
                {
                    const ScopedValue guard(m_fittingColumns, true);
                    SetColumnWidth(nmh->iItem, snappedWidth);
                    m_snapped = true;
                    m_lastFitClientWidth = clientWidth;
                }
                return 1;
            }
        }
        if (header->code == HDN_ENDTRACKW)
        {
            const MessageResult result = CWnd::OnNotify(wParam, lParam);
            if (nmh->iItem >= 0 && nmh->iItem < count)
            {
                const int colWidth = hasWidth ? nmh->pitem->cxy : GetColumnWidth(nmh->iItem);
                const int clientWidth = GetClientRect().Width();
                const int proposedTotal = totalColumnWidth(nmh->iItem, colWidth);
                const int delta = clientWidth - proposedTotal;
                if (clientWidth > 0 && std::abs(delta) <= m_snapThreshold)
                {
                    m_pendingSnapColumn = nmh->iItem;
                    m_pendingSnapWidth = std::max(0, colWidth + delta);
                    ScheduleFitStretch(true);
                }
                else
                {
                    m_pendingSnapColumn = -1;
                    m_snapped = (clientWidth > 0 && proposedTotal == clientWidth);
                }
            }
            return result;
        }
        if (header->code == HDN_ITEMCHANGEDW && hasWidth)
        {
            const MessageResult result = CWnd::OnNotify(wParam, lParam);
            if (m_pendingSnapColumn < 0)
            {
                const int clientWidth = GetClientRect().Width();
                m_snapped = (clientWidth > 0 && totalColumnWidth() == clientWidth);
            }
            return result;
        }
    }

    return CWnd::OnNotify(wParam, lParam);
}

// -----------------------------------------------------------------------------
// Class-owned theme drawing
// -----------------------------------------------------------------------------
MessageResult CDarkHeaderListCtrl::OnNotify(const WPARAM wParam, const LPARAM lParam)
{
    const auto header = reinterpret_cast<NMHDR*>(lParam);
    if (header != nullptr && header->hwndFrom == GetHeader().Handle() &&
        header->code == NM_CUSTOMDRAW && DarkMode::IsDarkModeActive())
    {
        // Native headers need the dialog's text color in dark mode.
        const auto draw = reinterpret_cast<NMCUSTOMDRAW*>(header);
        if (draw->dwDrawStage == CDDS_ITEMPREPAINT) ::SetTextColor(draw->hdc, DarkMode::SystemColor(COLOR_BTNTEXT));
        return draw->dwDrawStage == CDDS_PREPAINT ? CDRF_NOTIFYITEMDRAW : CDRF_DODEFAULT;
    }

    return CListCtrl::OnNotify(wParam, lParam);
}

void CSplitterWnd::DrawBackground(CDC& dc, const CRect& rect) const
{
    const COLORREF paneFace = DarkMode::SystemColor(DarkMode::IsDarkModeActive() ? COLOR_MENUBAR : COLOR_BTNFACE);
    COLORREF paneEdge = paneFace;
    if (!DarkMode::IsDarkModeActive())
    {
        paneEdge = GetSysColor(COLOR_3DSHADOW);
        const SmartPointer toolbarTheme(CloseThemeData, OpenThemeData(m_hWnd, VSCLASS_TOOLBAR));
        COLORREF themeEdge{};
        if (toolbarTheme.IsValid() &&
            SUCCEEDED(GetThemeColor(toolbarTheme, TP_BUTTON, 0, TMT_EDGESHADOWCOLOR, &themeEdge)))
            paneEdge = themeEdge;
    }

    dc.FillSolidRect(rect, DarkMode::SystemColor(DarkMode::IsDarkModeActive() ? COLOR_WINDOWFRAME : COLOR_BTNFACE));
    for (const int index : { 0, 1 })
    {
        const CWnd* pane = GetPane(index);
        if (pane == nullptr || !IsWindow(pane->m_hWnd) || pane->IsSplitterWindow())
            continue;

        CRect paneRect = GetChildWindowRect(pane->Handle());
        paneRect.Inflate(1, 1);
        dc.Draw3dRect(paneRect, paneEdge, paneEdge);
    }
}

void CSplitterWnd::OnPaint()
{
    CPaintDC dc(this);
    const CRect rect = GetClientRect();
    DrawBackground(dc, rect);
}

bool CToolTipCtrl::Create(CWnd* pParentWnd)
{
    if (!CreateEx(WS_EX_TOPMOST | WS_EX_TRANSPARENT, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CRect(), pParentWnd, 0)) return false;
    if (DarkMode::IsDarkModeActive()) DarkMode::AdjustControls(Handle());
    return true;
}

HBRUSH CToolBar::OnCtlColor(CDC* dc, WindowRef, const UINT type)
{
    const HBRUSH brush = DarkMode::OnCtlColor(dc, type);
    return brush != nullptr ? brush : reinterpret_cast<HBRUSH>(CallDefaultHandler());
}

static COLORREF ToolBarBackground()
{
    return DarkMode::IsDarkModeActive() ? DarkMode::SystemColor(COLOR_MENUBAR) : GetSysColor(COLOR_WINDOW);
}

void CToolBar::OnCustomDraw(NMHDR* pNMHDR, LRESULT* pResult) const
{
    switch (auto* customDraw = reinterpret_cast<LPNMTBCUSTOMDRAW>(pNMHDR); customDraw->nmcd.dwDrawStage)
    {
    case CDDS_PREPAINT:
        CDC::Borrow(customDraw->nmcd.hdc).FillSolidRect(GetClientRect(), ToolBarBackground());
        *pResult = CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
        break;
    case CDDS_ITEMPREPAINT:
        customDraw->clrText = DarkMode::SystemColor(COLOR_BTNTEXT);
        *pResult = TBCDRF_USECDCOLORS | CDRF_DODEFAULT;
        break;
    case CDDS_POSTPAINT:
        if (const CRect rect = GetClientRect(); (GetStyle() & CCS_VERT) == 0 && GetVisibleWidth() > rect.right)
            if (const int visibleRight = GetVisibleWidth(rect.right); visibleRight < rect.right)
                CDC::Borrow(customDraw->nmcd.hdc).FillSolidRect(
                    visibleRight, rect.top, rect.right - visibleRight, rect.Height(), ToolBarBackground());
        *pResult = CDRF_DODEFAULT;
        break;
    default:
        *pResult = CDRF_DODEFAULT;
        break;
    }
}

bool CToolBarOverflowPopup::Create(CWnd* parent)
{
    constexpr auto className = L"WdsToolBarOverflowPopup";
    m_owner = parent;
    return RegisterWindowClass(className, CS_DROPSHADOW, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1)) &&
        CreateEx(WS_EX_TOOLWINDOW, className, nullptr, WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, parent->Handle(), nullptr) &&
        m_bar.Create(this, WDS_TOOLBAR_OVERFLOW_ID, WS_VISIBLE | CCS_VERT | TBSTYLE_WRAPABLE, TBSTYLE_EX_MIXEDBUTTONS);
}

void CToolBarOverflowPopup::Dismiss()
{
    if (IsWindowVisible()) ShowWindow(SW_HIDE);
    if (m_trigger) m_trigger.SendMessage(TB_PRESSBUTTON, WDS_TOOLBAR_OVERFLOW_ID, FALSE);
    if (m_bar.Handle())
    {
        m_bar.SendNativeMessage(TB_SETIMAGELIST);
        m_bar.SendNativeMessage(TB_SETDISABLEDIMAGELIST);
    }
    m_source = nullptr;
}

bool CToolBarOverflowPopup::OnCommand(const WPARAM wParam, const LPARAM)
{
    const UINT id = LOWORD(wParam);
    if (id == 0 || m_owner == nullptr) return false;
    if (!std::ranges::contains(m_persistentCommands, id))
    {
        Dismiss();
        m_owner->PostMessage(WM_COMMAND, MAKEWPARAM(id, 0), 0);
        return true;
    }

    m_owner->SendMessage(WM_COMMAND, MAKEWPARAM(id, 0), 0);
    if (IsWindowVisible() && m_source != nullptr)
    {
        m_source->UpdateCommands(*m_owner);
        m_bar.UpdateCommands(*m_owner);
        TBBUTTON srcButton{};
        if (const int srcIdx = m_source->GetButtonIndex(id);
            srcIdx >= 0 && m_source->SendNativeMessage(TB_GETBUTTON, static_cast<WPARAM>(srcIdx), &srcButton))
            m_bar.SendNativeMessage(TB_CHANGEBITMAP, id, srcButton.iBitmap);
        m_bar.Invalidate(false);
    }
    return true;
}

void CToolBarOverflowPopup::OnPaint()
{
    CPaintDC dc(this);
    const CRect rc = GetClientRect();
    dc.FillSolidRect(rc, ToolBarBackground());
    CBrush border(DarkMode::IsDarkModeActive()
        ? DarkMode::SystemColor(COLOR_WINDOWFRAME) : GetSysColor(COLOR_3DSHADOW));
    dc.FrameRect(rc, &border);
}

int CToolBarOverflowPopup::PopulateButtons(const CToolBar& source, const CSize& buttonSize)
{
    for (int i = m_bar.GetButtonCount(); i-- > 0;) m_bar.SendNativeMessage(TB_DELETEBUTTON, static_cast<WPARAM>(i));

    // Apply single-column metrics and zero text rows before inserting so tooltip labels do not widen buttons.
    const int barWidth = source.GetClientRect().Width();
    const int imageSize = source.GetImageSize();
    DarkMode::AdjustControls(m_bar.Handle());
    m_bar.SendNativeMessage(TB_SETIMAGELIST, 0, source.SendNativeMessage(TB_GETIMAGELIST));
    m_bar.SendNativeMessage(TB_SETDISABLEDIMAGELIST, 0, source.SendNativeMessage(TB_GETDISABLEDIMAGELIST));
    m_bar.SendNativeMessage(TB_SETBITMAPSIZE, 0, MAKELPARAM(imageSize, imageSize));
    m_bar.SendNativeMessage(TB_SETMAXTEXTROWS, 0, 0);
    m_bar.SendNativeMessage(TB_SETBUTTONWIDTH, 0, MAKELPARAM(buttonSize.cx, buttonSize.cx));
    m_bar.SendNativeMessage(TB_SETBUTTONSIZE, 0, MAKELPARAM(buttonSize.cx, buttonSize.cy));
    m_bar.SetWindowPos(nullptr, 0, 0, buttonSize.cx, buttonSize.cy, SWP_NOZORDER | SWP_NOACTIVATE);

    bool pendingSeparator = false;
    int count = 0;
    for (int i = 0; i < source.GetButtonCount(); ++i)
    {
        TBBUTTON button{};
        CRect rect;
        if (!source.SendNativeMessage(TB_GETBUTTON, static_cast<WPARAM>(i), &button) ||
            (button.fsState & TBSTATE_HIDDEN) != 0 ||
            !source.GetButtonRect(i, rect) || rect.right <= barWidth)
            continue;

        // Collapse separators and text-only labels (e.g. ID_WATCHER_LABEL) into group dividers.
        if ((button.fsStyle & BTNS_SEP) != 0 || button.iBitmap == I_IMAGENONE)
        {
            pendingSeparator = true;
            continue;
        }

        if (pendingSeparator && count > 0)
        {
            TBBUTTON sep{ .iBitmap = MulDiv(imageSize, 8, 20), .fsState = TBSTATE_WRAP, .fsStyle = BTNS_SEP };
            m_bar.SendNativeMessage(TB_INSERTBUTTONW, count++, &sep);
        }
        pendingSeparator = false;

        std::array<WCHAR, 256> text{};
        TBBUTTONINFOW info{ .cbSize = sizeof(info), .dwMask = TBIF_BYINDEX | TBIF_TEXT,
            .pszText = text.data(), .cchText = static_cast<int>(text.size()) };
        source.SendNativeMessage(TB_GETBUTTONINFOW, static_cast<WPARAM>(i), &info);

        TBBUTTON item{ .iBitmap = button.iBitmap, .idCommand = button.idCommand,
            .fsState = static_cast<BYTE>((button.fsState & (TBSTATE_ENABLED | TBSTATE_CHECKED)) | TBSTATE_WRAP),
            .fsStyle = BTNS_BUTTON,
            .iString = text[0] != L'\0' ? reinterpret_cast<INT_PTR>(text.data()) : -1 };
        m_bar.SendNativeMessage(TB_INSERTBUTTONW, count++, &item);
    }
    if (count == 0) return 0;

    // Lock one item per row without TB_AUTOSIZE, and theme the tooltip directly (child AdjustControls skips it).
    RECT rowsRect{};
    m_bar.SendNativeMessage(TB_SETROWS, MAKEWPARAM(count, TRUE), &rowsRect);
    if (const auto toolTip = reinterpret_cast<HWND>(m_bar.SendNativeMessage(TB_GETTOOLTIPS)))
    {
        DarkMode::AdjustControls(toolTip);
        ::SendMessageW(toolTip, WM_SETFONT, reinterpret_cast<WPARAM>(GetAppFont(toolTip)), true);
    }

    int contentH = rowsRect.bottom;
    for (int i = 0; i < count; ++i)
        if (CRect itemRect; m_bar.GetButtonRect(i, itemRect)) contentH = std::max<int>(contentH, itemRect.bottom);
    return contentH;
}

void CToolBarOverflowPopup::Show(CToolBar& source, const WindowRef trigger,
    const std::span<const UINT> persistentCommands)
{
    if (!m_hWnd || !m_bar.Handle() || !trigger || m_owner == nullptr) return;
    if (IsWindowVisible()) { Dismiss(); return; }

    m_source = &source;
    m_trigger = trigger;
    m_persistentCommands = persistentCommands;

    // Hide any active main-toolbar tooltip so it does not linger behind the popup.
    if (const auto sourceTip = reinterpret_cast<HWND>(source.SendNativeMessage(TB_GETTOOLTIPS)))
        ::SendMessageW(sourceTip, TTM_POP, 0, 0);

    // Measure from button 0 so text-only buttons like ID_WATCHER_LABEL do not skew popup width.
    CRect firstRect;
    const CSize buttonSize = source.GetButtonRect(0, firstRect) ? firstRect.Size() : source.GetButtonSize();
    const int contentH = PopulateButtons(source, buttonSize);
    if (contentH == 0) { Dismiss(); return; }

    constexpr int border = 2;
    const CSize popupSize(buttonSize.cx + border * 2, contentH + border * 2);
    const CPoint origin = GetPopupOrigin(trigger.GetWindowRect(), popupSize, !Localization::IsRightToLeft());

    m_trigger.SendMessage(TB_PRESSBUTTON, WDS_TOOLBAR_OVERFLOW_ID, TRUE);
    m_bar.SetWindowPos(nullptr, border, border, buttonSize.cx, contentH, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(WindowRef(HWND_TOP), origin.x, origin.y, popupSize.cx, popupSize.cy, SWP_SHOWWINDOW);
    RedrawWindow(RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

void CStatusBar::DrawPaneBorder(CDC& dc, const CRect& rect)
{
    const COLORREF border = DarkMode::IsDarkModeActive()
        ? DarkMode::SystemColor(COLOR_WINDOWFRAME) : GetSysColor(COLOR_3DSHADOW);
    if (DarkMode::IsDarkModeActive()) dc.FillSolidRect(rect.left, rect.top, rect.Width(), 1, border);
    dc.FillSolidRect(rect.right - 1, rect.top, 1, rect.Height(), border);
}

void CStatusBar::OnPaint()
{
    CPaintDC paintDC(this);
    CBufferedDC dc(paintDC, this);
    const CRect rcClient = GetClientRect();
    const COLORREF barFace = DarkMode::SystemColor(
        DarkMode::IsDarkModeActive() ? COLOR_MENUBAR : COLOR_BTNFACE);
    dc.FillSolidRect(rcClient, barFace);
    GdiObjectSelection selectFont(&dc, GetAppFont(m_hWnd));
    dc.SetBkMode(TRANSPARENT);

    const auto rects = LayoutPanes();
    for (const auto [pane, rectLayout] : std::views::zip(m_panes, rects))
    {
        CRect rect = rectLayout;
        const COLORREF background = DarkMode::IsDarkModeActive() ?
            DarkMode::Color(DarkMode::ColorRole::Window) : barFace;
        dc.FillSolidRect(rect, background);
        DrawPaneBorder(dc, rect);
        CRect textRect = rect;
        textRect.Deflate(4, 0, 4, 0);
        dc.SetTextColor(DarkMode::SystemColor(COLOR_BTNTEXT));
        dc.DrawText(pane.text.c_str(), static_cast<int>(pane.text.size()), &textRect,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
}

bool CTabControl::Create(const RECT& rect, CWnd* parent, const UINT id, const Style style)
{
    m_style = style;
    DWORD flags = WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | TCS_SINGLELINE | TCS_RAGGEDRIGHT;
    if (style == Style::Strip) flags |= WS_TABSTOP;
    if (style == Style::Bottom) flags |= TCS_BOTTOM;
    if (!CreateEx(0, WC_TABCONTROLW, nullptr, flags, rect, parent, id)) return false;
    UpdateNativePadding();
    return true;
}

int CTabControl::AddTab(CWnd* window, const std::wstring_view label, const bool visible)
{
    const int index = GetTabCount();
    m_tabs.push_back({ window, label, Localization::TabLabel(label) });
    if (visible) SetTabVisible(index, true);
    return index;
}

void CTabControl::UpdateLocalization()
{
    for (auto& tab : m_tabs) tab.label = Localization::TabLabel(tab.key);
    for (const auto [native, logical] : std::views::enumerate(m_visibleToLogical))
    {
        TCITEMW item{ .mask = TCIF_TEXT, .pszText = m_tabs[logical].label.data() };
        SendNativeMessage(TCM_SETITEMW, static_cast<WPARAM>(native), &item);
    }
    if (IsWindow(m_hWnd)) Invalidate(false);
}

bool CTabControl::PreprocessMessage(MSG* pMsg)
{
    if (pMsg != nullptr && pMsg->hwnd == m_hWnd &&
        (pMsg->message == WM_KEYDOWN || pMsg->message == WM_SYSKEYDOWN ||
            pMsg->message == WM_CHAR || pMsg->message == WM_SYSCHAR) &&
        !IsPlainTabTraversal(*pMsg))
    {
        if (ForwardKeyboardMessageToActiveTab(*pMsg)) return true;
    }

    return CWnd::PreprocessMessage(pMsg);
}

void CTabControl::SetTabVisible(const int index, const bool show)
{
    if (index < 0 || index >= GetTabCount()) return;

    // Keep native items in pane order as optional tabs appear and disappear.
    const auto pos = std::ranges::lower_bound(m_visibleToLogical, index);
    const bool visible = pos != m_visibleToLogical.end() && *pos == index;
    if (visible == show) return;
    const int native = static_cast<int>(pos - m_visibleToLogical.begin());
    if (show)
    {
        m_visibleToLogical.insert(pos, index);
        InsertNativeTab(native, index);
    }
    else
    {
        SendNativeMessage(TCM_DELETEITEM, static_cast<WPARAM>(native));
        m_visibleToLogical.erase(pos);
    }

    if (m_activeTab < 0) ActivateTab(index, false);
    else if (m_activeTab == index) ActivateTab(m_visibleToLogical.empty() ? -1 : m_visibleToLogical.front(), true);
    else
    {
        SyncNativeSelection();
        Invalidate(false);
    }
}

LRESULT CTabControl::OnNcHitTest(const CPoint point)
{
    const CPoint clientPt = ToClient(point);
    if (TabStripRect(GetClientRect()).Contains(clientPt))
        return HTCLIENT;
    return CallDefaultHandler();
}

void CTabControl::OnSize(UINT, int, int)
{
    CallDefaultHandler();
    LayoutActivePane();
    Invalidate(false);
}

void CTabControl::OnFontSizeChanged(int, int)
{
    // The native control uses the current padding when inserting items.
    UpdateNativePadding();
    SendNativeMessage(TCM_DELETEALLITEMS);
    for (const auto [native, logical] : std::views::enumerate(m_visibleToLogical))
        InsertNativeTab(static_cast<int>(native), logical);
    SyncNativeSelection();
    LayoutActivePane();
    Invalidate(false);
}

void CTabControl::OnLButtonDown(UINT, const CPoint point)
{
    UpdatePaintedTabRects(TabStripRect(GetClientRect()));

    // Hit test in reverse paint order, with the active tab on top.
    m_handledPaintedTabMouseDown = m_activeTab >= 0 && m_tabs[m_activeTab].paintedRect.Contains(point);
    if (!m_handledPaintedTabMouseDown)
    {
        for (const int index : std::views::reverse(m_visibleToLogical))
        {
            if (!m_tabs[index].paintedRect.Contains(point)) continue;
            m_handledPaintedTabMouseDown = true;
            ActivateTab(index, true);
            break;
        }
    }
    if (!m_handledPaintedTabMouseDown) CallDefaultHandler();
    if (m_style == Style::Strip) SetFocus();
    else RedirectFocusAwayFromTabControl();
}

void CTabControl::OnLButtonUp(UINT, CPoint)
{
    if (!m_handledPaintedTabMouseDown)
        CallDefaultHandler();
    m_handledPaintedTabMouseDown = false;
    RedirectFocusAwayFromTabControl();
}

void CTabControl::OnSetFocus(WindowRef)
{
    if (m_style == Style::Strip) CallDefaultHandler();
    else RedirectFocusAwayFromTabControl();
    Invalidate(false);
}

void CTabControl::OnKillFocus(WindowRef)
{
    if (m_style == Style::Strip) CallDefaultHandler();
    Invalidate(false);
}

void CTabControl::OnKeyDown(UINT, UINT, UINT)
{
    const MSG& msg = CurrentMessage();
    if (!IsPlainTabTraversal(msg) && ForwardKeyboardMessageToActiveTab(msg)) return;
    CallDefaultHandler();
}

void CTabControl::OnTabSelectionChanged(NMHDR*, LRESULT* pResult)
{
    const int native = static_cast<int>(SendNativeMessage(TCM_GETCURSEL));
    if (native >= 0 && std::cmp_less(native, m_visibleToLogical.size()))
    {
        ActivateTab(m_visibleToLogical[static_cast<size_t>(native)], true);
    }
    if (pResult) *pResult = 0;
}

void CTabControl::OnPaint()
{
    CPaintDC paintDC(this);
    CBufferedDC dc(paintDC, this);

    const CRect rcClient = GetClientRect();
    const COLORREF tabBorder = GetSysColor(COLOR_3DSHADOW);
    const COLORREF tabPane = DarkMode::IsDarkModeActive()
        ? DarkMode::SystemColor(COLOR_WINDOW) : GetSysColor(COLOR_3DHILIGHT);
    const COLORREF tabStrip = DarkMode::IsDarkModeActive()
        ? DarkMode::SystemColor(COLOR_WINDOW) : GetSysColor(COLOR_3DFACE);
    const COLORREF buttonFace = DarkMode::SystemColor(COLOR_BTNFACE);

    const bool bottomTabs = m_style == Style::Bottom;
    const bool labelOnlyTabs = m_style == Style::Strip;
    const bool dark = IsDarkColor(tabStrip) || IsDarkColor(tabPane);
    const COLORREF controlBackground = labelOnlyTabs ? buttonFace : tabPane;
    dc.FillSolidRect(rcClient, controlBackground);

    const CRect rcStrip = TabStripRect(rcClient);
    const COLORREF stripBg = dark ? tabStrip
                                  : (labelOnlyTabs ? buttonFace : tabStrip);
    const COLORREF stripBorder = dark ? RGB(95, 95, 95) : tabBorder;
    const COLORREF activeTabBg = dark ? RGB(190, 190, 190)
                                      : (labelOnlyTabs ? GetSysColor(COLOR_WINDOW) : RGB(255, 255, 255));
    const COLORREF inactiveTabBg = dark ? RGB(31, 31, 31)
                                        : BlendColor(tabStrip, RGB(0, 0, 0), 0.05);
    const COLORREF activeText = dark ? RGB(0, 0, 0) : DarkMode::SystemColor(COLOR_WINDOWTEXT);
    const COLORREF inactiveText = dark ? RGB(235, 235, 235) : DarkMode::SystemColor(COLOR_WINDOWTEXT);
    dc.FillSolidRect(rcStrip, stripBg);
    const int paneEdge = bottomTabs ? rcStrip.top : rcStrip.bottom - 1;
    dc.FillSolidRect(rcStrip.left, paneEdge, rcStrip.Width(), 1, stripBorder);

    HFONT font = GetFont();
    if (font == nullptr) font = GetAppFont(m_hWnd);
    GdiObjectSelection selectFont(&dc, font);
    CFont boldFont(font, FW_BOLD);
    dc.SetBkMode(TRANSPARENT);

    UpdatePaintedTabRects(rcStrip);

    const int dpi = GetWindowDpi(m_hWnd);
    const auto scale = [dpi](const int value) { return MulDiv(value, dpi, 96); };
    const int textInsetX = scale(5);
    const int textInsetY = scale(1);
    const int minSlant = scale(4);
    const int maxSlant = scale(8);
    const bool drawFocus = labelOnlyTabs && HasFocus() &&
        (SendMessage(WM_QUERYUISTATE) & UISF_HIDEFOCUS) == 0;
    CBrush activeBrush(activeTabBg);
    CBrush inactiveBrush(inactiveTabBg);
    CPen borderPen(PS_SOLID, 1, stripBorder);
    CPen focusPen(PS_DOT, 1, activeText);

    const auto drawTab = [&](const TabInfo& tab, const bool active)
        {
            const CRect rcTab = tab.paintedRect;
            if (rcTab.IsEmpty()) return;
            const int slant = std::clamp(rcTab.Width() / 5, minSlant, maxSlant);
            POINT points[4] = {};
            if (bottomTabs)
            {
                points[0] = { rcTab.left, rcTab.top };
                points[1] = { rcTab.left + slant, rcTab.bottom - 1 };
                points[2] = { rcTab.right - slant, rcTab.bottom - 1 };
                points[3] = { rcTab.right, rcTab.top };
            }
            else
            {
                points[0] = { rcTab.left, rcTab.bottom - 1 };
                points[1] = { rcTab.left + slant, rcTab.top };
                points[2] = { rcTab.right - slant, rcTab.top };
                points[3] = { rcTab.right, rcTab.bottom - 1 };
            }

            const CBrush& fillBrush = active ? activeBrush : inactiveBrush;
            {
                GdiObjectSelection selectBrush(&dc, &fillBrush);
                StockObjectSelection selectFillPen(&dc, NULL_PEN);
                dc.Polygon(points, 4);
            }

            {
                GdiObjectSelection selectPen(&dc, active && drawFocus ? &focusPen : &borderPen);
                if (active)
                {
                    dc.MoveTo(points[0]);
                    dc.LineTo(points[1]);
                    dc.LineTo(points[2]);
                    dc.LineTo(points[3]);
                    if (labelOnlyTabs && !dark && !bottomTabs)
                        dc.FillSolidRect(rcTab.left + 1, paneEdge, rcTab.Width() - 1, 1, activeTabBg);
                }
                else
                {
                    const POINT outline[5] = { points[0], points[1], points[2], points[3], points[0] };
                    dc.Polyline(outline, 5);
                }
            }

            dc.SetTextColor(active ? activeText : inactiveText);
            const HGDIOBJ textFont = active && boldFont ? boldFont.Handle() : font;
            GdiObjectSelection selectTextFont(&dc, textFont);
            CRect rcText = rcTab;
            rcText.Deflate(textInsetX, textInsetY, textInsetX, textInsetY);
            const CSize extent = dc.GetTextExtent(tab.label);
            const int x = rcText.left + std::max<int>(0, (rcText.Width() - extent.cx) / 2);
            const int y = rcText.top + std::max<int>(0, (rcText.Height() - extent.cy) / 2);
            ExtTextOutW(dc, x, y, ETO_CLIPPED, &rcText, tab.label.c_str(),
                static_cast<UINT>(tab.label.size()), nullptr);
        };

    for (const int logical : m_visibleToLogical)
        if (logical != m_activeTab) drawTab(m_tabs[logical], false);
    if (m_activeTab >= 0) drawTab(m_tabs[m_activeTab], true);
}

std::span<const RouteEntry> CTabControl::Routes()
{
    static constexpr std::array entries
    {
        Route::Window<&OnNcHitTest>(WM_NCHITTEST),
        Route::Window<&OnSize>(WM_SIZE),
        Route::Window<&OnEraseBkgnd>(WM_ERASEBKGND),
        Route::Window<&OnLButtonDown>(WM_LBUTTONDOWN),
        Route::Window<&OnLButtonUp>(WM_LBUTTONUP),
        Route::Window<&OnKeyDown>(WM_KEYDOWN),
        Route::Window<&OnSetFocus>(WM_SETFOCUS),
        Route::Window<&OnKillFocus>(WM_KILLFOCUS),
        Route::Window<&OnPaint>(WM_PAINT),
        Route::ReflectNotify<&OnTabSelectionChanged>(TCN_SELCHANGE),
    };
    return entries;
}

bool CTabControl::IsPlainTabTraversal(const MSG& msg)
{
    if (msg.message != WM_KEYDOWN || msg.wParam != VK_TAB) return false;
    return !IsKeyDown(VK_CONTROL) && !IsKeyDown(VK_MENU);
}

bool CTabControl::IsDarkColor(const COLORREF color)
{
    const int luminance = GetRValue(color) * 299 + GetGValue(color) * 587 + GetBValue(color) * 114;
    return luminance < 128000;
}

void CTabControl::InsertNativeTab(const int native, const int logical)
{
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = m_tabs[logical].label.data();
    SendNativeMessage(TCM_INSERTITEMW, static_cast<WPARAM>(native), &item);
}

void CTabControl::UpdateNativePadding()
{
    const bool strip = m_style == Style::Strip;
    SendNativeMessage(TCM_SETPADDING, 0, MAKELPARAM(ScaleForDpi(strip ? 8 : 12), ScaleForDpi(strip ? 2 : 3)));
}

void CTabControl::SyncNativeSelection()
{
    const auto pos = std::ranges::find(m_visibleToLogical, m_activeTab);
    if (pos == m_visibleToLogical.end()) return;
    const auto native = pos - m_visibleToLogical.begin();
    if (SendNativeMessage(TCM_GETCURSEL) != native)
        SendNativeMessage(TCM_SETCURSEL, static_cast<WPARAM>(native));
}

void CTabControl::SelectTab(const int index, const bool notify)
{
    if (IsTabVisible(index)) ActivateTab(index, notify);
}

void CTabControl::ActivateTab(const int index, const bool notify)
{
    if (index == m_activeTab) return;

    // Move focus with the pane only when it was inside this tab control.
    const bool moveFocus = HasFocus() || IsChild(::GetFocus());
    CWnd* previous = GetTabWindow(m_activeTab);
    m_activeTab = index;
    SyncNativeSelection();
    if (previous) previous->ShowWindow(SW_HIDE);
    LayoutActivePane();
    if (moveFocus) FocusActiveTabWindow();
    if (notify) GetParent().SendMessage(WM_WDS_TAB_CHANGED, static_cast<WPARAM>(index));
    Invalidate(false);
}

bool CTabControl::ForwardKeyboardMessageToActiveTab(const MSG& msg)
{
    if (!FocusActiveTabWindow()) return false;
    ::SendMessageW(::GetFocus(), msg.message, msg.wParam, msg.lParam);
    return true;
}

bool CTabControl::FocusActiveTabWindow()
{
    CWnd* p = GetTabWindow(m_activeTab);
    if (p == nullptr || !IsWindow(p->m_hWnd) || !::IsWindowVisible(p->m_hWnd) || !::IsWindowEnabled(p->m_hWnd)) return false;

    p->SetFocus();
    const HWND focus = ::GetFocus();
    return focus == p->m_hWnd || p->IsChild(focus);
}

void CTabControl::RedirectFocusAwayFromTabControl()
{
    if (m_style == Style::Strip || FocusActiveTabWindow()) return;
    const auto parent = GetParent();
    if (parent && parent.IsWindowVisible() && parent.IsWindowEnabled()) parent.SetFocus();
}

CRect CTabControl::TabStripRect(CRect client) const
{
    const int height = std::min(client.Height(), ScaleForDpi(22));
    if (m_style == Style::Bottom) client.top = client.bottom - height;
    else client.bottom = client.top + height;
    return client;
}

void CTabControl::UpdatePaintedTabRects(const CRect& rcStrip)
{
    const bool labelOnlyTabs = m_style == Style::Strip;
    const int dpi = GetWindowDpi(m_hWnd);
    const auto scale = [dpi](const int value) { return MulDiv(value, dpi, 96); };
    const int tabVisualHeight = std::clamp(rcStrip.Height() - scale(4), 0, ::ScaleForDpi(18, m_hWnd));
    const int leftInset = scale(labelOnlyTabs ? 2 : 3);
    const int overlap = scale(labelOnlyTabs ? 1 : 2);
    const int rightExpansion = scale(labelOnlyTabs ? 2 : 4);

    for (const auto [native, logical] : std::views::enumerate(m_visibleToLogical))
    {
        CRect& rcTab = m_tabs[logical].paintedRect;
        if (!SendNativeMessage(TCM_GETITEMRECT, static_cast<WPARAM>(native), &rcTab))
        {
            rcTab.Clear();
            continue;
        }
        if (m_style == Style::Bottom)
        {
            rcTab.top = rcStrip.top;
            rcTab.bottom = std::min(rcStrip.bottom, rcTab.top + tabVisualHeight);
        }
        else
        {
            rcTab.bottom = rcStrip.bottom;
            rcTab.top = std::max(rcStrip.top, rcTab.bottom - tabVisualHeight);
        }
        rcTab.left = std::max(rcStrip.left + leftInset, rcTab.left - (native == 0 ? 0 : overlap));
        rcTab.right += rightExpansion;
    }
}

void CTabControl::LayoutActivePane()
{
    CWnd* pane = GetTabWindow(m_activeTab);
    if (!pane) return;
    CRect bounds = GetClientRect();
    const CRect strip = TabStripRect(bounds);
    if (m_style == Style::Bottom) bounds.bottom = strip.top;
    else bounds.top = strip.bottom;
    pane->SetWindowPos(nullptr, bounds.left, bounds.top, bounds.Width(), bounds.Height(),
        SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// -----------------------------------------------------------------------------
// Toolbar images
// -----------------------------------------------------------------------------
int CToolBar::AddImage(const CBitmap& bmp)
{
    if (!m_imageList || !m_disabledImageList || m_imageSize <= 0) return -1;
    if (ImageList_GetImageCount(m_imageList) != ImageList_GetImageCount(m_disabledImageList)) return -1;

    // Images are rendered at the toolbar's current size before insertion.
    const auto bitmap = bmp.Info();
    if (!bitmap || bitmap->bmWidth != m_imageSize ||
        (bitmap->bmHeight != m_imageSize && bitmap->bmHeight != -m_imageSize)) return -1;
    const int width = m_imageSize;
    const int height = m_imageSize;
    const uint64_t pixelCount = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (pixelCount > SIZE_MAX / 4) return -1;

    const int index = ImageList_Add(m_imageList, bmp, nullptr);
    if (index < 0) return -1;

    const CBitmap disabled([&]() -> HBITMAP
        {
            BITMAPINFO bitmapInfo{};
            bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bitmapInfo.bmiHeader.biWidth = width;
            bitmapInfo.bmiHeader.biHeight = -height;
            bitmapInfo.bmiHeader.biPlanes = 1;
            bitmapInfo.bmiHeader.biBitCount = 32;
            bitmapInfo.bmiHeader.biCompression = BI_RGB;

            void* newBits = nullptr;
            CBitmap result(static_cast<HBITMAP>(
                CreateDIBSection(nullptr, &bitmapInfo, DIB_RGB_COLORS, &newBits, nullptr, 0)));
            if (!result || newBits == nullptr) return nullptr;

            const CClientDC dc(nullptr);
            if (dc.Handle() == nullptr ||
                GetDIBits(dc, bmp, 0, static_cast<UINT>(height), newBits,
                    &bitmapInfo, DIB_RGB_COLORS) != height)
                return nullptr;

            const COLORREF disabledText = GetSysColor(COLOR_GRAYTEXT);
            const BYTE disabledR = GetRValue(disabledText);
            const BYTE disabledG = GetGValue(disabledText);
            const BYTE disabledB = GetBValue(disabledText);
            auto* pixels = static_cast<RGBQUAD*>(newBits);
            const std::span pixelSpan(pixels, static_cast<size_t>(pixelCount));
            const bool sourceHasAlpha = bitmap->bmPlanes == 1 && bitmap->bmBitsPixel == 32 &&
                std::ranges::any_of(pixelSpan,
                    [](const RGBQUAD& pixel) { return pixel.rgbReserved != 0; });

            for (RGBQUAD& pixel : pixelSpan)
            {
                const BYTE alpha = sourceHasAlpha ? pixel.rgbReserved : 0xFF;

                // Grayscale using NTSC weights
                const BYTE gray = static_cast<BYTE>(
                    (pixel.rgbRed * 299 + pixel.rgbGreen * 587 + pixel.rgbBlue * 114) / 1000);
                pixel.rgbBlue = static_cast<BYTE>((disabledB * 3 + gray) / 4);
                pixel.rgbGreen = static_cast<BYTE>((disabledG * 3 + gray) / 4);
                pixel.rgbRed = static_cast<BYTE>((disabledR * 3 + gray) / 4);
                pixel.rgbReserved = static_cast<BYTE>((static_cast<int>(alpha) * 3) / 4);
            }

            return static_cast<HBITMAP>(result.Detach());
        }());
    const int disabledIndex = ImageList_Add(m_disabledImageList, disabled ? disabled : bmp, nullptr);
    if (disabledIndex != index)
    {
        ImageList_Remove(m_imageList, index);
        if (disabledIndex >= 0) ImageList_Remove(m_disabledImageList, disabledIndex);
        return -1;
    }
    return index;
}

bool ConsoleOutput::Open(bool attached) noexcept
{
    if (IsOpen()) return true;

    m_isRedirected = false;
    if (!attached)
    {
        if (const HANDLE stdOut = GetStdHandle(STD_OUTPUT_HANDLE);
            stdOut != nullptr && stdOut != INVALID_HANDLE_VALUE)
        {
            if (const DWORD fileType = GetFileType(stdOut);
                fileType == FILE_TYPE_PIPE || fileType == FILE_TYPE_DISK)
            {
                m_outHandle = stdOut;
                m_isRedirected = true;
                m_lineBuffer.reserve(128);
                return true;
            }
        }
    }

    AttachConsole(ATTACH_PARENT_PROCESS);
    m_outHandle = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!IsOpen()) return false;

    if (DWORD consoleMode = 0; GetConsoleMode(m_outHandle, &consoleMode))
        SetConsoleMode(m_outHandle, consoleMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);

    m_lineBuffer.reserve(128);
    return true;
}

bool ConsoleOutput::IsOpen() const noexcept
{
    return m_outHandle != INVALID_HANDLE_VALUE;
}

void ConsoleOutput::BlockInput() noexcept
{
    if (m_isRedirected || m_hook != nullptr || GetConsoleWindow() == nullptr) return;

    // Suppress key presses in the console window while active; caller must pump messages.
    m_hook = SetWindowsHookExW(WH_KEYBOARD_LL,
        [](int nCode, WPARAM wParam, LPARAM lParam) noexcept -> LRESULT {
            if (nCode == HC_ACTION && GetForegroundWindow() == GetConsoleWindow())
            {
                // Allow Ctrl+C to be processed for console copy, but block all other keys.
                const DWORD vkCode = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam)->vkCode;
                const bool isCtrlKey = vkCode == VK_CONTROL || vkCode == VK_LCONTROL || vkCode == VK_RCONTROL;
                const bool isCtrlC = vkCode == 'C' && (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                if (!isCtrlKey && !isCtrlC) return 1;
            }
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }, GetModuleHandleW(nullptr), 0);
}

void ConsoleOutput::UnblockInput() noexcept
{
    if (const HHOOK hook = std::exchange(m_hook, nullptr); hook != nullptr)
        UnhookWindowsHookEx(hook);
}

void ConsoleOutput::PrintLine() noexcept
{
    if (!IsOpen()) return;
    FlushRaw(L"\r\n");
}

void ConsoleOutput::ClearLine() noexcept
{
    if (!IsOpen() || m_isRedirected) return;
    FlushRaw(L"\r\x1b[K");
}

void ConsoleOutput::Close(const bool redrawPrompt) noexcept
{
    UnblockInput();
    if (!IsOpen()) return;
    if (std::exchange(m_isRedirected, false))
    {
        m_outHandle = INVALID_HANDLE_VALUE;
        return;
    }
    CloseHandle(std::exchange(m_outHandle, INVALID_HANDLE_VALUE));
    if (redrawPrompt)
    {
        const HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
        if (hIn != nullptr && hIn != INVALID_HANDLE_VALUE)
        {
            DWORD written = 0;
            INPUT_RECORD ir{ .EventType = KEY_EVENT, .Event = { .KeyEvent = { .bKeyDown = TRUE,
                .wRepeatCount = 1, .wVirtualKeyCode = VK_RETURN, .uChar = { .UnicodeChar = L'\r' } } } };
            WriteConsoleInputW(hIn, &ir, 1, &written);
        }
    }
}

void ConsoleOutput::FlushRaw(const std::wstring_view text) const noexcept
{
    if (text.empty()) return;

    if (m_isRedirected)
    {
        const UINT codePage = GetConsoleOutputCP();
        const int requiredBytes = WideCharToMultiByte(codePage, 0,
            text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
        if (requiredBytes <= 0) return;

        std::string encoded(static_cast<std::size_t>(requiredBytes), '\0');
        if (WideCharToMultiByte(codePage, 0, text.data(), static_cast<int>(text.size()),
            encoded.data(), requiredBytes, nullptr, nullptr) <= 0)
        {
            return;
        }

        DWORD totalWritten = 0;
        while (totalWritten < encoded.size())
        {
            DWORD written = 0;
            if (!WriteFile(m_outHandle, encoded.data() + totalWritten,
                static_cast<DWORD>(encoded.size() - totalWritten), &written, nullptr) || written == 0)
            {
                break;
            }
            totalWritten += written;
        }
        return;
    }

    DWORD written = 0;
    WriteConsoleW(m_outHandle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

ConsoleSpinner::ConsoleSpinner(const std::wstring_view label, std::function<int()> getPercent)
{
    if (label.empty() || !m_console.Open(true)) return;

    m_thread = std::jthread([&consoleOutput = m_console, prefix = std::wstring(label),
        getPercent = std::move(getPercent)](const std::stop_token& stopToken)
        {
            static constexpr std::array glyphs{ L'|', L'/', L'-', L'\\' };
            static constexpr std::chrono::milliseconds interval{ 250 };

            consoleOutput.BlockInput();
            for (size_t idx = 0; !stopToken.stop_requested(); ++idx)
            {
                if (const int pct = getPercent ? getPercent() : -1; pct >= 0)
                    consoleOutput.UpdateLine(L"{} {}%...{}", prefix, pct, glyphs[idx % glyphs.size()]);
                else
                    consoleOutput.UpdateLine(L"{}...{}", prefix, glyphs[idx % glyphs.size()]);

                for (const auto deadline = std::chrono::steady_clock::now() + interval; !stopToken.stop_requested();)
                {
                    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - std::chrono::steady_clock::now()).count();
                    if (remaining <= 0) break;
                    MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(remaining), QS_ALLINPUT);
                    for (MSG msg{}; PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); DispatchMessageW(&msg))
                        TranslateMessage(&msg);
                }
            }
            consoleOutput.ClearLine();
            consoleOutput.UnblockInput();
        });
}

void ConsoleSpinner::Stop(bool isStdout) noexcept
{
    if (m_thread.joinable()) { m_thread.request_stop(); m_thread.join(); }
    m_console.Close(!isStdout);
}

struct NumericInputLimiter::SubclassData
{
    struct Bounds
    {
        ULONGLONG min = 0;
        ULONGLONG max = 0;
        bool allowEmpty = false;
        bool operator==(const Bounds&) const = default;
    };

    Bounds bounds;
    UINT_PTR timerId = 0;
    std::optional<UINT> delay;
    bool inEnforce = false;
    bool suppressReturnChar = false;
    bool suppressOverflowRepeat = false;
};

enum class NumericParseResult : std::uint8_t { Valid, Invalid, Overflow };

static void StopLimiterTimer(const HWND hWnd, UINT_PTR& timerId) noexcept
{
    if (const auto id = std::exchange(timerId, 0)) KillTimer(hWnd, id);
}

static void ClampEditText(const WindowRef wnd, const ULONGLONG targetVal, const bool selectAll) noexcept
{
    MessageBeep(MB_OK);
    std::array<wchar_t, 24> buf;
    const int len = swprintf_s(buf.data(), buf.size(), L"%llu", targetVal);
    wnd.SetText(buf.data());
    const LPARAM pos = selectAll ? -1 : len;
    wnd.SendMessage(EM_SETSEL, selectAll ? 0 : static_cast<WPARAM>(pos), pos);
}

static NumericParseResult TryParseUnsigned(const std::wstring_view text, const ULONGLONG maxVal, ULONGLONG& value) noexcept
{
    value = 0;
    bool overflow = false;
    for (const wchar_t ch : text)
    {
        const auto digit = static_cast<ULONGLONG>(ch - L'0');
        if (digit > 9) return NumericParseResult::Invalid;
        if (digit > maxVal || value > (maxVal - digit) / 10)
            overflow = true;
        else
            value = value * 10 + digit;
    }
    return overflow ? NumericParseResult::Overflow : NumericParseResult::Valid;
}

static bool CanReachRange(ULONGLONG low, const ULONGLONG min, const ULONGLONG max) noexcept
{
    for (ULONGLONG high = low; low > 0 && low <= max / 10; )
    {
        low *= 10;
        high = (high <= (max - 9) / 10) ? high * 10 + 9 : max;
        if (high >= min) return true;
    }
    return false;
}

static bool IsClipboardPasteNumeric(const HWND hWnd) noexcept
{
    if (!OpenClipboard(hWnd)) return true;
    struct ClipboardGuard final { ~ClipboardGuard() { CloseClipboard(); } } guard;

    const HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (!handle) return true;

    const auto* text = static_cast<const wchar_t*>(GlobalLock(handle));
    if (!text) return true;
    const SmartPointer unlock(GlobalUnlock, handle);

    // Single-line EDIT controls truncate pasted text at the first CR/LF.
    const size_t maxChars = GlobalSize(handle) / sizeof(wchar_t);
    for (size_t i = 0; i < maxChars && text[i] != L'\0' && text[i] != L'\r' && text[i] != L'\n'; ++i)
    {
        if (static_cast<unsigned int>(text[i] - L'0') > 9) return false;
    }
    return true;
}

void NumericInputLimiter::Attach(WindowRef wnd, const ULONGLONG min, const ULONGLONG max, const bool allowEmpty, const std::optional<UINT> delay)
{
    const HWND hWnd = wnd.Handle();
    assert(hWnd != nullptr && IsWindowClass(hWnd, WC_EDIT) && min <= max);
    if (hWnd == nullptr || !IsWindowClass(hWnd, WC_EDIT) || min > max) return;
    if (!(wnd.GetStyle() & ES_NUMBER)) wnd.ModifyStyle(0, ES_NUMBER);

    const SubclassData::Bounds bounds{ min, max, allowEmpty };
    if (DWORD_PTR refData = 0; GetWindowSubclass(hWnd, &SubclassProc, SubclassId, &refData) && refData != 0)
    {
        auto& existing = *reinterpret_cast<SubclassData*>(refData);
        existing.delay = delay;
        if (std::exchange(existing.bounds, bounds) != bounds) Enforce(wnd, existing, true);
        return;
    }

    auto data = std::make_unique<SubclassData>(SubclassData{ .bounds = bounds, .delay = delay });
    if (SetWindowSubclass(hWnd, &SubclassProc, SubclassId, reinterpret_cast<DWORD_PTR>(data.get())))
    {
        data.release();
    }
}

void NumericInputLimiter::Detach(const WindowRef wnd) noexcept
{
    const HWND hWnd = wnd.Handle();
    DWORD_PTR refData = 0;
    if (hWnd == nullptr || !GetWindowSubclass(hWnd, &SubclassProc, SubclassId, &refData)) return;
    const std::unique_ptr<SubclassData> owned(reinterpret_cast<SubclassData*>(refData));
    if (owned) StopLimiterTimer(hWnd, owned->timerId);
    RemoveWindowSubclass(hWnd, &SubclassProc, SubclassId);
}

void NumericInputLimiter::Enforce(const WindowRef wnd, SubclassData& data, const bool commit)
{
    if (data.inEnforce) return;
    const ScopedValue<bool> guard(data.inEnforce, true);

    StopLimiterTimer(wnd.Handle(), data.timerId);
    data.suppressOverflowRepeat = false;

    const auto& [min, max, allowEmpty] = data.bounds;
    const std::wstring text = wnd.GetText();
    if (text.empty())
    {
        if (!allowEmpty) ClampEditText(wnd, min, true);
        return;
    }

    ULONGLONG value = 0;
    if (const auto parsed = TryParseUnsigned(text, max, value); parsed != NumericParseResult::Valid)
    {
        const bool isOverflow = parsed == NumericParseResult::Overflow;
        data.suppressOverflowRepeat = !commit && isOverflow;
        ClampEditText(wnd, isOverflow ? max : min, true);
        return;
    }
    if (text.front() == L'0' && (min > 0 || text.size() > 1))
    {
        const bool inRange = value >= min;
        ClampEditText(wnd, inRange ? value : min, !inRange);
        return;
    }
    if (value >= min) return;

    if (!commit && CanReachRange(value, min, max))
    {
        data.timerId = reinterpret_cast<UINT_PTR>(&data);
        wnd.SetTimer(data.timerId, data.delay.value_or(static_cast<UINT>(COptions::LimitNumericInputDelay)));
        return;
    }

    ClampEditText(wnd, min, true);
}

LRESULT NumericInputLimiter::ForwardAndEnforce(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, SubclassData& data)
{
    const LRESULT result = DefSubclassProc(hWnd, uMsg, wParam, lParam);
    Enforce(WindowRef(hWnd), data, false);
    return result;
}

LRESULT NumericInputLimiter::SubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR dwRefData)
{
    auto* const data = reinterpret_cast<SubclassData*>(dwRefData);
    if (!data) return DefSubclassProc(hWnd, uMsg, wParam, lParam);

    const WindowRef wnd(hWnd);
    switch (uMsg)
    {
    case WM_NCDESTROY:
        Detach(wnd);
        break;

    case WM_TIMER:
        if (data->timerId != 0 && wParam == data->timerId) { Enforce(wnd, *data, true); return 0; }
        break;

    case WM_KILLFOCUS:
        data->suppressReturnChar = false;
        data->suppressOverflowRepeat = false;
        Enforce(wnd, *data, true);
        break;

    case WM_PASTE:
        if (!IsClipboardPasteNumeric(hWnd)) { MessageBeep(MB_OK); return 0; }
        [[fallthrough]];
    case WM_CUT:
    case WM_CLEAR:
    case WM_UNDO:
    case EM_UNDO:
    case EM_REPLACESEL:
        return ForwardAndEnforce(hWnd, uMsg, wParam, lParam, *data);

    case WM_GETDLGCODE:
        if (const auto* msg = reinterpret_cast<const MSG*>(lParam);
            data->timerId != 0 && msg != nullptr && msg->message == WM_KEYDOWN && msg->wParam == VK_RETURN)
            return DefSubclassProc(hWnd, uMsg, wParam, lParam) | DLGC_WANTMESSAGE;
        break;

    case WM_CHAR:
        if (wParam == VK_RETURN) { if (std::exchange(data->suppressReturnChar, false)) return 0; break; }
        if (wParam >= 0x20 && data->suppressOverflowRepeat && (HIWORD(lParam) & KF_REPEAT) != 0) return 0;
        if (wParam == VK_BACK || wParam >= 0x20) return ForwardAndEnforce(hWnd, uMsg, wParam, lParam, *data);
        break;

    case WM_KEYDOWN:
        if (wParam == VK_RETURN && data->timerId != 0) { data->suppressReturnChar = true; Enforce(wnd, *data, true); return 0; }
        if (wParam == VK_DELETE) return ForwardAndEnforce(hWnd, uMsg, wParam, lParam, *data);
        break;
    }

    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}
