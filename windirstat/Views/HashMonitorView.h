// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
#include "WinDirStatPane.h"
#include "HashCache.h"

class CHashMonitorView final : public MessageTarget<CHashMonitorView, CWinDirStatPane>
{
public:
    ~CHashMonitorView() override = default;

    void SetMonitoringActive(bool active);
    void OnDraw(CDC* pDC) override;
    void OnFontSizeChanged(int, int) override;
    void OnAppearanceChanged() override;
    static std::span<const RouteEntry> Routes();

private:
    int OnCreate(LPCREATESTRUCT lpCreateStruct);
    void OnDestroy();
    void OnSize(UINT nType, int cx, int cy);
    void OnSetFocus(WindowRef pOldWnd);
    void OnTimer(UINT_PTR timer);
    bool OnEraseBkgnd(CDC*) { return true; }
    void OnDisplayInfo(NMHDR* header, LRESULT* result);

    void SyncDpiAndFont();
    void UpdateMetrics();
    void LayoutChildren(int cx, int cy);
    void Refresh();

    CDarkHeaderListCtrl m_list;
    CHashCache::ActivitySnapshot m_snapshot;
    std::array<std::wstring, 4> m_values{ L"0 (Active: 0)", L"0", L"0", L"—" };
    std::wstring m_cell;
    int m_dpi = 0;
    int m_fontPercent = 0;
    int m_footerHeight = 0;
    int m_lineHeight = 0;
    int m_valueX = 0;
};

inline std::span<const RouteEntry> CHashMonitorView::Routes()
{
    static constexpr std::array entries
    {
        Route::Window<&OnCreate>(WM_CREATE),
        Route::Window<&OnDestroy>(WM_DESTROY),
        Route::Window<&OnSize>(WM_SIZE),
        Route::Window<&OnSetFocus>(WM_SETFOCUS),
        Route::Window<&OnTimer>(WM_TIMER),
        Route::Window<&OnEraseBkgnd>(WM_ERASEBKGND),
        Route::Notify<&OnDisplayInfo>(LVN_GETDISPINFO, ID_WDS_CONTROL),
    };
    return entries;
}
