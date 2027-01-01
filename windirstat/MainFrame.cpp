// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "VisualizationPane.h"
#include "FileTabbedView.h"
#include "FileTreeView.h"
#include "ExtensionView.h"
#include "ProgressDlg.h"
#include "DrawTextCache.h"

/////////////////////////////////////////////////////////////////////////////

void CSplitterWnd::OnTrackingChanged(const bool tracking)
{
    // Keep the cached graph visible until a drag that resizes it finishes.
    if (auto* pane = CMainFrame::Get()->GetVisualizationPane(); IsChild(pane->Handle()))
        pane->SuspendRecalculationDrawing(tracking);
}

void CSplitterWnd::CommitPosition()
{
    const CRect client = GetClientRect();
    const int total = IsVertical() ? client.Width() : client.Height();
    if (total <= 0) return;

    // Only the two optional views can be hidden by dragging their divider to the edge.
    auto* frame = CMainFrame::Get();
    const int minimum = ScaleForDpi(COptions::MinimizeViewThreshold);
    for (const int index : { 0, 1 })
    {
        const CWnd* pane = GetPane(index);
        const bool visible = m_paneSizes[index] > minimum;
        if (pane == frame->GetVisualizationPane()) frame->ShowVisualization(visible);
        else if (pane == frame->GetExtensionView())
        {
            frame->GetExtensionView()->ShowTypes(visible);
            COptions::ShowFileTypes = visible;
        }
        else continue;

        if (!visible) return frame->ApplyPaneVisibility();
    }

    m_savedRatio = m_ratio = static_cast<double>(m_paneSizes[0]) / total;
}

void CSplitterWnd::SetSplitterPos(const double ratio)
{
    m_ratio = ratio;
    const CRect client = GetClientRect();
    m_paneSizes[0] = static_cast<int>(ratio * (IsVertical() ? client.Width() : client.Height()));
    UpdateLayout();
}

void CSplitterWnd::RestoreSplitterPos(const double defaultRatio)
{
    // A ratio saved on a larger desktop may collapse a pane at the current size.
    if (m_savedRatio > 0 && m_savedRatio < 1)
    {
        SetSplitterPos(m_savedRatio);
        if (std::ranges::min(m_paneSizes) > ScaleForDpi(COptions::MinimizeViewThreshold)) return;
    }
    SetSplitterPos(defaultRatio);
}

/////////////////////////////////////////////////////////////////////////////

void CPacmanControl::Drive()
{
    if (IsWindow(m_hWnd))
    {
        m_pacman.UpdatePosition();
        RedrawWindow();
    }
}

void CPacmanControl::Start()
{
    m_pacman.Start();
}

void CPacmanControl::Stop()
{
    m_pacman.Stop();
}

int CPacmanControl::OnCreate(LPCREATESTRUCT /*lpCreateStruct*/)
{
    if (CallDefaultHandler() == -1)
    {
        return -1;
    }

    m_pacman.Reset();
    m_pacman.Start();
    return 0;
}

bool CPacmanControl::OnEraseBkgnd(CDC*)
{
    return true;
}

void CPacmanControl::OnPaint()
{
    CPaintDC paintDC(this);
    CBufferedDC dc(paintDC, this);

    // Draw the animation
    const CRect rc = GetClientRect();
    m_pacman.Draw(&dc, rc, DarkMode::SystemColor(
        DarkMode::IsDarkModeActive() ? COLOR_WINDOW : COLOR_BTNFACE));

    // Draw the borders

    CStatusBar::DrawPaneBorder(dc, rc);

}

CMainFrame::CMainFrame() = default;

CMainFrame::~CMainFrame()
{
    if (m_accelerators) DestroyAcceleratorTable(m_accelerators);
}

void CMainFrame::OnSetFocus(WindowRef /*pOldWnd*/)
{
    CallDefaultHandler();
    if (HasFocus() && GetLogicalFocus() != LF_NONE)
    {
        MoveFocus(GetLogicalFocus());
    }
}

void CMainFrame::OnKeyDown(const UINT nChar, UINT /*nRepCnt*/, UINT /*nFlags*/)
{
    if (nChar == VK_TAB)
    {
        MoveFocus(LF_FILETREE);
        return;
    }
    CallDefaultHandler();
}

LRESULT CMainFrame::OnTaskButtonCreated(WPARAM, LPARAM)
{
    if (!m_taskbarList && FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr,
        CLSCTX_ALL, IID_PPV_ARGS(&m_taskbarList))))
    {
        VTRACE(L"CoCreateInstance(CLSCID_TaskbarList, nullptr, CLSCTX_ALL) failed");
        return 0;
    }

    // Restore both state and position even if a paused scan has no timer updates.
    m_taskbarButtonState = TBPF_NOPROGRESS;
    if (m_workingItem) UpdateProgress();
    return 0;
}

void CMainFrame::UpdateProgressRange(const ULONGLONG range)
{
    // Resync the range to the hardlink-adjusted scan size so progress converges to 100%.
    if (m_progressRange) m_progressRange = range;
}

void CMainFrame::SetProgressComplete()
{
    // Disable any potential suspend state
    SuspendState(false);

    CFileTreeControl::Get()->SortItems();
    CFileDupeControl::Get()->SortItems();

    // Workers have stopped, so refill largest files without waiting for the scan thread to exit.
    CFileTopControl::Get()->UpdateItems();

    if (m_taskbarList)
    {
        m_taskbarList->SetProgressState(*this, m_taskbarButtonState = TBPF_NOPROGRESS);
    }

    DestroyProgress();
    CWinDirStatModel::Get()->SetScanTitlePrefix(wds::strEmpty);

    // Scan commands stay disabled until the coordinator returns from this callback and exits.
    m_toolBarRefreshPending = true;
}

void CMainFrame::SuspendState(const bool suspend)
{
    m_scanSuspend = suspend;
    CPacman::SetGlobalSuspendState(suspend);
    UpdateProgress();
}

