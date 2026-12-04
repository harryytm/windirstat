// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
class CWdsProgressCtrl final : public MessageTarget<CWdsProgressCtrl, CProgressCtrl>
{
public:
    CWdsProgressCtrl() = default;
    void SetTextAlign(const UINT align)
    {
        m_textAlign = align;
        if (Handle() != nullptr) Invalidate(false);
    }

protected:
    void OnPaint();
    bool OnEraseBkgnd(CDC*) { return true; }
    LRESULT OnSetText(WPARAM, LPARAM)
    {
        const LRESULT result = CallDefaultHandler();
        Invalidate(false);
        return result;
    }

private:
    UINT m_textAlign = DT_CENTER;

public:
    static std::span<const RouteEntry> Routes();

};

//
// CProgressDlg - Modal progress dialog for long-running operations
// Shows progress bar and allows cancellation
//
class CProgressDlg final : public MessageTarget<CProgressDlg, CDialog>
{
public:
    enum class Flags : std::uint8_t
    {
        None           = 0,
        NoCancel       = 1 << 0,
        PercentageOnly = 1 << 1,
        ShowRate       = 1 << 2,
        ShowByteRate   = 1 << 3,
        ShowMiBRate    = 1 << 4,
    };
    friend constexpr Flags operator|(const Flags lhs, const Flags rhs) noexcept
    {
        return static_cast<Flags>(std::to_underlying(lhs) | std::to_underlying(rhs));
    }

    CProgressDlg(ULONGLONG total, Flags flags, CWnd* pParent, std::function<void(CProgressDlg*)> task);
    ~CProgressDlg() override = default;

    INT_PTR ShowModal() override;
    // Run the task without blocking the owner, starting hidden for the task to show; when it ends, `again` decides on
    // the UI thread whether to run it once more, and `closed` runs after the dialog closes
    bool ShowModeless(std::function<bool()> again, std::function<void()> closed);
    bool WasCancelled() const noexcept { return m_cancelRequested.load(); }

    // Methods for task lambda to interact with the dialog
    bool IsCancelled() const noexcept { return m_cancelRequested.load(); }
    void Increment() noexcept { ++m_current; }
    void SetProgress(const ULONGLONG current) noexcept { m_current = current; }
    // Queued work joins the total at once; starting the next batch keeps the count of the one before it
    void Queue(ULONGLONG estimate);
    void NextBatch(ULONGLONG estimate);
    bool HasFlag(const Flags flag) const noexcept
    {
        return (std::to_underlying(m_flags) & std::to_underlying(flag)) != 0;
    }

protected:
    enum : std::uint8_t { IDD = IDD_PROGRESS };

    bool OnInitDialog() override;
    void OnOK() override;

public:
    static std::span<const RouteEntry> Routes();

protected:
    void OnTimer(UINT_PTR nIDEvent);
    void OnCancel() override;
    void OnToggleBackground();

private:
    void StartWorkerThread();
    void UpdateDisplay();
    void CloseModeless();

    std::wstring m_message;
    std::function<void(CProgressDlg*)> m_task;

    CStatic m_messageCtrl;
    CWdsProgressCtrl m_progressCtrl;
    CButton m_backgroundButton;
    CButton m_cancelButton;
    bool m_savedBackgroundMode = false;

    std::atomic<bool> m_cancelRequested = false;
    std::mutex m_progressMutex;
    std::atomic<ULONGLONG> m_current = 0;
    ULONGLONG m_total = 0;
    ULONGLONG m_done = 0;
    ULONGLONG m_queued = 0;
    const Flags m_flags = Flags::None;
    std::function<bool()> m_again;
    std::function<void()> m_closed;
    ULONGLONG m_lastCurrent = 0;
    std::wstring m_speedSuffix;
    std::chrono::steady_clock::time_point m_lastUpdate{};

    std::jthread m_workerThread;
    static constexpr UINT_PTR TIMER_ID = 1;
    static constexpr UINT TIMER_INTERVAL = 50; // Update every 50ms
};

inline std::span<const RouteEntry> CProgressDlg::Routes()
{
    static constexpr std::array entries
    {
        Route::Window<&OnTimer>(WM_TIMER),
        Route::Control<&OnToggleBackground>(BN_CLICKED, IDC_PROGRESS_BACKGROUND),
        Route::Control<&OnCancel>(BN_CLICKED, IDCANCEL),
    };
    return entries;
}

inline std::span<const RouteEntry> CWdsProgressCtrl::Routes()
{
    static constexpr std::array entries
    {
        Route::Window<&OnPaint>(WM_PAINT),
        Route::Window<&OnEraseBkgnd>(WM_ERASEBKGND),
        Route::Window<&OnSetText>(WM_SETTEXT),
    };
    return entries;
}
