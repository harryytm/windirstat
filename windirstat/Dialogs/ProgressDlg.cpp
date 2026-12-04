// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "ProgressDlg.h"

CProgressDlg::CProgressDlg(const ULONGLONG total, const Flags flags, CWnd* pParent,
    std::function<void(CProgressDlg*)> task)
    : MessageTarget(IDD, pParent)
    , m_message(Localization::Lookup(IDS_PROGRESS))
    , m_task(std::move(task))
    , m_total(total)
    , m_flags(flags)
{
}

bool CProgressDlg::OnInitDialog()
{
    CDialog::OnInitDialog();

    Localization::UpdateDialogs(*this);
    DarkMode::AdjustControls(Handle());

    m_messageCtrl.SubclassDlgItem(IDC_PROGRESS_MESSAGE, this);
    m_progressCtrl.SubclassDlgItem(IDC_PROGRESS_BAR, this);
    m_backgroundButton.SubclassDlgItem(IDC_PROGRESS_BACKGROUND, this);
    m_cancelButton.SubclassDlgItem(IDCANCEL, this);

    m_lastUpdate = std::chrono::steady_clock::now();
    m_lastCurrent = 0;

    // Render the initial reading before the worker starts.
    SetText(wds::strWinDirStat);
    UpdateDisplay();

    // Configure background mode & cancel buttons
    m_savedBackgroundMode = IsBackgroundPriorityMode();
    m_backgroundButton.SetText(Localization::Lookup(m_savedBackgroundMode ? IDS_FOREGROUND : IDS_BACKGROUND));
    if (HasFlag(Flags::NoCancel))
    {
        m_cancelButton.EnableWindow(false);
        m_cancelButton.ShowWindow(SW_HIDE);
        const CRect client = GetClientRect();
        CRect btnRect = GetChildWindowRect(m_backgroundButton.Handle());
        const int width = btnRect.Width();
        btnRect.left = (client.Width() - width) / 2;
        btnRect.right = btnRect.left + width;
        m_backgroundButton.MoveWindow(btnRect);
    }

    // Start timer for progress updates or marquee repaints.
    SetTimer(TIMER_ID, TIMER_INTERVAL_MS);

    // A modeless dialog sits in the owner's corner, clear of the items the user can still select
    CRect owner, own;
    if (!m_closed || !::GetWindowRect(GetDialogOwner(m_parent), &owner) || !::GetWindowRect(m_hWnd, &own))
        CenterWindow();
    else
    {
        const int margin = GetSystemMetrics(SM_CYCAPTION);
        ::SetWindowPos(m_hWnd, nullptr, owner.right - own.Width() - margin, owner.bottom - own.Height() - margin,
            0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    // Start worker thread
    StartWorkerThread();

    // A modeless dialog leaves the focus with its owner, where the user can keep working
    return !m_closed;
}

void CProgressDlg::StartWorkerThread()
{
    try
    {
        m_workerThread = std::jthread([this]
        {
            try { m_task(this); }
            catch (const std::bad_alloc&) { m_error = ERROR_NOT_ENOUGH_MEMORY; }
            catch (...) { m_error = ERROR_GEN_FAILURE; }

            // The timer also observes completion if the message queue is full.
            m_workerComplete = true;
            PostMessage(WM_WORKER_COMPLETE);
        });
    }
    catch (...)
    {
        m_error = ERROR_NO_SYSTEM_RESOURCES;
        m_workerComplete = true;
        PostMessage(WM_WORKER_COMPLETE);
    }
}

void CProgressDlg::Queue(const ULONGLONG estimate)
{
    const std::scoped_lock lock(m_progressMutex);
    m_queued += estimate;
}

void CProgressDlg::NextBatch(const ULONGLONG estimate)
{
    // Carry completed work forward when the next selection starts.
    const std::scoped_lock lock(m_progressMutex);
    m_done += std::max(m_current.load(), m_total);
    m_queued -= std::min(estimate, m_queued);
    m_current = 0;
    m_total = estimate;
}

void CProgressDlg::SetMessage(std::wstring message)
{
    const std::scoped_lock lock(m_progressMutex);
    m_message = std::move(message);
}

void CProgressDlg::UpdateDisplay()
{
    ULONGLONG current = 0, total = 0;
    std::wstring message;
    {
        // Take one consistent snapshot and release the mutex before calling any window methods.
        const std::scoped_lock lock(m_progressMutex);
        message = m_message;
        if (m_total != 0)
        {
            total = m_done + m_total + m_queued;
            current = m_done + std::min(m_current.load(), m_total);
        }
    }

    // Work without a total shows the generic message over a marquee
    std::wstring details;
    if (total == 0)
    {
        m_progressCtrl.AdvanceMarquee();
        if (!m_progressCtrl.GetText().empty()) m_progressCtrl.SetText(L"");
    }
    else
    {
        // Switch to a determinate bar as soon as the total is known.
        const double percent = (static_cast<double>(current) * 100) / total;

        if (HasFlag(Flags::ShowRate) || HasFlag(Flags::ShowByteRate) || HasFlag(Flags::ShowMiBRate))
        {
            const auto now = std::chrono::steady_clock::now();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastUpdate).count();
            if (ms >= 1000)
            {
                const ULONGLONG delta = current >= m_lastCurrent ? current - m_lastCurrent : 0;
                const double perSecond = (static_cast<double>(delta) * 1000.0) / static_cast<double>(ms);
                if (HasFlag(Flags::ShowMiBRate))
                    m_speedSuffix = std::format(L" ({}/s)", FormatBytes(static_cast<ULONGLONG>(perSecond * wds::Mi)));
                else if (HasFlag(Flags::ShowByteRate))
                    m_speedSuffix = std::format(L" ({}/s)", FormatBytes(static_cast<ULONGLONG>(perSecond)));
                else
                    m_speedSuffix = std::format(L" ({}/s)", FormatDouble(perSecond));
                m_lastUpdate = now;
                m_lastCurrent = current;
            }
        }

        m_progressCtrl.SetPercentage(static_cast<int>(std::clamp(percent, 0.0, 100.0)));
        const std::wstring barText = std::format(L"{}%", FormatDouble(percent));
        if (m_progressCtrl.GetText() != barText) m_progressCtrl.SetText(barText);
        details = HasFlag(Flags::PercentageOnly) ?
            std::format(L"{}{}", message, m_speedSuffix) :
            std::format(L"{}: {} / {}{}", message, FormatCount(current), FormatCount(total), m_speedSuffix);
    }

    const auto& progressText = total == 0 ? message : details;
    if (m_messageCtrl.GetText() == progressText) return;
    m_messageCtrl.SetRedraw(false);
    m_messageCtrl.SetText(progressText);
    m_messageCtrl.SetRedraw(true);
    m_messageCtrl.RedrawWindow(RDW_INVALIDATE | RDW_NOERASE | RDW_UPDATENOW);
}

void CProgressDlg::OnTimer(const UINT_PTR nIDEvent)
{
    if (nIDEvent == TIMER_ID)
    {
        if (m_workerComplete) return OnWorkerComplete();
        UpdateDisplay();
    }
    CallDefaultHandler();
}

void CProgressDlg::OnToggleBackground()
{
    const bool enable = !IsBackgroundPriorityMode();
    SetBackgroundPriorityMode(enable);
    m_backgroundButton.SetText(Localization::Lookup(enable ? IDS_FOREGROUND : IDS_BACKGROUND));
}

void CProgressDlg::OnCancel()
{
    if (HasFlag(Flags::NoCancel) || m_cancelRequested.exchange(true)) return;

    // Disable further requests before pumping messages while the worker exits.
    CWaitCursor wait;
    m_cancelButton.EnableWindow(false);

    if (m_workerThread.joinable())
    {
        WaitForHandleWithUiUpdates(m_workerThread.native_handle());
        m_workerThread.join();
    }

    if (!m_closed) return CDialog::OnCancel();
    CloseModeless();
}

void CProgressDlg::OnWorkerComplete()
{
    // Cancellation pumps messages while waiting for the worker and closes the dialog itself.
    if (m_cancelRequested || !m_workerComplete.exchange(false)) return;
    if (m_workerThread.joinable()) m_workerThread.join();
    if (!m_error) UpdateDisplay();

    // A modeless dialog can take on work that arrived after its task ended
    if (!m_closed) return CloseModal(m_error ? -1 : IDOK);
    if (!m_error && m_again && m_again()) return StartWorkerThread();
    CloseModeless();
}

void CProgressDlg::CloseModeless()
{
    if (m_hWnd == nullptr) return;
    DestroyWindow();
    if (IsBackgroundPriorityMode() != m_savedBackgroundMode)
    {
        SetBackgroundPriorityMode(m_savedBackgroundMode);
    }
    m_closed(m_error);
}

bool CProgressDlg::ShowModeless(std::function<bool()> again, std::function<void(DWORD)> closed)
{
    m_again = std::move(again);
    m_closed = std::move(closed);
    return CreateModeless(GetDialogOwner(m_parent));
}

INT_PTR CProgressDlg::ShowModal()
{
    const INT_PTR result = CDialog::ShowModal();

    // Read the worker result only after joining, including cancellation and dialog creation failure.
    if (m_workerThread.joinable()) m_workerThread.join();
    if (IsBackgroundPriorityMode() != m_savedBackgroundMode)
    {
        SetBackgroundPriorityMode(m_savedBackgroundMode);
    }
    if (m_error || result == -1)
    {
        DisplayError(TranslateError(m_error ? m_error : ERROR_GEN_FAILURE));
        return -1;
    }
    return result;
}

void CWdsProgressCtrl::AdvanceMarquee()
{
    // Only the owner's timer advances the animation so repaints preserve a suspended scan's position.
    constexpr ULONGLONG cycleMs = 1500;
    m_marqueePhase = static_cast<float>(GetTickCount64() % cycleMs) / static_cast<float>(cycleMs);
    ModifyStyle(0, PBS_MARQUEE);
    Invalidate(false);
}

void CWdsProgressCtrl::SetPercentage(const int percent)
{
    // Repaint even when leaving the marquee at the control's current position.
    if (ModifyStyle(PBS_MARQUEE, 0)) Invalidate(false);
    SetPos(percent);
}

void CWdsProgressCtrl::OnPaint()
{
    CPaintDC paintDC(this);
    CBufferedDC dc(paintDC, this);
    const CRect rect = GetClientRect();

    // Draw track background and border
    const bool dark = DarkMode::IsDarkModeActive();
    const COLORREF trackBrushColor = dark ? DarkMode::SystemColor(COLOR_WINDOWFRAME) : GetSysColor(COLOR_WINDOW);
    {
        const COLORREF trackPenColor = dark ? DarkMode::SystemColor(COLOR_WINDOWFRAME) : GetSysColor(COLOR_3DSHADOW);
        const CPen trackPen(PS_SOLID, 1, trackPenColor);
        const CBrush trackBrush(trackBrushColor);
        const GdiObjectSelection soPen(&dc, &trackPen);
        const GdiObjectSelection soBrush(&dc, &trackBrush);
        dc.RoundRect(rect, CPoint(4, 4));
    }

    // Measure the fill inside the clip region so even the first percent is visible on narrow bars.
    const COLORREF progColor = DarkMode::SystemColor(COLOR_HIGHLIGHT);
    CRect progRect = rect;
    progRect.Deflate(2, 2, 1, 1);
    CRect fillRect;

    if (!progRect.IsEmpty())
    {
        const CRect clipRect = progRect;
        const int width = progRect.Width();
        bool hasFill = false;
        if (GetStyle() & PBS_MARQUEE)
        {
            const int blockWidth = std::max(10, width / 5);
            progRect.left += static_cast<int>(m_marqueePhase * (width + blockWidth)) - blockWidth;
            progRect.right = progRect.left + blockWidth;
            hasFill = true;
        }
        else if (const auto [lower, upper] = GetRange(); upper > lower)
        {
            if (const int pos = GetPos(); pos > lower)
            {
                const int filled = static_cast<int>(static_cast<int64_t>(width) * (pos - lower) / (upper - lower));
                progRect.right = progRect.left + std::max(1, filled);
                hasFill = true;
            }
        }

        if (hasFill)
        {
            CRgn clipRgn(clipRect, 2, 2);
            dc.SelectClipRgn(&clipRgn);
            dc.FillSolidRect(progRect, progColor);
            dc.SelectClipRgn(nullptr);
            fillRect.Intersect(clipRect, progRect);
        }
    }

    if (const int textLength = ::GetWindowTextLengthW(m_hWnd); textLength > 0)
    {
        std::wstring text(static_cast<size_t>(textLength) + 1, L'\0');
        text.resize(::GetWindowTextW(m_hWnd, text.data(), static_cast<int>(text.size())));
        CRect innerRect = rect;
        innerRect.Deflate(1, 1);
        const HFONT font = reinterpret_cast<HFONT>(::SendMessageW(m_hWnd, WM_GETFONT, 0, 0));
        DrawProgressOverlayText(dc.Handle(), innerRect, fillRect, text, progColor,
            trackBrushColor, font != nullptr ? font : GetAppFont(m_hWnd), m_textAlign);
    }
}