static double ComputeMftDriveFraction(const DriveTelemetry& drive) noexcept
{
    if (drive.mftDone.load(std::memory_order_relaxed)) return 1.0;
    const ULONGLONG planned = drive.plannedMftBytes.load(std::memory_order_relaxed);
    if (planned == 0) return 0.0;
    const ULONGLONG processed = std::min(
        drive.readMftBytes.load(std::memory_order_relaxed) +
        drive.skippedMftBytes.load(std::memory_order_relaxed),
        planned);
    const double readFrac = static_cast<double>(processed) / static_cast<double>(planned);
    const ULONGLONG totalParts = drive.totalPartitions.load(std::memory_order_relaxed);
    const ULONGLONG mergedParts = drive.mergedPartitions.load(std::memory_order_relaxed);
    const double mergeFrac = totalParts > 0
        ? std::min(1.0, static_cast<double>(mergedParts) / static_cast<double>(totalParts))
        : 0.0;
    return 0.90 * readFrac + 0.10 * mergeFrac;
}

void CMainFrame::UpdateProgress()
{
    auto* model = CWinDirStatModel::Get();
    const auto root = model->GetRootItem();
    if (!root) return;

    // Disk usage is meaningful only when the scan excludes other volumes and directory loops.
    if (root != m_workingItem)
    {
        if (root->IsDone()) return;
        m_workingItem = root;
        m_progressPos = 0;
        m_lastDisplayPhase = ScanPhase::Idle;
        m_unifiedHighWaterPercent = 0;
        m_progressRange = COptions::ExcludeVolumeMountPoints && COptions::ExcludeJunctions &&
            COptions::ExcludeSymbolicLinksDirectory ? root->GetProgressRange() : 0;
        if (m_progressRange) CreateStatusProgress();
        else CreatePacmanProgress();
    }

    // Hard links can count more than once until the scan finishes, and hold at 99% while duplicate hashes remain.
    const ULONGLONG rawPos = m_progressRange ? root->GetProgressPos() : 0;
    m_progressPos = m_progressRange ? CFileDupeControl::AdjustProgressPos(rawPos, m_progressPos) : 0;
    const bool hashingPending = CFileDupeControl::HasPendingHashes();
    const int legacyPercent = m_progressRange ? static_cast<int>(
        std::min(hashingPending ? 99.0 : 100.0, static_cast<double>(m_progressPos) * 100 / m_progressRange)) : 0;

    const std::wstring& scanningString = Localization::Lookup(IDS_SCANNING);
    const std::wstring& suspendString = Localization::Lookup(IDS_SUSPENDED);

    // Keep tooltip activation aligned with live setting changes even mid-scan.
    const bool verbose = m_progress != nullptr && COptions::VerboseScanProgress;
    if (m_progress != nullptr && IsWindow(m_progressToolTip.Handle()) && m_progressToolTipActive != verbose)
    {
        m_progressToolTipActive = verbose;
        if (!verbose) m_progressToolTip.Pop();
        m_progressToolTip.Activate(verbose);
    }

    bool marquee = false;
    int barPercent = 0;
    ULONGLONG taskbarPos = 0;
    ULONGLONG taskbarRange = 100;
    bool taskbarMeasured = false;
    std::wstring overlayText;
    std::wstring titlePrefix;

    if (!verbose)
    {
        barPercent = legacyPercent;
        marquee = barPercent == 0;
        taskbarMeasured = barPercent > 0 && barPercent < 100;
        taskbarPos = (hashingPending && m_progressRange > 0) ? std::min(m_progressPos, m_progressRange - 1) : m_progressPos;
        taskbarRange = m_progressRange;
        titlePrefix = barPercent > 0 ? std::to_wstring(barPercent) + L"%" : scanningString;
        if (m_scanSuspend) titlePrefix += L" " + suspendString;
        overlayText = titlePrefix;
    }
    else
    {
        // Resolve phase with MFT-first precedence so multi-drive overlap never jumps backward mid-MFT.
        const auto& telemetry = model->GetScanProgress();
        const ScanPhase rawPhase = telemetry.phase.load(std::memory_order_acquire);
        const uint32_t mftPending = telemetry.mftPendingDrives.load(std::memory_order_acquire);
        const ScanPhase displayPhase =
            rawPhase == ScanPhase::Finalizing ? ScanPhase::Finalizing :
            rawPhase == ScanPhase::HashingDuplicates ? ScanPhase::HashingDuplicates :
            mftPending > 0 ? ScanPhase::ReadingMft :
            ScanPhase::Scanning;
        m_lastDisplayPhase = displayPhase;

        const bool heavyLane = telemetry.heavyLaneEnabled.load(std::memory_order_relaxed);
        const bool hasActiveNtfs = mftPending > 0 || std::ranges::any_of(telemetry.drives, [](const auto& d)
        {
            return d->isNtfs.load(std::memory_order_relaxed) && !d->mftFallback.load(std::memory_order_relaxed);
        });
        const int mftWeight = hasActiveNtfs ? (heavyLane ? 15 : 25) : 0;
        const int hashWeight = heavyLane ? 30 : 0;
        constexpr int finalizeWeight = 5;
        const int scanWeight = 100 - mftWeight - hashWeight - finalizeWeight;
        const int hashStart = mftWeight + scanWeight;
        constexpr int finalizeStart = 95;

        switch (displayPhase)
        {
        case ScanPhase::ReadingMft:
        {
            const std::wstring label = Localization::Lookup(IDS_SCAN_STATUS_READING_MFT);
            ULONGLONG plannedTotal = 0;
            ULONGLONG processedTotal = 0;
            double mftWorkSum = 0.0;
            for (const auto& drive : telemetry.drives)
            {
                if (!drive->isNtfs.load(std::memory_order_relaxed)) continue;
                const ULONGLONG planned = drive->plannedMftBytes.load(std::memory_order_relaxed);
                plannedTotal += planned;
                processedTotal += std::min(
                    drive->readMftBytes.load(std::memory_order_relaxed) +
                    drive->skippedMftBytes.load(std::memory_order_relaxed),
                    planned);
                mftWorkSum += static_cast<double>(planned) * ComputeMftDriveFraction(*drive);
            }
            if (telemetry.mftUnregisteredDrives.load(std::memory_order_acquire) > 0 || plannedTotal == 0)
            {
                if (m_unifiedHighWaterPercent == 0)
                {
                    marquee = true;
                    overlayText = label;
                }
                else
                {
                    barPercent = m_unifiedHighWaterPercent;
                    overlayText = std::format(L"{}% \u2014 {}", barPercent, label);
                }
            }
            else
            {
                const int computed = static_cast<int>(
                    std::clamp(mftWorkSum / static_cast<double>(plannedTotal), 0.0, 1.0) * mftWeight);
                m_unifiedHighWaterPercent = std::max(m_unifiedHighWaterPercent, computed);
                barPercent = m_unifiedHighWaterPercent;
                overlayText = std::format(L"{}% \u2014 {} ({} / {})", barPercent, label,
                    FormatBytes(std::min(processedTotal, plannedTotal)), FormatBytes(plannedTotal));
            }
            break;
        }
        case ScanPhase::HashingDuplicates:
        {
            const std::wstring label = Localization::Lookup(IDS_SCAN_STATUS_HASHING_DUPLICATES);
            const auto snap = CFileDupeControl::GetHashProgressSnapshot();
            if (snap.heavyBytesTotal == 0)
            {
                m_unifiedHighWaterPercent = std::max(m_unifiedHighWaterPercent, hashStart);
                barPercent = m_unifiedHighWaterPercent;
                overlayText = std::format(L"{}% \u2014 {}", barPercent, label);
            }
            else
            {
                const ULONGLONG doneBytes = std::min(snap.heavyBytesDone, snap.heavyBytesTotal);
                const double hashFrac = static_cast<double>(doneBytes) / static_cast<double>(snap.heavyBytesTotal);
                const int computed = hashStart + static_cast<int>(std::clamp(hashFrac, 0.0, 1.0) * hashWeight);
                m_unifiedHighWaterPercent = std::max(m_unifiedHighWaterPercent, computed);
                barPercent = m_unifiedHighWaterPercent;
                overlayText = std::format(L"{}% \u2014 {} ({} / {}, {} / {})", barPercent, label,
                    FormatCount(std::min(snap.heavyFilesDone, snap.heavyFilesTotal)), FormatCount(snap.heavyFilesTotal),
                    FormatBytes(doneBytes), FormatBytes(snap.heavyBytesTotal));
            }
            break;
        }
        case ScanPhase::Finalizing:
        {
            const int step = std::min<int>(finalizeWeight, telemetry.finalizingStep.load(std::memory_order_relaxed));
            const int computed = finalizeStart + step;
            m_unifiedHighWaterPercent = std::max(m_unifiedHighWaterPercent, computed);
            barPercent = m_unifiedHighWaterPercent;
            overlayText = std::format(L"{}% \u2014 {}", barPercent, Localization::Lookup(IDS_SCAN_STATUS_FINALIZING));
            break;
        }
        default:
        {
            const bool allNtfsLoaded = !telemetry.drives.empty() &&
                std::ranges::all_of(telemetry.drives, [](const auto& d)
                {
                    return d->isNtfs.load(std::memory_order_relaxed) &&
                        !d->mftFallback.load(std::memory_order_relaxed) &&
                        d->ntfsEntriesTotal.load(std::memory_order_relaxed) > 0;
                });
            if (allNtfsLoaded)
            {
                ULONGLONG entriesTotal = 0;
                ULONGLONG entriesProcessed = 0;
                for (const auto& drive : telemetry.drives)
                {
                    const ULONGLONG total = drive->ntfsEntriesTotal.load(std::memory_order_relaxed);
                    const bool driveDone = drive->root != nullptr && drive->root->IsDone();
                    entriesTotal += total;
                    entriesProcessed += driveDone ? total :
                        std::min(drive->ntfsEntriesProcessed.load(std::memory_order_relaxed), total);
                }
                const double scanFrac = entriesTotal > 0
                    ? static_cast<double>(entriesProcessed) / static_cast<double>(entriesTotal)
                    : 0.0;
                const int computed = mftWeight + static_cast<int>(std::clamp(scanFrac, 0.0, 1.0) * scanWeight);
                m_unifiedHighWaterPercent = std::max(m_unifiedHighWaterPercent, computed);
                barPercent = m_unifiedHighWaterPercent;
                overlayText = std::format(L"{}% \u2014 {} ({} / {})", barPercent, scanningString,
                    FormatCount(std::min(entriesProcessed, entriesTotal)), FormatCount(entriesTotal));
            }
            else
            {
                // Avoid subtracting deferred heavy-hash bytes so Scanning stays independent of the Hashing band.
                const double scanFrac = m_progressRange > 0
                    ? static_cast<double>(rawPos) / static_cast<double>(m_progressRange)
                    : 0.0;
                const int computed = mftWeight + static_cast<int>(std::clamp(scanFrac, 0.0, 1.0) * scanWeight);
                m_unifiedHighWaterPercent = std::max(m_unifiedHighWaterPercent, computed);
                barPercent = m_unifiedHighWaterPercent;
                if (barPercent > 0)
                {
                    overlayText = std::format(L"{}% \u2014 {}", barPercent, scanningString);
                }
                else
                {
                    marquee = true;
                    overlayText = scanningString;
                }
            }
            break;
        }
        }

        if (m_scanSuspend) overlayText += L" " + suspendString;
        taskbarMeasured = !marquee && barPercent > 0;
        taskbarPos = static_cast<ULONGLONG>(barPercent);
        taskbarRange = 100;
        titlePrefix = !marquee ? std::to_wstring(barPercent) + L"%" : scanningString;
        if (m_scanSuspend) titlePrefix += L" " + suspendString;
    }

    // Derive the taskbar state from the same reading on every transition, including resume.
    if (m_taskbarList)
    {
        auto state = TBPF_NOPROGRESS;
        if (m_scanSuspend) state = TBPF_PAUSED;
        else if (taskbarMeasured) state = TBPF_NORMAL;
        else if (m_progress != nullptr) state = TBPF_INDETERMINATE;
        if (state != m_taskbarButtonState && SUCCEEDED(m_taskbarList->SetProgressState(*this, state)))
            m_taskbarButtonState = state;
        if (taskbarMeasured) m_taskbarList->SetProgressValue(*this, taskbarPos, taskbarRange);
    }

    if (m_progress == nullptr)
    {
        m_pacman.Drive();
        model->SetScanTitlePrefix(titlePrefix);
        return;
    }

    if (marquee)
    {
        if (!m_scanSuspend) m_progress.AdvanceMarquee();
    }
    else
    {
        m_progress.SetPercentage(barPercent);
    }
    if (m_progress.GetText() != overlayText) m_progress.SetText(overlayText);
    model->SetScanTitlePrefix(titlePrefix);
}

