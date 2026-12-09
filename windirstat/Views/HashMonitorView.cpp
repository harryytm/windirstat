// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "HashMonitorView.h"

namespace
{
    constexpr UINT_PTR RefreshTimerId = 1;
    constexpr UINT RefreshIntervalMs = 100;

    struct StatSpec
    {
        std::wstring_view label;
        std::wstring_view sample;
    };

    constexpr std::array<StatSpec, 4> StatSpecs
    {{
        { L"Threads:", L"99 (Active: 99)" },
        { L"Disk Hashes:", L"99,999,999" },
        { L"Cache Hits:", L"99,999,999" },
        { L"Hit Rate:", L"100.0%" },
    }};
}

int CHashMonitorView::OnCreate(const LPCREATESTRUCT lpCreateStruct)
{
    if (CWinDirStatPane::OnCreate(lpCreateStruct) == -1) return -1;

    constexpr DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP |
        LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_OWNERDATA;
    if (!m_list.Create(style, CRect{}, this, ID_WDS_CONTROL)) return -1;

    m_list.SetExtendedStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);

    const std::array headers{ L"Thread", L"Status", L"Disk", L"Cached", L"Size", L"File" };
    const std::array formats{ LVCFMT_LEFT, LVCFMT_LEFT, LVCFMT_RIGHT, LVCFMT_RIGHT, LVCFMT_RIGHT, LVCFMT_LEFT };
    const std::array widths{ 85, 130, 65, 65, 85, 120 };
    for (size_t i = 0; i < headers.size(); ++i)
    {
        m_list.InsertColumn(static_cast<int>(i), headers[i], formats[i], ScaleForDpi(widths[i]));
    }
    m_list.SetStretchColumn(5, ScaleForDpi(60), ScaleForDpi(8));

    m_dpi = GetWindowDpi(m_hWnd);
    m_fontPercent = GetFontSizePercent();
    m_list.SetFont(GetAppFont(m_hWnd));
    OnAppearanceChanged();
    UpdateMetrics();
    return 0;
}

void CHashMonitorView::OnDestroy()
{
    if (Handle() != nullptr) ::KillTimer(Handle(), RefreshTimerId);
}

void CHashMonitorView::OnAppearanceChanged()
{
    if (m_list.Handle() == nullptr) return;
    m_list.SetBkColor(DarkMode::SystemColor(COLOR_WINDOW));
    m_list.SetTextBkColor(DarkMode::SystemColor(COLOR_WINDOW));
    m_list.SetTextColor(DarkMode::SystemColor(COLOR_WINDOWTEXT));
    DarkMode::AdjustControls(m_hWnd);
    Invalidate(false);
}

void CHashMonitorView::OnFontSizeChanged(int, int)
{
    SyncDpiAndFont();
}

void CHashMonitorView::SyncDpiAndFont()
{
    if (m_list.Handle() == nullptr) return;
    const int dpi = GetWindowDpi(m_hWnd);
    const int percent = GetFontSizePercent();
    if (dpi == m_dpi && percent == m_fontPercent) return;

    const int oldScale = m_dpi * m_fontPercent;
    const int newScale = dpi * percent;
    if (oldScale > 0 && newScale > 0)
    {
        for (int i = 0; i < 5; ++i)
        {
            const int width = m_list.GetColumnWidth(i);
            if (width > 0) m_list.SetColumnWidthKeepSnap(i, MulDiv(width, newScale, oldScale), false);
        }
    }

    m_dpi = dpi;
    m_fontPercent = percent;
    m_list.SetFont(GetAppFont(m_hWnd));
    UpdateMetrics();

    const CRect client = GetClientRect();
    LayoutChildren(client.Width(), client.Height());
    m_list.FitStretchColumn();
    Invalidate(false);
}

void CHashMonitorView::UpdateMetrics()
{
    CClientDC dc(this);
    GdiObjectSelection fontSel(dc, GetAppFont(m_hWnd));
    const auto tm = dc.GetTextMetrics();
    const int lineHeight = std::max<int>(tm ? tm->tmHeight + tm->tmExternalLeading : 0, ScaleForDpi(16));
    m_barHeight = std::max(lineHeight + ScaleForDpi(6), ScaleForDpi(22)) + 1;

    const int padX = ScaleForDpi(16);
    const int minPaneWidth = ScaleForDpi(60);
    for (size_t i = 0; i < StatSpecs.size(); ++i)
    {
        const std::wstring sample = std::format(L"{} {}", StatSpecs[i].label, StatSpecs[i].sample);
        m_paneWeights[i] = std::max<int>(dc.GetTextExtent(sample).cx + padX, minPaneWidth);
    }
}

void CHashMonitorView::LayoutChildren(const int cx, const int cy)
{
    if (m_list.Handle() == nullptr) return;
    m_list.MoveWindow(0, m_barHeight, cx, std::max(0, cy - m_barHeight));
    if (Handle() != nullptr)
    {
        const CRect bar(0, 0, cx, std::min(cy, m_barHeight));
        ::InvalidateRect(Handle(), &bar, false);
    }
}

void CHashMonitorView::OnSize(UINT /*nType*/, const int cx, const int cy)
{
    SyncDpiAndFont();
    LayoutChildren(cx, cy);
}