std::wstring CMainFrame::FormatProgressToolTip() const
{
    const auto* model = CWinDirStatModel::Get();
    if (model == nullptr) return {};

    const auto& telemetry = model->GetScanProgress();
    const ULONGLONG nowMs = CItem::GetScanTickCountMs();
    const ULONGLONG startMs = telemetry.scanStartTick.load(std::memory_order_relaxed);
    const ULONGLONG elapsedMs = (startMs > 0 && nowMs > startMs) ? (nowMs - startMs) : 0;

    std::wstring phaseLabel;
    switch (m_lastDisplayPhase)
    {
    case ScanPhase::ReadingMft: phaseLabel = Localization::Lookup(IDS_SCAN_STATUS_READING_MFT); break;
    case ScanPhase::HashingDuplicates: phaseLabel = Localization::Lookup(IDS_SCAN_STATUS_HASHING_DUPLICATES); break;
    case ScanPhase::Finalizing: phaseLabel = Localization::Lookup(IDS_SCAN_STATUS_FINALIZING); break;
    default: phaseLabel = Localization::Lookup(IDS_SCANNING); break;
    }
    if (m_scanSuspend) phaseLabel += L" " + Localization::Lookup(IDS_SUSPENDED);

    std::wstring text = std::format(L"{} \u2014 {}", phaseLabel, FormatMilliseconds(elapsedMs));

    const std::wstring doneLabel = Localization::Lookup(IDS_SCAN_STATUS_DONE);
    const std::wstring readingMftLabel = Localization::Lookup(IDS_SCAN_STATUS_READING_MFT);
    const std::wstring scanningLabel = Localization::Lookup(IDS_SCANNING);

    for (const auto& drive : telemetry.drives)
    {
        const bool isNtfs = drive->isNtfs.load(std::memory_order_relaxed);
        const bool mftDone = drive->mftDone.load(std::memory_order_relaxed);
        const bool mftFallback = drive->mftFallback.load(std::memory_order_relaxed);

        if (isNtfs && !mftDone)
        {
            const ULONGLONG planned = drive->plannedMftBytes.load(std::memory_order_relaxed);
            const ULONGLONG read = drive->readMftBytes.load(std::memory_order_relaxed);
            const ULONGLONG inlineSkipped = drive->skippedMftBytes.load(std::memory_order_relaxed);
            const ULONGLONG mftStart = drive->mftStartTick.load(std::memory_order_relaxed);
            const ULONGLONG mftElapsed = (mftStart > 0 && nowMs > mftStart) ? (nowMs - mftStart) : 0;

            std::wstring speedSuffix;
            if (read > 0 && mftElapsed >= 50)
            {
                const auto speed = static_cast<ULONGLONG>(static_cast<double>(read) * 1000.0 / static_cast<double>(mftElapsed));
                speedSuffix = std::format(L", {}/s", FormatBytes(speed));
            }

            if (planned > 0)
            {
                const ULONGLONG processed = std::min(read + inlineSkipped, planned);
                const int pct = static_cast<int>(std::clamp(ComputeMftDriveFraction(*drive), 0.0, 1.0) * 100.0);
                text += std::format(L"\n{}  {}  {}%  ({} / {}{})",
                    drive->label, readingMftLabel, pct, FormatBytes(processed), FormatBytes(planned), speedSuffix);
            }
            else
            {
                text += std::format(L"\n{}  {}", drive->label, readingMftLabel);
            }
            continue;
        }

        const bool driveDone = drive->root != nullptr && drive->root->IsDone();
        const ULONG readJobs = drive->root != nullptr ? drive->root->GetReadJobs() : 0;
        const ULONGLONG range = drive->root != nullptr ? drive->root->GetProgressRange() : 0;
        const ULONGLONG pos = drive->root != nullptr ? std::min(drive->root->GetProgressPos(), range) : 0;

        text += std::format(L"\n{}  {}", drive->label, driveDone ? doneLabel : scanningLabel);
        const ULONGLONG entriesTotal = drive->ntfsEntriesTotal.load(std::memory_order_relaxed);
        if (isNtfs && !mftFallback && entriesTotal > 0)
        {
            const ULONGLONG entriesDone = driveDone ? entriesTotal :
                std::min(drive->ntfsEntriesProcessed.load(std::memory_order_relaxed), entriesTotal);
            const int pct = static_cast<int>(std::min<ULONGLONG>(100, entriesDone * 100ull / entriesTotal));
            text += std::format(L"  {}%  ({} / {})", pct, FormatCount(entriesDone), FormatCount(entriesTotal));
        }
        else if (range > 0)
        {
            const int pct = static_cast<int>(std::min<ULONGLONG>(100, pos * 100ull / range));
            text += std::format(L"  {}%  ({} / {})", pct, FormatBytes(pos), FormatBytes(range));
        }

        if (!driveDone && readJobs > 0)
        {
            text += L"  " + (readJobs == 1 ?
                Localization::Lookup(IDS_ONEREADJOB) :
                Localization::Format(IDS_sREADJOBS, FormatCount(readJobs)));
        }
    }

    if (COptions::ScanForDuplicates)
    {
        const auto snap = CFileDupeControl::GetHashProgressSnapshot();
        if (snap.heavyFilesTotal > 0)
        {
            const ULONGLONG heavyElapsed = (snap.heavyStartTick > 0 && nowMs > snap.heavyStartTick) ?
                (nowMs - snap.heavyStartTick) : 0;
            std::wstring heavySpeed;
            if (m_lastDisplayPhase == ScanPhase::HashingDuplicates && snap.heavyBytesDone > 0 && heavyElapsed >= 50)
            {
                const auto speed = static_cast<ULONGLONG>(
                    static_cast<double>(snap.heavyBytesDone) * 1000.0 / static_cast<double>(heavyElapsed));
                heavySpeed = std::format(L", {}/s", FormatBytes(speed));
            }
            text += std::format(L"\n\n{}: {} / {} ({} / {}{})",
                Localization::Lookup(IDS_SCAN_STATUS_HASHING_DUPLICATES),
                FormatCount(std::min(snap.heavyFilesDone, snap.heavyFilesTotal)), FormatCount(snap.heavyFilesTotal),
                FormatBytes(std::min(snap.heavyBytesDone, snap.heavyBytesTotal)), FormatBytes(snap.heavyBytesTotal),
                heavySpeed);
        }
        else if (snap.heavyRemaining > 0)
        {
            text += std::format(L"\n\n{}: {}",
                Localization::Lookup(IDS_SCAN_STATUS_HASHING_DUPLICATES),
                FormatCount(snap.heavyRemaining));
        }
    }

    return text;
}

void CMainFrame::OnProgressToolTipGetDispInfo(NMHDR* pNMHDR, LRESULT* pResult)
{
    if (pNMHDR->hwndFrom != m_progressToolTip.Handle() || !COptions::VerboseScanProgress)
    {
        *pResult = 0;
        return;
    }

    m_progressToolTipText = FormatProgressToolTip();
    auto* info = reinterpret_cast<NMTTDISPINFOW*>(pNMHDR);
    info->lpszText = m_progressToolTipText.empty() ? nullptr : m_progressToolTipText.data();
    *pResult = 0;
}

void CMainFrame::CreateStatusProgress()
{
    UpdatePaneText();
    if (m_progress.m_hWnd == nullptr)
    {
        CRect rc = m_wndStatusBar.GetPaneRect(CStatusBar::PaneId::Idle);
        rc.Deflate(m_wndStatusBar.ScaleForDpi(3), m_wndStatusBar.ScaleForDpi(2),
            m_wndStatusBar.ScaleForDpi(5), m_wndStatusBar.ScaleForDpi(2));
        rc.right = std::max(rc.left, rc.right);
        rc.bottom = std::max(rc.top, rc.bottom);
        m_progress.Create(WS_CHILD | WS_VISIBLE, rc, &m_wndStatusBar, ID_WDS_CONTROL);
        m_progress.ModifyStyle(WS_BORDER, 0);
        m_progress.SetTextAlign(DT_LEFT);

        if (m_progressToolTip.m_hWnd == nullptr && m_progressToolTip.Create(this))
        {
            m_progressToolTip.SetFont(GetAppFont(Handle()));
            m_progressToolTip.AddTool(WindowRef(m_progress.Handle()), LPSTR_TEXTCALLBACKW, WindowRef(Handle()));
            m_progressToolTip.SetMaxTipWidth(ScaleForDpi(1000));
            m_progressToolTip.SendNativeMessage(TTM_SETDELAYTIME, TTDT_AUTOPOP, MAKELPARAM(30000, 0));
            m_progressToolTipActive = COptions::VerboseScanProgress;
            m_progressToolTip.Activate(m_progressToolTipActive);
        }

        OnAppearanceChanged();
    }
}