void CHashMonitorView::OnSetFocus(WindowRef /*pOldWnd*/)
{
    CMainFrame::Get()->SetLogicalFocus(LF_NONE);
    if (m_list.Handle() != nullptr) m_list.SetFocus();
}

void CHashMonitorView::SetMonitoringActive(const bool active)
{
    if (Handle() == nullptr) return;
    if (active)
    {
        SyncDpiAndFont();
        SetTimer(RefreshTimerId, RefreshIntervalMs);
        Refresh();
    }
    else
    {
        ::KillTimer(Handle(), RefreshTimerId);
    }
}

void CHashMonitorView::OnTimer(const UINT_PTR timer)
{
    if (timer == RefreshTimerId) Refresh();
}

void CHashMonitorView::Refresh()
{
    m_snapshot = CHashCache::GetActivitySnapshot();

    size_t activeCount = 0;
    for (const auto& t : m_snapshot.threads)
    {
        if (t.active) ++activeCount;
    }

    const uint64_t totalHashes = m_snapshot.totalDiskHashes + m_snapshot.totalCacheHits;
    const std::wstring hitRate = totalHashes > 0
        ? std::format(L"{:.1f}%", 100.0 * static_cast<double>(m_snapshot.totalCacheHits) / static_cast<double>(totalHashes))
        : L"—";

    std::array<std::wstring, 4> values{
        std::format(L"{} (Active: {})", FormatCount(m_snapshot.threads.size()), FormatCount(activeCount)),
        FormatCount(m_snapshot.totalDiskHashes),
        FormatCount(m_snapshot.totalCacheHits),
        hitRate,
    };

    if (values != m_values)
    {
        m_values = std::move(values);
        const CRect client = GetClientRect();
        const CRect bar(client.left, client.top, client.right, std::min(client.bottom, client.top + m_barHeight));
        ::InvalidateRect(Handle(), &bar, false);
    }

    m_list.SendMessage(LVM_SETITEMCOUNT, m_snapshot.threads.size(), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    ::InvalidateRect(m_list.Handle(), nullptr, false);
}

void CHashMonitorView::OnDraw(CDC* pDC)
{
    if (pDC == nullptr) return;

    const CRect client = GetClientRect();
    const CRect bar(client.left, client.top, client.right, std::min(client.bottom, client.top + m_barHeight));
    pDC->FillSolidRect(bar, DarkMode::SystemColor(COLOR_3DFACE));

    const COLORREF border = DarkMode::IsDarkModeActive()
        ? DarkMode::SystemColor(COLOR_WINDOWFRAME) : GetSysColor(COLOR_3DSHADOW);
    pDC->FillSolidRect(bar.left, bar.bottom - 1, bar.Width(), 1, border);

    int totalWeight = 0;
    for (const int w : m_paneWeights) totalWeight += w;
    if (totalWeight <= 0) return;

    GdiObjectSelection fontSel(*pDC, GetAppFont(m_hWnd));
    ScopedBkMode bkMode(*pDC, TRANSPARENT);
    ScopedTextColor textColor(*pDC, DarkMode::SystemColor(COLOR_BTNTEXT));

    const int totalWidth = bar.Width();
    const bool shrink = totalWidth < totalWeight;
    const int padX = ScaleForDpi(8);
    int x = bar.left;
    for (size_t i = 0; i < StatSpecs.size(); ++i)
    {
        const int paneWidth = shrink ? MulDiv(totalWidth, m_paneWeights[i], totalWeight) : m_paneWeights[i];
        const int nextX = (shrink && i + 1 == StatSpecs.size()) ? bar.right : x + paneWidth;
        if (i > 0) pDC->FillSolidRect(x, bar.top, 1, bar.Height() - 1, border);

        CRect textRect(x + padX, bar.top, std::max(x + padX, nextX - padX), bar.bottom - 1);
        const std::wstring text = std::format(L"{} {}", StatSpecs[i].label, m_values[i]);
        pDC->DrawText(text.c_str(), static_cast<int>(text.size()), &textRect,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
        x = nextX;
    }
    if (!shrink && x < bar.right) pDC->FillSolidRect(x, bar.top, 1, bar.Height() - 1, border);
}

void CHashMonitorView::OnDisplayInfo(NMHDR* header, LRESULT* result)
{
    auto* dispInfo = reinterpret_cast<NMLVDISPINFOW*>(header);
    const size_t index = static_cast<size_t>(dispInfo->item.iItem);
    if ((dispInfo->item.mask & LVIF_TEXT) == 0 || index >= m_snapshot.threads.size())
    {
        *result = 0;
        return;
    }

    const auto& row = m_snapshot.threads[index];
    switch (dispInfo->item.iSubItem)
    {
        case 0: m_cell = std::format(L"TID {}", row.threadId); break;
        case 1: m_cell = row.status; break;
        case 2: m_cell = FormatCount(row.diskHashes); break;
        case 3: m_cell = FormatCount(row.cacheHits); break;
        case 4: m_cell = row.fileSize > 0 ? FormatBytes(row.fileSize) : L""; break;
        case 5: m_cell = row.filePath.empty() ? L"—" : row.filePath; break;
        default: m_cell.clear(); break;
    }

    dispInfo->item.pszText = m_cell.data();
    *result = 0;
}