void CMainFrame::CreatePacmanProgress()
{
    if (m_pacman.m_hWnd == nullptr)
    {
        // Place the Pacman control across the idle status pane
        const CRect rc = m_wndStatusBar.GetPaneRect(CStatusBar::PaneId::Idle);
        m_pacman.CreateChild(WS_VISIBLE, rc, &m_wndStatusBar, ID_WDS_CONTROL);
        m_pacman.Start();
    }
}

void CMainFrame::DestroyProgress()
{
    if (IsWindow(m_progressToolTip.Handle()))
    {
        m_progressToolTip.Pop();
        m_progressToolTip.DestroyWindow();
        m_progressToolTip.m_hWnd = nullptr;
    }
    m_progressToolTipText.clear();
    m_progressToolTipActive = false;
    m_lastDisplayPhase = ScanPhase::Idle;
    m_unifiedHighWaterPercent = 0;

    if (IsWindow(m_progress))
    {
        m_progress.DestroyWindow();
        m_progress.m_hWnd = nullptr;
    }
    else if (IsWindow(m_pacman.m_hWnd))
    {
        m_pacman.Stop();
        m_pacman.DestroyWindow();
        m_pacman.m_hWnd = nullptr;
    }

    m_workingItem = nullptr;
    m_progressRange = 0;
    m_progressPos = 0;
    UpdatePaneText();
}

void CMainFrame::SetStatusPaneText(const CDC& cdc, const CStatusBar::PaneId pane,
    const std::wstring & text, const int minWidth)
{
    // set status path width and then set text
    const auto cx = cdc.GetTextExtent(text).cx;
    m_wndStatusBar.SetPaneText(pane, text, std::max(static_cast<int>(cx), ScaleForDpi(minWidth)));
}

int CMainFrame::OnCreate(LPCREATESTRUCT)
{
    if (CallDefaultHandler() == -1 || !OnCreateClient()) return -1;

    // Set up the bars before positioning the watcher filter.
    if (!m_wndStatusBar.Create(this) || !m_wndToolBar.Create(this) ||
        !m_wndToolBarOverflow.Create(this, WDS_TOOLBAR_OVERFLOW_ID, TBSTYLE_LIST, TBSTYLE_EX_MIXEDBUTTONS) ||
        !m_wndToolBarOverflowPopup.Create(this)) return -1;
    UpdatePaneText();
    if (!m_watcherFilter.Create(WS_CHILD | WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
        CRect(), &m_wndToolBar, ID_WATCHER_FILTER)) return -1;
    m_watcherFilter.SendNativeMessage(EM_SETCUEBANNER, true, Localization::Lookup(IDS_WATCHER_FILTER).c_str());

    // Save the unscaled default button size before any SetMetrics call
    m_defaultButtonSize = m_wndToolBar.GetButtonSize();
    RebuildToolBar();

    // Show or hide status bar if requested
    if (!COptions::ShowStatusBar) m_wndStatusBar.ShowWindow(SW_HIDE);
    if (!COptions::ShowToolBar) m_wndToolBar.ShowWindow(SW_HIDE);

    // apply dark mode to main frame window
    DarkMode::AdjustControls(Handle());

    OnAppearanceChanged();

    return 0;
}

void CMainFrame::InitialShowWindow()
{
    const WINDOWPLACEMENT wpsetting = COptions::MainWindowPlacement;
    if (wpsetting.length != 0)
    {
        SetWindowPlacement(&wpsetting);
    }

    m_placementRestored = true;
    SetTimer(ID_WDS_CONTROL, 25);
}

void CMainFrame::InvokeInMessageThread(std::function<void()> callback) const
{
    if (m_ownerThreadId == GetCurrentThreadId()) callback();
    else Get()->SendMessage(WM_CALLBACKUI, 0, &callback);
}

bool CMainFrame::RouteCommand(const UINT nID, const int nCode, CCmdUI* state, const bool execute)
{
    // While deletions run, the only operations left are further deletions
    if (const auto* model = CWinDirStatModel::Get(); model != nullptr && model->IsDeleting() &&
        (nCode == CommandCode || nCode == UpdateCode) &&
        nID != ID_CLEANUP_DELETE && nID != ID_CLEANUP_DELETE_BIN && nID != ID_CLEANUP_EMPTY_FOLDER)
    {
        if (state != nullptr) state->Enable(false);
        return true;
    }

    // Give the focused control and its ancestors precedence over frame, model and app commands.
    if (const HWND focus = ::GetFocus(); IsChild(focus))
    {
        for (HWND window = focus; window && window != m_hWnd; window = ::GetParent(window))
            if (CWnd* target = FindAttached(window); target && target->RouteCommand(nID, nCode, state, execute))
                return true;
    }
    if (CWnd::RouteCommand(nID, nCode, state, execute)) return true;
    if (auto* model = CWinDirStatModel::Get(); model && model->RouteCommand(nID, nCode, state, execute)) return true;
    return CDirStatApp::Get()->RouteCommand(nID, nCode, state, execute);
}

bool CMainFrame::PreprocessMessage(MSG* pMsg)
{
    // Escape cancels running deletions, whose progress dialog leaves the keyboard with this window
    if (auto* model = CWinDirStatModel::Get(); pMsg->message == WM_KEYDOWN && pMsg->wParam == VK_ESCAPE &&
        model != nullptr && model->IsDeleting())
    {
        model->CancelDeletions(false);
        return true;
    }
    return m_accelerators && TranslateAcceleratorW(m_hWnd, m_accelerators, pMsg);
}

void CMainFrame::OnClose()
{
    if (m_shuttingDown) return;
    CWaitCursor wc;

    // Mark process as shutting down
    m_shuttingDown = true;

    // Stop deletions before the tree they read goes away
    CWinDirStatModel::Get()->CancelDeletions(true);

    // Abort the scan and wait for workers to exit
    CWinDirStatModel::Get()->StopScanningEngine(CWinDirStatModel::Abort);

    if (m_cleanupThread.joinable()) RunTaskWithUiUpdates([this] { m_cleanupThread.join(); });

    // Stop icon queue
    GetIconHandler()->StopAsyncShellInfoQueue();

    CallDefaultHandler();
}

void CMainFrame::OnDestroy()
{
    // Mark process as shutting down
    m_shuttingDown = true;

    // Force early cleanup of taskbar resources
    m_taskbarList.Release();

    SavePersistentAttributes();

    // Windows destroys child windows after WM_DESTROY returns.
    CallDefaultHandler();
    PostQuitMessage(0);
}

void CMainFrame::SavePersistentAttributes() const
{
    if (!m_placementRestored) return;

    // Save our window position
    WINDOWPLACEMENT wp = { .length = sizeof(wp) };
    GetWindowPlacement(&wp);
    COptions::MainWindowPlacement = wp;

    COptions::ShowToolBar = (m_wndToolBar.GetStyle() & WS_VISIBLE) != 0;
    COptions::ShowStatusBar = (m_wndStatusBar.GetStyle() & WS_VISIBLE) != 0;
    COptions::ShowFileTypes = GetExtensionView()->IsShowTypes();
    COptions::ShowVisualization = IsVisualizationShown();
}

void CMainFrame::OnEndSession(const bool ending) const
{
    if (ending) PersistedSetting::WritePersistedProperties();
}

void CMainFrame::PostNcDestroy()
{
    // Child controls have captured their final persistent state by this point.
    PersistedSetting::WritePersistedProperties();
}

bool CMainFrame::OnCreateClient()
{
    // The splitters and views persist; RebuildLayout arranges the views for the selected layout.
    if (!m_splitter.Create(this) || !m_subSplitter.Create(&m_splitter)) return false;

    // Publish the views only once all of them exist.
    auto visualizationPane = std::make_unique<CVisualizationPane>();
    auto fileTabbedView = std::make_unique<CFileTabbedView>();
    auto extensionView = std::make_unique<CExtensionView>();
    constexpr DWORD style = WS_VISIBLE | WS_CLIPSIBLINGS;
    if (!visualizationPane->CreateChild(style | WS_CLIPCHILDREN, CRect(), &m_splitter, 0) ||
        !fileTabbedView->CreateChild(style, CRect(), &m_splitter, 0) ||
        !extensionView->CreateChild(style, CRect(), &m_splitter, 0)) return false;

    m_visualizationPane = std::move(visualizationPane);
    m_fileTabbedView = std::move(fileTabbedView);
    m_extensionView = std::move(extensionView);

    GetExtensionView()->ShowTypes(COptions::ShowFileTypes);

    m_layoutPopup.Create(this);
    RebuildLayout();
    return true;
}

void CMainFrame::UpdateAllPanes(CWnd* sender, const MODEL_CHANGE change, CItem* item) const
{
    const std::array<CWinDirStatPane*, 3> panes{
        m_fileTabbedView.get(), m_extensionView.get(), m_visualizationPane.get()
    };
    for (CWinDirStatPane* pane : panes)
    {
        if (pane != nullptr && pane != sender)
        {
            pane->OnUpdate(sender, change, item);
        }
    }
}

void CMainFrame::UpdateFrameTitleForScan(const std::wstring_view scanName)
{
    SetText(scanName.empty() ? m_baseTitle : std::format(L"{} - {}", m_baseTitle, scanName));
}

std::wstring CMainFrame::GetFullBaseTitle()
{
    return std::format(L"{}{}", GetAppTitle(),
        IsElevationActive() ? std::format(L" ({})", Localization::Lookup(IDS_ADMIN)) : wds::strEmpty);
}

bool CMainFrame::Create()
{
    // Set the title and activation policy before Windows creates the frame.
    m_baseTitle = GetFullBaseTitle();
    const DWORD exStyle = CDirStatApp::Get()->GetReportCommand().IsExport() ? WS_EX_NOACTIVATE : 0;
    constexpr auto className = L"WdsWindow.Main";
    if (!RegisterWindowClass(className, CS_DBLCLKS, reinterpret_cast<HBRUSH>(COLOR_3DFACE + 1),
        LoadIconW(GetAppInstance(), MAKEINTRESOURCEW(IDR_MAINFRAME)))) return false;
    auto menu = CMenu::LoadResource(IDR_MAINFRAME);
    if (!menu || !CreateEx(exStyle, className, m_baseTitle.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, menu.Handle())) return false;

    // The frame owns its menu for the lifetime of the window.
    menu.Detach();
    m_accelerators = LoadAcceleratorsW(GetAppInstance(), MAKEINTRESOURCEW(IDR_MAINFRAME));
    UpdateLayout();
    Localization::UpdateMenu(GetMenu());
    ApplyMenuFont(m_hWnd);
    Localization::UpdateDialogs(*this);
    UpdateFrameTitleForScan();
    return true;
}

void CMainFrame::ReloadLanguage()
{
    COptions::RefreshVirginCleanupTitles();
    DrawTextCache::Get().ClearCache();

    // Reload the menu resource so original IDS_* placeholders can be re-localized.
    if (auto menu = CMenu::LoadResource(IDR_MAINFRAME))
    {
        const HMENU oldMenu = ::GetMenu(m_hWnd);
        Localization::UpdateMenu(menu);
        ::SetMenu(m_hWnd, menu.Handle());
        menu.Detach();
        if (oldMenu != nullptr) ::DestroyMenu(oldMenu);
        ApplyMenuFont(m_hWnd);
        ::DrawMenuBar(m_hWnd);
    }

    m_watcherFilter.SendNativeMessage(EM_SETCUEBANNER, true, Localization::Lookup(IDS_WATCHER_FILTER).c_str());
    RebuildToolBar();
    m_fileTabbedView->UpdateLocalization();

    auto* model = CWinDirStatModel::Get();
    if (const auto* root = model->GetRootItem())
        for (auto* spaceRoot : root->GetSpaceItems()) spaceRoot->UpdateSpaceItems();
    model->NotifyPanes(MODEL_CHANGE_LANGUAGE);
    SetBaseTitle(GetFullBaseTitle());
    if (model->IsScanRunning()) UpdateProgress();
    else model->SetScanTitlePrefix(wds::strEmpty);
    UpdatePaneText();
    RedrawWindow(RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE | RDW_ALLCHILDREN);
}

void CMainFrame::UpdateLayout()
{
    // The bars can be visible in the layout before the frame itself is shown.
    const CRect client = GetClientRect();
    int top = client.top;
    int bottom = client.bottom;
    bool showOverflow = false;
    if (m_wndToolBar.GetStyle() & WS_VISIBLE)
    {
        const int height = m_wndToolBar.PreferredHeight();
        showOverflow = client.Width() < m_wndToolBar.GetVisibleWidth();
        const int overflowWidth = showOverflow ? std::min<int>(client.Width(), m_wndToolBarOverflow.GetVisibleWidth()) : 0;
        const int barWidth = std::max(0, client.Width() - overflowWidth);
        m_wndToolBar.SetWindowPos(nullptr, client.left, top, barWidth, height, SWP_NOZORDER | SWP_NOACTIVATE);
        if (showOverflow && m_wndToolBarOverflow.Handle())
            m_wndToolBarOverflow.SetWindowPos(nullptr, client.left + barWidth, top, overflowWidth, height,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        top += height;
    }
    if (!showOverflow && m_wndToolBarOverflow.Handle()) m_wndToolBarOverflow.ShowWindow(SW_HIDE);
    if (m_wndStatusBar.GetStyle() & WS_VISIBLE)
    {
        const int height = m_wndStatusBar.PreferredHeight();
        bottom -= height;
        m_wndStatusBar.SetWindowPos(nullptr, client.left, bottom, client.Width(), height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (m_splitter.Handle())
        m_splitter.SetWindowPos(nullptr, client.left, top, client.Width(), std::max(0, bottom - top),
            SWP_NOZORDER | SWP_NOACTIVATE);
}

void CMainFrame::ExpandFileTabbedView()
{
    // Expand the file pane through its actual splitter ancestors.
    CWnd* pane = GetFileTabbedView();
    for (CWnd* parent = pane->GetParent<CWnd>(); parent != nullptr && parent->IsSplitterWindow();
        pane = parent, parent = pane->GetParent<CWnd>())
    {
        static_cast<CSplitterWnd*>(parent)->SetSplitterPos(
            pane->GetDlgCtrlID() == CSplitterWnd::PaneId(0) ? 1.0 : 0.0);
    }
}

void CMainFrame::RestoreSplitterPositions()
{
    const auto& layout = CLayoutPopup::CurrentLayout();
    m_splitter.RestoreSplitterPos(layout.ratio);
    m_subSplitter.RestoreSplitterPos(layout.subRatio);
}

void CMainFrame::ApplyPaneVisibility(const bool restoreDuringScan)
{
    if (!restoreDuringScan && CWinDirStatModel::Get()->IsScanRunning())
    {
        ExpandFileTabbedView();
        return;
    }

    RestoreSplitterPositions();
    const bool showFileTypes = GetExtensionView()->IsShowTypes();
    const bool showVisualization = IsVisualizationShown();
    if (!showFileTypes && !showVisualization)
    {
        ExpandFileTabbedView();
        return;
    }

    // Collapse hidden panes in their owning splitter.
    const auto collapse = [](const CWinDirStatPane* pane)
    {
        pane->GetParent<CSplitterWnd>()->SetSplitterPos(
            pane->GetDlgCtrlID() == CSplitterWnd::PaneId(0) ? 0.0 : 1.0);
    };
    if (!showFileTypes) collapse(GetExtensionView());
    if (!showVisualization) collapse(GetVisualizationPane());
}

void CMainFrame::RestoreVisualizationPane(const bool force)
{
    if (force) ShowVisualization(true);
    if (!IsVisualizationShown()) return;

    ApplyPaneVisibility();
    GetActiveVisualization()->RedrawWindow();
}

void CMainFrame::ShowVisualization(const bool show) const
{
    m_visualizationPane->ShowVisualization(show);
    COptions::ShowVisualization = show;
}

bool CMainFrame::IsVisualizationShown() const
{
    return m_visualizationPane->IsVisualizationShown();
}

CWinDirStatPane* CMainFrame::GetVisualizationPane() const
{
    return m_visualizationPane.get();
}

CWinDirStatPane* CMainFrame::GetActiveVisualization() const
{
    return m_visualizationPane->GetActiveView();
}

LRESULT CMainFrame::OnEnterSizeMove(WPARAM, LPARAM) const
{
    GetVisualizationPane()->SuspendRecalculationDrawing(true);
    return 0;
}

LRESULT CMainFrame::OnExitSizeMove(WPARAM, LPARAM) const
{
    GetVisualizationPane()->SuspendRecalculationDrawing(false);
    return 0;
}

void CMainFrame::OnTimer(const UINT_PTR nIDEvent)
{
    // Exit early if shutting down
    if (nIDEvent != ID_WDS_CONTROL || m_shuttingDown) return;
    if (m_fontChangePending && ::IsWindowEnabled(m_hWnd)) OnFontSizeChanged(0, 0);

    if (m_cleanupQuery.valid() && WaitForSingleObject(m_cleanupThread.native_handle(), 0) == WAIT_OBJECT_0)
    {
        m_cleanupThread.join();
        try
        {
            const auto result = m_cleanupQuery.get();
            m_recycleBinItems = result[0];
            m_recycleBinBytes = result[1];
            m_shadowCopyCount = result[2];
            m_shadowCopyBytes = result[3];
            const auto [menu, position] = LocateNamedMenu(GetMenu(), Localization::Lookup(IDS_MENU_CLEANUP), false);
            if (menu != nullptr) UpdateCleanupMenu(menu, false);
        }
        catch (...) { VTRACE(L"Cleanup information query failed."); }
    }

    // Calculate UI updates that do not need to be processed frequently
    static unsigned int updateCounter = 0;
    const bool doInfrequentUpdate = updateCounter++ % 15 == 0;
    if (doInfrequentUpdate && !IsIconic())
    {
        // Refresh status bar panes (selection/hover text, size, and memory usage)
        UpdatePaneText();
    }

    // UI updates that do need to be processed frequently
    auto* model = CWinDirStatModel::Get();
    if (!model->IsRootDone() && !IsScanSuspended())
    {
        // Update the visual progress at the bottom of the screen
        UpdateProgress();

        // Repaint progress independently of the less frequent row sort.
        if (doInfrequentUpdate) CFileTreeControl::Get()->SortItems();
        else CFileTreeControl::Get()->Invalidate(false);

        // Conditionally sort duplicates
        if (COptions::ScanForDuplicates && doInfrequentUpdate && GetFileTabbedView()->IsActive(FileTab::Duplicates))
        {
            CFileDupeControl::Get()->SortItems();
        }

        // Conditionally sort largest files
        if (doInfrequentUpdate && GetFileTabbedView()->IsActive(FileTab::Largest))
        {
            CFileTopControl::Get()->SortItems();
        }
    }

    if (doInfrequentUpdate && COptions::VerboseScanProgress &&
        IsWindow(m_progressToolTip.Handle()) && m_progressToolTip.IsWindowVisible())
    {
        m_progressToolTip.SendNativeMessage(TTM_UPDATE);
    }

    // Refresh once after the scan exits, even if no input arrives.
    if (m_toolBarRefreshPending && !model->IsScanRunning())
    {
        m_toolBarRefreshPending = false;
        UpdateToolBarCommands();
    }
    model->RunPendingHeapCleanup();

    CallDefaultHandler();
}

LRESULT CMainFrame::OnCallbackRequest(WPARAM, const LPARAM lParam)
{
    const auto & callback = *static_cast<std::function<void()>*>(std::bit_cast<LPVOID>(lParam));
    callback();
    return 0;
}

void CMainFrame::OnAppearanceChanged()
{
    const bool dark = DarkMode::IsDarkModeActive();
    if (m_progress.Handle() == nullptr) return;
    SetWindowTheme(m_progress.Handle(), dark ? L"" : nullptr, dark ? L"" : nullptr);
    m_progress.SetBkColor(dark ? DarkMode::Color(DarkMode::ColorRole::Frame) : CLR_DEFAULT);
}

bool CMainFrame::OnEraseBkgnd(CDC* dc)
{
    dc->FillSolidRect(GetClientRect(), DarkMode::Color(DarkMode::IsDarkModeActive() ?
        DarkMode::ColorRole::Window : DarkMode::ColorRole::Control));
    return true;
}
