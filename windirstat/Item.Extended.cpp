// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "Item.h"
#include "FinderBasic.h"
#include "FinderNtfs.h"
#include "FinderWsl.h"
#include "HashCache.h"
#include "FileDupeControl.h"
#include "FileSearchControl.h"
#include "FileTopControl.h"

static constexpr bool StartsWithNoCase(const std::wstring_view value, const std::wstring_view prefix) noexcept
{
    if (value.size() < prefix.size()) return false;
    for (const auto [v, p] : std::views::zip(value, prefix))
    {
        if (AsciiLower(v) != AsciiLower(p)) return false;
    }
    return true;
}

static constexpr bool IsDriveAdministrativeSharePath(std::wstring_view path) noexcept
{
    while (path.ends_with(L'\\')) path.remove_suffix(1);

    constexpr std::wstring_view longUncPrefix = LR"(\\?\UNC\)";
    if (StartsWithNoCase(path, longUncPrefix)) path.remove_prefix(longUncPrefix.size());
    else if (path.starts_with(L"\\\\")) path.remove_prefix(2);
    else return false;

    const size_t separator = path.find(L'\\');
    if (separator == 0 || separator == std::wstring_view::npos || path.size() != separator + 3) return false;

    const wchar_t drive = path[separator + 1];
    return (drive >= L'A' && drive <= L'Z' || drive >= L'a' && drive <= L'z') && path.back() == L'$';
}

static void CloseBCryptAlgHandle(const BCRYPT_ALG_HANDLE h) noexcept { BCryptCloseAlgorithmProvider(h, 0); }
static void FreeXxHashState(XXH3_state_t* state) noexcept { XXH3_freeState(state); }

static void DrawStyledBar(CDC* pdc, CRect rc, const double primaryFraction, const COLORREF baseColor,
    const std::wstring_view text, const UINT align = DT_CENTER, const double innerFraction = -1.0)
{
    if (rc.Width() <= 0 || rc.Height() <= 0) return;

    // Linearly interpolate each channel between two colors
    const auto blendColor = [](const COLORREF from, const COLORREF to, const double amount) {
        const auto ch = [amount](const BYTE a, const BYTE b) {
            return static_cast<BYTE>(std::lround(a + (b - a) * std::clamp(amount, 0.0, 1.0)));
        };
        return RGB(ch(GetRValue(from), GetRValue(to)), ch(GetGValue(from), GetGValue(to)), ch(GetBValue(from), GetBValue(to)));
    };
    const bool dark = DarkMode::IsDarkModeActive();
    // Blend toward white in dark mode, toward black in light mode
    const auto blendDark = [&](const COLORREF c, const double d, const double l) {
        return dark ? blendColor(c, RGB(255, 255, 255), d) : blendColor(c, RGB(0, 0, 0), l);
    };

    const bool hasInner = innerFraction >= 0.0;
    const COLORREF neutralBack = dark ? RGB(40, 40, 40) : RGB(225, 225, 225);
    const COLORREF trackFill   = blendDark(neutralBack, 0.10, 0.06);
    const COLORREF trackBorder = blendDark(trackFill,   0.18, 0.18);
    // Dual-layer bars mute the outer layer behind the inner bar; single-layer bars use baseColor directly
    const COLORREF primaryFill = hasInner ? blendColor(trackFill, baseColor, dark ? 0.68 : 0.48) : baseColor;
    const COLORREF primaryGlow = blendColor(primaryFill, RGB(255, 255, 255), dark ? 0.18 : 0.30);

    const auto drawRoundRect = [&](const CRect& r, const COLORREF fill, const COLORREF border) {
        pdc->SetDCBrushColor(fill);
        pdc->SetDCPenColor(border);
        StockObjectSelection sb(pdc, DC_BRUSH);
        StockObjectSelection sp(pdc, DC_PEN);
        pdc->RoundRect(r, CPoint(3, 3));
    };

    // Draw the track background and border
    drawRoundRect(rc, trackFill, trackBorder);
    rc.Deflate(1, 1);
    if (rc.Width() <= 0 || rc.Height() <= 0) return;

    // Maps a [0,1] fraction to an x-coordinate within rc
    const auto fractionX = [&rc](const double f) {
        return rc.left + static_cast<int>(std::lround(rc.Width() * std::clamp(f, 0.0, 1.0)));
    };

    std::array<std::pair<CRect, COLORREF>, 2> layers{};
    size_t layerCount = 0;

    // Draw the primary bar with a top highlight and right-edge divider
    const int primaryRight = fractionX(primaryFraction);
    if (primaryRight > rc.left)
    {
        CRect rcPrimary = rc;
        rcPrimary.right = primaryRight;
        drawRoundRect(rcPrimary, primaryFill, primaryFill);
        if (rcPrimary.Height() >= 3 && rcPrimary.Width() >= 2)
            pdc->FillSolidRect(rcPrimary.left + 1, rcPrimary.top, rcPrimary.Width() - 2, 1, primaryGlow);
        if (primaryRight < rc.right)
            pdc->FillSolidRect(primaryRight, rc.top, 1, rc.Height(), trackBorder);
        layers[layerCount++] = { rcPrimary, primaryFill };
    }

    // Optional inner bar inset vertically within the primary bar (used for absolute proportion)
    if (hasInner)
    {
        const COLORREF innerFill = blendDark(baseColor, 0.12, 0.10);
        const COLORREF innerGlow = blendColor(innerFill, RGB(255, 255, 255), dark ? 0.16 : 0.26);
        const COLORREF innerEdge = blendColor(innerFill, RGB(0, 0, 0), dark ? 0.18 : 0.12);

        CRect rcInner = rc;
        rcInner.right = fractionX(std::min(primaryFraction, innerFraction));
        rcInner.Deflate(0, 2);
        if (rcInner.right > rcInner.left && rcInner.Height() > 0)
        {
            drawRoundRect(rcInner, innerFill, innerFill);
            if (rcInner.Height() >= 3 && rcInner.Width() >= 2)
                pdc->FillSolidRect(rcInner.left + 1, rcInner.top, rcInner.Width() - 2, 1, innerGlow);
            if (rcInner.Height() >= 2)
                pdc->FillSolidRect(rcInner.right - 1, rcInner.top + 1, 1, rcInner.Height() - 2, innerEdge);
            layers[layerCount++] = { rcInner, innerFill };
        }
    }

    DrawProgressOverlayText(pdc->Handle(), rc, std::span(layers.data(), layerCount), text, trackFill, nullptr, align);
}

// -----------------------------------------------------------------------------
// CTreeListItem Interface
// -----------------------------------------------------------------------------

bool CItem::DrawSubItem(const int subitem, CDC* pdc, CRect rc, const UINT state, int* width, int* focusLeft)
{
    if (subitem == COL_NAME)
    {
        const auto* info = !IsLeaf() ? GetFolderInfo()->m_volumeInfo.get() : nullptr;
        if (info == nullptr || info->snapshot.totalBytes == 0)
        {
            return CTreeListItem::DrawSubItem(subitem, pdc, rc, state, width, focusLeft);
        }

        auto* viewState = GetViewState();
        if (viewState == nullptr || viewState->control == nullptr) return false;
        const auto* list = viewState->control;

        CRect rcNode = rc;
        CRect rcPlusMinus;
        list->DrawNode(pdc, rcNode, rcPlusMinus, this, width);

        const CSize sizeImage(list->GetIconSize(), list->GetIconSize());
        if (width == nullptr)
        {
            if (const auto icon = GetIcon(); icon != nullptr)
            {
                const CPoint pt(rcNode.right, rc.top + rc.Height() / 2 - sizeImage.cy / 2);
                GetIconHandler()->DrawIcon(pdc, icon, pt, sizeImage);
            }
        }

        const int barLeft = rcNode.right + sizeImage.cx + 3;
        const std::wstring text = GetText(COL_NAME);
        const GdiObjectSelection selectFont(pdc, list->GetFont());

        const auto measureTextWidth = [&](const std::wstring_view str) {
            CRect measured;
            pdc->DrawTextW(str.data(), static_cast<int>(str.size()), &measured,
                DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
            return measured.Width();
        };

        int maxTextWidth = measureTextWidth(text);
        for (const auto* drive : GetDriveItems())
        {
            if (drive != this && !drive->IsLeaf() &&
                drive->GetFolderInfo()->m_volumeInfo && drive->GetFolderInfo()->m_volumeInfo->snapshot.totalBytes > 0)
            {
                maxTextWidth = std::max<int>(maxTextWidth, measureTextWidth(drive->GetText(COL_NAME)));
            }
        }

        // Pad for border + overlay text insets, then snap up to a DPI-scaled multiple of 10
        const int step = std::max<int>(1, list->ScaleForDpi(10));
        const int rawWidth = maxTextWidth + list->ScaleForDpi(12) + 2;
        const int barWidth = ((rawWidth + step - 1) / step) * step;

        if (width != nullptr)
        {
            if (focusLeft != nullptr) *focusLeft = barLeft - 1;
            *width = (barLeft - rc.left) + barWidth + 2;
            return true;
        }

        const int barRight = std::max<int>(barLeft, std::min<int>(barLeft + barWidth, rc.right - 2));
        CRect rcBar(barLeft, rc.top + 2, barRight, rc.bottom - 2);
        if ((state & ODS_SELECTED) != 0)
        {
            CRect selection(barLeft, rc.top + 2, list->IsFullRowSelection() ? rc.right : rcBar.right, rc.bottom - 2);
            pdc->FillSolidRect(selection, list->GetHighlightColor());
        }

        if (rcBar.Width() > 0 && rcBar.Height() > 0)
        {
            const auto& snap = info->snapshot;
            const ULONGLONG freeBytes = std::min(snap.freeBytes, snap.totalBytes);
            const ULONGLONG usedBytes = snap.totalBytes - freeBytes;
            const double usedFraction = std::clamp(
                static_cast<double>(usedBytes) / static_cast<double>(snap.totalBytes), 0.0, 1.0);
            const double freePercent = 100.0 * static_cast<double>(snap.freeBytes) / static_cast<double>(snap.totalBytes);
            // Show <Unknown> as the muted outer remainder when enabled and non-zero
            double knownFraction = -1.0;
            if (COptions::ShowUnknown)
            {
                if (const CItem* unknown = FindChildByType(IT_UNKNOWN); unknown != nullptr && unknown->GetSizePhysical() > 0)
                {
                    const ULONGLONG unknownBytes = std::min(unknown->GetSizePhysical(), usedBytes);
                    knownFraction = static_cast<double>(usedBytes - unknownBytes) / static_cast<double>(snap.totalBytes);
                }
            }
            // Blue normally (matching progress bar), red when free space drops below 10% (matching Windows Explorer)
            const COLORREF barColor = freePercent < 10.0 ? RGB(218, 38, 38) : DarkMode::SystemColor(COLOR_HIGHLIGHT);
            DrawStyledBar(pdc, rcBar, usedFraction, barColor, text, DT_LEFT, knownFraction);
        }

        CRect rcFocus = rcBar;
        rcFocus.Inflate(1, 1);
        if (focusLeft != nullptr) *focusLeft = rcFocus.left;

        if ((state & ODS_FOCUS) != 0 && list->HasFocus() && !list->IsFullRowSelection())
        {
            DarkMode::DrawFocusRect(pdc, rcFocus);
        }

        DrawAdditionalState(pdc, rcFocus);

        SetPlusMinusRect(rcPlusMinus - rc.TopLeft());
        SetTitleRect(CRect(rcNode.right, rcFocus.top, rcFocus.right, rcFocus.bottom) - rc.TopLeft());
        return true;
    }

    if (subitem != COL_SIZE_PROPORTION)
    {
        return false;
    }

    const bool showReadJobs = MustShowReadJobs();

    if (showReadJobs && !COptions::PacmanAnimation)
    {
        return false;
    }

    if (showReadJobs && IsDone())
    {
        return false;
    }

    const int indentWidth = GetIndent() * ScaleForDpi(COptions::SizeProportionIndent);

    if (width != nullptr)
    {
        *width = GetSizeProportionWidth() + indentWidth;
        return true;
    }

    DrawSelection(CFileTreeControl::Get(), pdc, rc, state);

    if (showReadJobs)
    {
        constexpr SIZE sizeDeflatePacman = { 1, 2 };
        rc.Deflate(sizeDeflatePacman);
        DrawPacman(pdc, rc);
    }
    else
    {
        rc.Deflate(2, 2);
        rc.left += indentWidth;
        const double subtreeFraction = GetFraction();
        const double absoluteFraction = GetAbsoluteFraction();
        const std::wstring text = FormatDouble((COptions::UseAbsolutePercentages ? absoluteFraction : subtreeFraction) * 100.0) + L"%";
        DrawStyledBar(pdc, rc, subtreeFraction, GetPercentageColor(), text, DT_CENTER, absoluteFraction);
    }
    return true;
}

std::wstring CItem::GetText(const int subitem) const
{
    switch (subitem)
    {
    case COL_SIZE_PHYSICAL:
        if (!HasSizePhysical()) return {};
        if (IsTypeOrFlag(ITF_HARDLINK))
        {
            const CItem* indexItem = FindHardlinksIndexItem();
            const size_t links = indexItem ? indexItem->GetChildren().size() : 0;
            return links > 1
                ? std::format(L"⧉\u2009{}\t{}", links, FormatBytes(GetSizePhysicalRaw()))
                : L"⧉\t" + FormatBytes(GetSizePhysicalRaw());
        }
        if (IsTypeOrFlag(IT_HLINKS_FILE))
        {
            return L"⫘\t" + FormatBytes(GetSizePhysical());
        }
        return FormatBytes(GetSizePhysical());

    case COL_SIZE_LOGICAL:
    {
        const size_t dupes = IsTypeOrFlag(ITF_DUPLICATE) && CFileDupeControl::Get()
            ? CFileDupeControl::Get()->GetDuplicateCount(this) : 0;
        return dupes > 1
            ? std::format(L"⧈\u2009{}\t{}", dupes, FormatBytes(GetSizeLogical()))
            : FormatBytes(GetSizeLogical());
    }

    case COL_NAME:
        if (IsTypeOrFlag(ITF_SCANERROR))
            return GetName(true) + L" (" + Localization::Lookup(IDS_SCAN_INCOMPLETE) + L")";
        if (IsTypeOrFlag(ITF_REMOTE) && GetNameView().empty())
            return Localization::Lookup(IsTypeOrFlag(IT_FILE) ? IDS_S3_FOLDER_OBJECT : IDS_S3_EMPTY_PREFIX);
        return IsTypeOrFlag(IT_HLINKS_FILE) ? GetLinkedItem()->GetPath() : GetName(true);

    case COL_OWNER:
        if (IsTypeOrFlag(IT_FILE, IT_DIRECTORY))
        {
            return GetOwner();
        }
        break;

    case COL_SIZE_PROPORTION:
        if (!IsDone() && GetReadJobs() > 0)
        {
            return (GetReadJobs() == 1)  ?
                Localization::Lookup(IDS_ONEREADJOB) :
                Localization::Format(IDS_sREADJOBS, FormatCount(GetReadJobs()));
        }
        break;

    case COL_SCAN_DURATION:
        if (const auto* info = GetFolderInfo(); info != nullptr && info->m_tstart != 0)
        {
            return FormatMilliseconds(GetTicksWorked() * 1000);
        }
        break;

    case COL_ITEMS:
        if (!IsTypeOrFlag(IT_FILE, IT_FREESPACE, IT_UNKNOWN, IT_HLINKS, IT_HLINKS_SET, IT_HLINKS_IDX))
        {
            return FormatCount(GetItemsCount());
        }
        break;

    case COL_FILES:
        if (!IsTypeOrFlag(IT_FILE, IT_FREESPACE, IT_UNKNOWN, IT_HLINKS, IT_HLINKS_SET, IT_HLINKS_IDX))
        {
            return FormatCount(GetFilesCount());
        }
        break;

    case COL_FOLDERS:
        if (!IsTypeOrFlag(IT_FILE, IT_FREESPACE, IT_UNKNOWN, IT_HLINKS, IT_HLINKS_SET, IT_HLINKS_IDX))
        {
            return FormatCount(GetFoldersCount());
        }
        break;

    case COL_LAST_CHANGE:
        if (!IsTypeOrFlag(IT_FREESPACE, IT_UNKNOWN, IT_HLINKS, IT_HLINKS_SET, IT_HLINKS_IDX))
        {
            return FormatFileTime(GetLastChange());
        }
        break;

    case COL_ATTRIBUTES:
        if (!IsTypeOrFlag(IT_FREESPACE, IT_UNKNOWN, IT_MYCOMPUTER, IT_HLINKS, IT_HLINKS_SET, IT_HLINKS_IDX,
            IT_HLINKS_FILE, IT_FILES_NODE))
        {
            return FormatAttributes(GetAttributes());
        }
        break;

    default: assert(false);
    }

    return {};
}

COLORREF CItem::GetItemTextColor() const
{
    const DWORD attr = GetAttributes();

    // Unknown attributes have every bit set, including the compressed and encrypted flags.
    if (attr == INVALID_FILE_ATTRIBUTES) return CTreeListItem::GetItemTextColor();
    if (attr & FILE_ATTRIBUTE_COMPRESSED) return CDirStatApp::Get()->AltColor();
    if (attr & FILE_ATTRIBUTE_ENCRYPTED) return CDirStatApp::Get()->AltEncryptionColor();
    return CTreeListItem::GetItemTextColor();
}

int CItem::Compare(const CWdsListItem* baseOther, const int subitem) const
{
    // Rows of one folder are siblings, except that grouping lists its files under a <Files> node
    const auto* other = static_cast<const CItem*>(baseOther);
    if (GetParent() != other->GetParent() || (CTreeListControl::s_regroupedRows &&
        IsTypeOrFlag(IT_FILE) != other->IsTypeOrFlag(IT_FILE))) return CTreeListItem::Compare(baseOther, subitem);
    return other == this ? 0 : CompareSibling(other, subitem);
}

static int GetItemGroupRank(const CItem* item) noexcept
{
    if (COptions::GroupDriveStatsFirst && item->IsTypeOrFlag(IT_FREESPACE, IT_UNKNOWN, IT_HLINKS))
        return 0;
    if (COptions::GroupFoldersBeforeFiles)
        return item->IsTypeOrFlag(IT_FILE, IT_FILES_NODE) ? 2 : 1;
    return 1;
}

int CItem::CompareSibling(const CTreeListItem* tlib, const int subitem) const
{
    const auto* other = reinterpret_cast<const CItem*>(tlib);

    if ((COptions::GroupDriveStatsFirst || COptions::GroupFoldersBeforeFiles) && GetItemType() != other->GetItemType())
    {
        if (const int diff = usignum(GetItemGroupRank(this), GetItemGroupRank(other)); diff != 0)
        {
            return 2 * diff;
        }
    }

    switch (subitem)
    {
    case COL_NAME:
    {
        if (GetItemType() != other->GetItemType())
        {
            return usignum(GetItemType(), other->GetItemType());
        }
        if (IsTypeOrFlag(IT_HLINKS_FILE))
        {
            const std::wstring path = GetLinkedItem()->GetPath();
            const std::wstring otherPath = other->GetLinkedItem()->GetPath();
            return signum(_wcsicmp(path.c_str(), otherPath.c_str()));
        }
        if (IsTypeOrFlag(ITF_REMOTE) && other->IsTypeOrFlag(ITF_REMOTE))
            return signum(GetNameView().compare(other->GetNameView()));
        if (IsTypeOrFlag(IT_UNKNOWN))
            return signum(_wcsicmp(GetNameView().data(), other->GetNameView().data()));

        return CompareLocalName(other);
    }

    case COL_SIZE_PROPORTION:
    {
        if (MustShowReadJobs() && !COptions::PacmanAnimation)
        {
            return usignum(GetReadJobs(), other->GetReadJobs());
        }

        // Pacman hides the read-job count, so keep the column's normal size ordering.
        return usignum(TmiGetSize(), other->TmiGetSize());
    }

    case COL_SCAN_DURATION:
    {
        return usignum(GetTicksWorked(), other->GetTicksWorked());
    }

    case COL_SIZE_PHYSICAL:
    {
        return usignum(GetSizePhysical(), other->GetSizePhysical());
    }

    case COL_SIZE_LOGICAL:
    {
        return usignum(GetSizeLogical(), other->GetSizeLogical());
    }

    case COL_ITEMS:
    {
        return usignum(GetItemsCount(), other->GetItemsCount());
    }

    case COL_FILES:
    {
        return usignum(GetFilesCount(), other->GetFilesCount());
    }

    case COL_FOLDERS:
    {
        return usignum(GetFoldersCount(), other->GetFoldersCount());
    }

    case COL_LAST_CHANGE:
    {
        return usignum(GetLastChange(), other->GetLastChange());
    }

    case COL_ATTRIBUTES:
    {
        return signum(GetSortAttributes() - other->GetSortAttributes());
    }

    case COL_OWNER:
    {
        return signum(_wcsicmp(GetOwner().c_str(), other->GetOwner().c_str()));
    }

    default:
    {
        return 0;
    }
    }
}

HICON CItem::GetIcon()
{
    auto* viewState = GetViewState();
    assert(viewState != nullptr);
    if (viewState == nullptr) return nullptr;

    // Keep scan state separate from the cached icon so refreshes can restore it.
    if (IsTypeOrFlag(ITF_SCANERROR)) return GetIconHandler()->GetScanErrorImage();

    // Return cached icon if available
    if (viewState->icon != nullptr) return viewState->icon;

    if (IsTypeOrFlag(IT_MYCOMPUTER))
    {
        viewState->icon = GetIconHandler()->GetMyComputerImage();
        return viewState->icon;
    }
    if (IsTypeOrFlag(IT_FILES_NODE))
    {
        viewState->icon = GetIconHandler()->GetFilesImage();
        return viewState->icon;
    }
    if (IsTypeOrFlag(IT_FREESPACE))    {
        viewState->icon = GetIconHandler()->GetFreeSpaceImage();
        return viewState->icon;
    }
    if (IsTypeOrFlag(IT_UNKNOWN))    {
        viewState->icon = GetIndex() == SPACE_RESERVED ? GetIconHandler()->GetReservedImage() :
            GetIndex() == SPACE_DIRECTORY_INDEXES ? GetIconHandler()->GetDirectoryIndexesImage() :
            GetIconHandler()->GetUnknownImage();
        return viewState->icon;
    }

    // Hardlink snapshot rows must not enqueue callbacks that can outlive the snapshot.
    if (IsTypeOrFlag(IT_HLINKS, IT_HLINKS_SET, IT_HLINKS_IDX, IT_HLINKS_FILE))    {
        viewState->icon = GetIconHandler()->GetHardlinksImage();
        return viewState->icon;
    }
    if (IsTypeOrFlag(ITRP_MOUNT))    {
        viewState->icon = GetIconHandler()->GetMountPointImage();
        return viewState->icon;
    }
    if (IsTypeOrFlag(ITRP_SYMLINK))    {
        viewState->icon = GetIconHandler()->GetSymbolicLinkImage();
        return viewState->icon;
    }
    if (IsTypeOrFlag(ITRP_JUNCTION))    {
        constexpr DWORD mask = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
        const bool osFile = (GetAttributes() & mask) == mask;
        viewState->icon = osFile ? GetIconHandler()->GetJunctionProtectedImage() : GetIconHandler()->GetJunctionImage();
        return viewState->icon;
    }

    // Supply synthetic filesystem paths for remote file-type icons.
    const CItem* refItem = GetLinkedItem();
    const bool remote = !refItem->SupportsFilesystemApis();
    const bool fileLike = refItem->IsFileLike();
    const DWORD attributes = remote ?
        (refItem->IsTypeOrFlag(IT_DIRECTORY) && !fileLike ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL) :
        (fileLike ? (refItem->GetAttributes() & ~FILE_ATTRIBUTE_DIRECTORY) : refItem->GetAttributes());
    GetIconHandler()->DoAsyncShellInfoLookup(std::make_tuple(this,
        viewState->control, refItem->GetIconPath(), attributes, &viewState->icon, nullptr));

    return viewState->icon;
}

void CItem::DrawAdditionalState(CDC* pdc, const CRect& rcLabel) const
{
    if (!IsRootItem() && this == CWinDirStatModel::Get()->GetZoomItem())
    {
        CRect rc = rcLabel;
        rc.Inflate(1, 0);
        rc.bottom++;

        StockObjectSelection sobrush(pdc, NULL_BRUSH);
        const CPen pen(PS_SOLID, 2, CWinDirStatModel::Get()->GetZoomColor());
        GdiObjectSelection sopen(pdc, &pen);

        pdc->Rectangle(rc);
    }
}

CItem* CItem::GetLinkedItem() noexcept
{
    // A <Files> node has no item of its own; selecting it selects the files it lists
    if (IsTypeOrFlag(IT_FILES_NODE)) return nullptr;
    return const_cast<CItem*>(std::as_const(*this).GetLinkedItem());
}

const CItem* CItem::GetLinkedItem() const noexcept
{
    return IsTypeOrFlag(IT_HLINKS_FILE) ?
        reinterpret_cast<const CItem*>(static_cast<std::uintptr_t>(m_index)) : this;
}

CTreeListItem* CItem::GetRegroupedParent() const noexcept
{
    // The file tree lists files under their folder's <Files> node
    if (const auto* tree = IsTypeOrFlag(IT_FILE) ? CFileTreeControl::Get() : nullptr; tree != nullptr)
        if (CItem* node = tree->GetFilesNode(GetParent()); node != nullptr) return node;
    return CTreeListItem::GetParent();
}

// Totals a <Files> node's files, where the totals already include the first counted files
void CItem::UpdateNodeTotals(const size_t counted) noexcept
{
    ULONGLONG physical = 0, logical = 0;
    FILETIME lastChange{};
    if (counted > 0) { physical = m_sizePhysical; logical = m_sizeLogical; lastChange = GetLastChange(); }
    for (const CItem* file : std::span(GetChildren()).subspan(counted))
    {
        physical += file->GetSizePhysical();
        logical += file->GetSizeLogical();
        lastChange = std::max(lastChange, file->GetLastChange());
    }
    m_sizePhysical = physical;
    m_sizeLogical = logical;
    SetLastChange(lastChange);
    GetFolderInfo()->m_files = static_cast<ULONG>(GetChildren().size());
}

// -----------------------------------------------------------------------------
// CTreeMap Interface
// -----------------------------------------------------------------------------

bool CItem::TmiIsLeaf() const noexcept
{
    return IsLeaf() || IsTypeOrFlag(IT_HLINKS_IDX) ||
        (IsTypeOrFlag(ITF_HARDLINK) && COptions::ProcessHardlinks && !COptions::TreeMapUseLogical);
}

int CItem::TmiGetChildCount() const noexcept
{
    if (TmiIsLeaf()) return 0;
    return static_cast<int>(GetFolderInfo()->m_children.size());
}

[[msvc::forceinline]] ULONGLONG CItem::TmiGetSize() const noexcept
{
    return COptions::TreeMapUseLogical ? GetSizeLogical() : GetSizePhysical();
}

// -----------------------------------------------------------------------------
// Drive / Volume Specific
// -----------------------------------------------------------------------------

bool CItem::SupportsSpaceItems() const noexcept
{
    return IsTypeOrFlag(IT_DRIVE, ITRP_MOUNT) ||
        (IsScanRoot() && IsTypeOrFlag(IT_DIRECTORY) && IsDriveAdministrativeSharePath(GetNameView()));
}

std::vector<CItem*> CItem::GetDriveItems() const
{
    // Gets all items of type IT_DRIVE
    std::vector<CItem*> drives;

    // Walk up to find the root item
    const CItem* root = this;
    while (root->GetParent() != nullptr)
    {
        root = root->GetParent();
    }

    if (root == nullptr)
    {
        return drives;
    }

    if (root->IsTypeOrFlag(IT_MYCOMPUTER))
    {
        // Ignore non-drive roots such as MTP devices
        for (const auto& child : root->GetChildren())
        {
            if (child->IsTypeOrFlag(IT_DRIVE)) drives.push_back(child);
        }
    }
    else if (root->IsTypeOrFlag(IT_DRIVE))
    {
        drives.push_back(const_cast<CItem*>(root));
    }

    return drives;
}

std::vector<CItem*> CItem::GetSpaceItems() const
{
    std::vector<CItem*> items;
    const CItem* root = this;
    while (root->GetParent() != nullptr) root = root->GetParent();

    if (root->IsTypeOrFlag(IT_MYCOMPUTER))
    {
        for (const auto child : root->GetChildren())
            if (child->SupportsSpaceItems()) items.push_back(child);
    }
    else if (root->SupportsSpaceItems()) items.push_back(const_cast<CItem*>(root));
    return items;
}

ULONGLONG CItem::GetProgressRange() const
{
    if (IsTypeOrFlag(IT_MYCOMPUTER))
    {
        return GetProgressRangeMyComputer();
    }
    if (IsTypeOrFlag(IT_DRIVE))
    {
        return GetProgressRangeDrive();
    }
    if (IsTypeOrFlag(IT_FILE, IT_DIRECTORY))
    {
        return 0;
    }

    assert(false);
    return 0;
}

ULONGLONG CItem::GetProgressPos() const
{
    if (IsTypeOrFlag(IT_MYCOMPUTER))
    {
        ULONGLONG pos = 0;
        for (const auto& child : GetChildren())
        {
            pos += child->GetProgressPos();
        }
        return pos;
    }
    if (IsTypeOrFlag(IT_DRIVE))
    {
        ULONGLONG pos = GetSizePhysical();
        const CItem* fs = FindChildByType(IT_FREESPACE);
        pos -= (fs != nullptr) ? fs->GetSizePhysical() : 0;
        return pos;
    }

    return 0;
}

CItem* CItem::FindRecyclerItem() const
{
    constexpr std::wstring_view names[] = { L"$RECYCLE.BIN", L"RECYCLER", L"RECYCLED" };
    const auto same = [](const std::wstring_view name, const std::wstring_view bin)
    {
        return name.size() == bin.size() && StartsWithNoCase(name, bin);
    };
    CItem* root = GetEnumRoot();

    // A folder scan can start inside the volume's Recycle Bin.
    if (!root->IsTypeOrFlag(IT_DRIVE))
    {
        auto path = root->GetNameView();
        if (!root->SupportsFilesystemApis() || path.size() < 3 || path.substr(1, 2) != L":\\") return nullptr;
        path.remove_prefix(3);
        const auto folder = path.substr(0, path.find(L'\\'));
        return std::ranges::any_of(names, [&](const auto bin) { return same(folder, bin); }) ? root : nullptr;
    }

    // Match the recycle bin by its known folder names across Windows versions.
    for (const auto possible : names)
    {
        for (const auto& child : root->GetChildren())
        {
            if (child->IsTypeOrFlag(IT_DIRECTORY) && same(child->GetNameView(), possible)) return child;
        }
    }

    return nullptr;
}

void CItem::CreateSpaceItem(const ITEMTYPE type, const SpaceSubtype subtype)
{
    assert(SupportsSpaceItems() && (type == IT_FREESPACE || type == IT_UNKNOWN));
    if (FindChildByType(type, subtype) != nullptr) return;
    std::wstring_view label = IDS_UNKNOWN_ITEM;
    ULONGLONG size = 0;
    if (type == IT_FREESPACE)
    {
        label = IDS_FREESPACE_ITEM;
        const auto* info = GetFolderInfo()->m_volumeInfo.get();
        size = info && info->snapshot.isSnapshot ? info->snapshot.freeBytes : std::get<1>(CDirStatApp::GetFreeDiskSpace(GetPath()));
    }
    else if (subtype == SPACE_RESERVED)
    {
        const auto* info = GetFolderInfo()->m_volumeInfo.get();
        size = info ? info->snapshot.reservedBytes : 0;
        if (size == 0) return;
        label = IDS_RESERVED_ITEM;
    }
    else if (subtype == SPACE_DIRECTORY_INDEXES)
    {
        const auto* info = GetFolderInfo()->m_volumeInfo.get();
        size = info ? info->snapshot.indexAllocationBytes : 0;
        if (size == 0) return;
        label = IDS_DIRECTORY_INDEXES_ITEM;
    }
    UpwardSetUndone();
    const ITEMTYPE itemType = subtype == SPACE_DIRECTORY_INDEXES ? (type | ITF_RESERVED) : type;
    const auto child = CItem::Create(itemType, Localization::Lookup(label));
    if (subtype != SPACE_UNKNOWN) child->SetIndex(subtype);
    child->SetSizePhysical(size);
    child->SetDone();
    AddChild(child);
}

CItem* CItem::FindChildByType(const ITEMTYPE type, const SpaceSubtype subtype) const
{
    const auto& children = GetChildren();
    const auto it = std::ranges::find_if(children, [type, subtype](const CItem* child)
    {
        return child->IsTypeOrFlag(type) && (type != IT_UNKNOWN || child->GetIndex() == subtype);
    });
    return it != children.end() ? *it : nullptr;
}

void CItem::SetSpaceBytes(const SpaceSubtype subtype, const ULONGLONG bytes)
{
    auto* info = EnsureVolumeInfo();
    if (!info) return;
    if (subtype == SPACE_RESERVED) info->snapshot.reservedBytes = bytes;
    else if (subtype == SPACE_DIRECTORY_INDEXES) info->snapshot.indexAllocationBytes = bytes;
}

void CItem::SetMftResidentInfo(const ULONGLONG files, const ULONGLONG bytes)
{
    if (auto* info = EnsureVolumeInfo())
    {
        info->snapshot.residentFiles = files;
        info->snapshot.residentBytes = bytes;
    }
}

std::pair<ULONGLONG, ULONGLONG> CItem::GetMftResidentInfo() const noexcept
{
    if (!IsTypeOrFlag(IT_FILE) || !IsTypeOrFlag(ITF_RESERVED) ||
        (GetIndex() & FinderNtfsContext::NtfsRecordMask) != 0) return {};
    const CItem* parent = GetParent();
    if (parent == nullptr || !parent->SupportsSpaceItems() || parent->IsLeaf()) return {};
    const auto* info = parent->GetFolderInfo()->m_volumeInfo.get();
    return info != nullptr ? std::pair{ info->snapshot.residentFiles, info->snapshot.residentBytes } : std::pair<ULONGLONG, ULONGLONG>{};
}

CItem::VolumeSnapshot CItem::GetVolumeSnapshot() const noexcept
{
    const auto* info = !IsLeaf() ? GetFolderInfo()->m_volumeInfo.get() : nullptr;
    return info != nullptr ? info->snapshot : VolumeSnapshot{};
}

void CItem::SetVolumeSnapshot(const VolumeSnapshot& snapshot)
{
    if (auto* info = EnsureVolumeInfo()) info->snapshot = snapshot;
}

void CItem::ClearVolumeSnapshot() const noexcept
{
    if (IsTypeOrFlag(IT_MYCOMPUTER))
    {
        for (const auto* child : GetChildren())
            if (child->SupportsSpaceItems()) child->ClearVolumeSnapshot();
        return;
    }
    if (!IsLeaf() && GetFolderInfo()->m_volumeInfo)
        GetFolderInfo()->m_volumeInfo->snapshot.isSnapshot = false;
}

void CItem::UpdateSpaceItems(const bool updateUnknown)
{
    if (IsTypeOrFlag(IT_MYCOMPUTER))
    {
        for (const auto& child : GetChildren())
        {
            if (child->SupportsSpaceItems()) child->UpdateSpaceItems(updateUnknown);
        }
    }
    else if (SupportsSpaceItems())
    {
        auto* info = EnsureVolumeInfo();
        const bool snapshot = info->snapshot.isSnapshot;
        const auto [total, free] = snapshot
            ? std::tuple{ info->snapshot.totalBytes, info->snapshot.freeBytes }
            : CDirStatApp::GetFreeDiskSpace(GetPath());
        info->snapshot.totalBytes = total;
        info->snapshot.freeBytes = free;

        const std::wstring usage = Localization::Format(IDS_DRIVE_ITEM_FREEsTOTALs, FormatBytes(free), FormatBytes(total));
        const std::wstring percentage = FormatDouble(total == 0 ? 0.0 : 100.0 * free / total);

        // Recreate name based on updated free space and percentage
        if (IsTypeOrFlag(IT_DRIVE))
        {
            const std::wstring_view driveId = GetNameView().substr(0, 2);
            const std::wstring display = snapshot ? std::wstring(driveId) : FormatVolumeNameOfRootPath(GetPath());
            SetName(std::format(L"{}|{} - {} ({}%)", driveId, display, usage, percentage));
        }
        else if (IsTypeOrFlag(ITRP_MOUNT))
        {
            const std::wstring_view view{ GetNameBuffer(), m_nameLen };
            SetName(std::format(L"{0}|{0} - {1} ({2}%)", view.substr(0, view.find(L'|')), usage, percentage));
        }

        // Update freespace item if it exists
        CItem* freeSpaceItem = FindChildByType(IT_FREESPACE);
        if (freeSpaceItem != nullptr)
        {
            freeSpaceItem->UpwardSubtractSizePhysical(freeSpaceItem->GetSizePhysical());
            freeSpaceItem->UpwardAddSizePhysical(free);
        }

        // Rebaseline the unknown size against the same volume reading and scanned bytes.
        CItem* unknown = updateUnknown ? FindChildByType(IT_UNKNOWN) : nullptr;
        if (unknown != nullptr)
        {
            unknown->UpwardSubtractSizePhysical(unknown->GetSizePhysical());
            const ULONGLONG tallied = GetSizePhysical() - (freeSpaceItem ? freeSpaceItem->GetSizePhysical() : 0);
            unknown->UpwardAddSizePhysical(tallied > total - free ? 0 : total - free - tallied);
        }
    }
    else assert(false);
}

void CItem::RemoveSpaceItem(CItem* child)
{
    assert(SupportsSpaceItems() && child->GetParent() == this && child->IsTypeOrFlag(IT_FREESPACE, IT_UNKNOWN));
    UpwardSetUndone();
    UpwardSubtractSizePhysical(child->GetSizePhysical());
    RemoveChild(child);
}

bool CItem::SetMetadataVisible(const bool visible)
{
    if (!SupportsSpaceItems()) return false;

    auto& info = GetFolderInfo()->m_volumeInfo;
    std::vector<CItem*> items;
    if (!visible)
    {
        for (CItem* child : GetFolderInfo()->m_children)
        {
            if (child->IsTypeOrFlag(ITF_RESERVED)) items.push_back(child);
        }
    }
    else if (info && !info->hiddenMetadata.empty())
    {
        items.reserve(info->hiddenMetadata.size());
        for (auto& owned : info->hiddenMetadata) items.push_back(owned.release());
        info->hiddenMetadata.clear();
    }
    if (items.empty()) return false;

    if (IsTypeOrFlag(IT_DRIVE) && FindHardlinksItem() != nullptr) RemoveHardlinksItem();

    ULONGLONG physical = 0, logical = 0;
    ULONG files = 0, folders = 0;
    for (CItem* child : items)
    {
        if (visible) child->SetParent(this);
        child->ExtensionDataProcessChildren(!visible);
        physical += child->GetSizePhysical();
        logical += child->GetSizeLogical();
        if (child->IsTypeOrFlag(IT_FILE)) ++files;
        else if (!child->IsLeaf())
        {
            files += child->GetFilesCount();
            folders += 1 + child->GetFoldersCount();
        }
    }

    if (!visible)
    {
        const auto detach = [&]
        {
            // Prune derived views while parent pointers remain intact.
            if (CFileDupeControl::Get() != nullptr) CFileDupeControl::Get()->RemoveItems(items);
            if (CFileTopControl::Get() != nullptr) CFileTopControl::Get()->UpdateItems(items, false);
            if (CFileSearchControl::Get() != nullptr) CFileSearchControl::Get()->RemoveItems(items);
            if (IsVisible())
            {
                const std::unordered_set<const CTreeListItem*> rows(items.begin(), items.end());
                CFileTreeControl::Get()->OnItemsRemoved(rows);
            }
            std::erase_if(GetFolderInfo()->m_children, [](const CItem* child) { return child->IsTypeOrFlag(ITF_RESERVED); });
        };
        if (CMainFrame::Get() != nullptr) CMainFrame::Get()->InvokeInMessageThread(detach);
        else detach();

        if (!info) info = std::make_unique<CHILDINFO::VolumeInfo>();
        for (CItem* child : items)
        {
            child->SetParent(nullptr);
            info->hiddenMetadata.emplace_back(child);
        }

        UpwardSubtractSizePhysical(physical);
        UpwardSubtractSizeLogical(logical);
        UpwardSubtractCounts(files, folders);
    }
    else
    {
        UpwardAddSizePhysical(physical);
        UpwardAddSizeLogical(logical);
        UpwardAddCounts(files, folders);

        const auto attach = [&]
        {
            GetFolderInfo()->m_children.append_range(items);
            if (!IsExpanded()) return;
            const std::vector<CTreeListItem*> rows(items.begin(), items.end());
            CFileTreeControl::Get()->OnChildrenAdded(this, rows);
        };
        if (!MutateHiddenChildren(attach)) CMainFrame::Get()->InvokeInMessageThread(attach);

        if (CFileTopControl::Get() != nullptr)
        {
            for (CItem* child : items)
                ForEachExtensionFile(child, [](CItem* file) { CFileTopControl::Get()->ProcessTop(file); });
        }
    }

    UpwardSetUndone();
    return true;
}

void CItem::AdjustWslHardlinks(const bool restore, const std::vector<CItem*>& refreshed)
{
    assert(IsWslRoot());

    // Record the largest allocation that any link of each inode below a branch shows
    const auto gather = [](CItem* branch, std::unordered_map<ULONGLONG, ULONGLONG>& sizes, std::vector<CItem*>* files)
    {
        for (std::vector stack{ branch }; !stack.empty();)
        {
            CItem* item = stack.back();
            stack.pop_back();
            if (!item->IsLeaf()) stack.append_range(item->GetChildren());
            else if (item->IsTypeOrFlag(IT_FILE) && item->GetIndex() != 0)
            {
                if (files != nullptr) files->push_back(item);
                auto& size = sizes[item->GetIndex()];
                size = std::max(size, item->GetSizePhysical());
            }
        }
    };

    // Preserve every link's allocation before removing a branch that may hold the counted link.
    std::unordered_map<ULONGLONG, ULONGLONG> sizes;
    std::vector<CItem*> files;
    gather(this, sizes, &files);

    // Fresh metadata wins over surviving links, including when a refreshed file shrinks or becomes sparse.
    std::unordered_map<ULONGLONG, ULONGLONG> freshSizes;
    if (!restore) for (CItem* branch : refreshed)
        if (branch != this && branch->IsTypeOrFlag(ITF_WSL) && branch->GetEnumRoot() == this)
            gather(branch, freshSizes, nullptr);
    for (const auto& [index, size] : freshSizes) sizes[index] = size;

    // Count only links retained by filtering, once across the whole WSL tree.
    for (CItem* file : files)
    {
        const ULONGLONG size = restore ? sizes[file->GetIndex()] : std::exchange(sizes[file->GetIndex()], 0);
        const ULONGLONG current = file->GetSizePhysical();
        if (size == current) continue;
        if (size > current) file->UpwardAddSizePhysical(size - current);
        else file->UpwardSubtractSizePhysical(current - size);
        file->GetParent()->UpwardSetUndone();
    }
}

bool CItem::UpdateWslDiskItems(const std::vector<CItem*>& items, std::unordered_set<CItem*> roots,
    const bool disksShown)
{
    // A scanned folder inside a WSL tree changes its tree's tally; other scanned folders hold the disks shown
    for (std::vector stack(items); !stack.empty();)
    {
        CItem* item = stack.back();
        stack.pop_back();
        if (item->IsTypeOrFlag(ITF_WSL)) roots.insert(item->GetEnumRoot());
        else if (disksShown && !item->IsLeaf()) stack.append_range(item->GetChildren());
    }

    for (CItem* root : roots)
    {
        root->AdjustWslHardlinks(false, items);
        if (root->IsScanRoot()) continue;

        // The virtual disk keeps blocks the distribution has freed until it is compacted; a disk that cannot be
        // read here, such as one from a report saved elsewhere, keeps the size already shown.
        const auto distro = FinderWsl::FindDistroByName(FinderWsl::GetDistroName(root->GetNameView()));
        const auto separator = distro.has_value() ? distro->vhdPath.find_last_of(L'\\') : std::wstring::npos;
        FinderBasic finder(true);
        if (separator == std::wstring::npos ||
            !finder.FindFile(distro->vhdPath.substr(0, separator + 1), distro->vhdPath.substr(separator + 1)))
            continue;

        // Rebaseline without unused space; ancestor ordering and unknown space settle when the scan ends.
        root->UpwardSetUndone();
        CItem* unused = root->FindChildByType(IT_UNKNOWN);
        if (unused == nullptr)
        {
            unused = Create(IT_UNKNOWN, Localization::Lookup(IDS_WSL_UNUSED_ITEM));
            unused->SetDone();
            root->AddChild(unused);
        }
        unused->UpwardSubtractSizePhysical(unused->GetSizePhysical());

        const ULONGLONG disk = finder.GetFileSizePhysical();
        const ULONGLONG tallied = root->GetSizePhysical();
        unused->UpwardAddSizePhysical(disk > tallied ? disk - tallied : 0);
    }
    return !roots.empty();
}

void CItem::UpwardDrivePacman() const
{
    if (!COptions::PacmanAnimation)
    {
        return;
    }

    for (auto p = this; p != nullptr; p = p->GetParent())
    {
        if (p->IsTypeOrFlag(IT_FILE) || !p->IsVisible()) continue;
        if (p->GetReadJobs() == 0) p->StopPacman();
        else p->DrivePacman();
    }
}

// -----------------------------------------------------------------------------
// Hardlinks & Hashing
// -----------------------------------------------------------------------------

static constexpr ULONGLONG HARDLINK_INDEX_SETS = 20;

void CItem::CreateHardlinksItem()
{
    assert(IsTypeOrFlag(IT_DRIVE));

    const auto hardlinks = CItem::Create(IT_HLINKS, Localization::Lookup(IDS_HARDLINKS_ITEM));

    // Group hardlinks into 20 Index Set subfolders to reduce tree expansion clutter.
    for (const ULONGLONG i : std::views::iota(1ull, HARDLINK_INDEX_SETS + 1))
    {
        const auto indexSet = CItem::Create(IT_HLINKS_SET,
            std::format(L"{} ≡ 0x{:02X}", Localization::Lookup(IDS_COL_INDEX), i));
        indexSet->SetIndex(i - 1);
        indexSet->SetDone();
        hardlinks->AddChild(indexSet);
    }

    AddChild(hardlinks);
}

CItem* CItem::FindHardlinksItem() const
{
    // Folder roots have no parent drive and therefore no hardlinks container.
    const auto drive = GetParentDrive();
    return drive ? drive->FindChildByType(IT_HLINKS) : nullptr;
}

CItem* CItem::FindHardlinksIndexItem() const
{
    const ULONGLONG index = GetIndex();
    if (!IsTypeOrFlag(ITF_HARDLINK) || index == 0) return nullptr;
    const CItem* hardlinksItem = FindHardlinksItem();
    if (hardlinksItem == nullptr) return nullptr;

    const ULONGLONG bucket = index % HARDLINK_INDEX_SETS;
    const auto& sets = hardlinksItem->GetChildren();
    const auto setIt = std::ranges::find_if(sets, [bucket](const CItem* s) noexcept
        { return s->IsTypeOrFlag(IT_HLINKS_SET) && s->GetIndex() == bucket; });
    if (setIt == sets.end()) return nullptr;

    const auto& entries = (*setIt)->GetChildren();
    const auto idxIt = std::ranges::find_if(entries, [index](const CItem* f) noexcept
        { return f->IsTypeOrFlag(IT_HLINKS_IDX) && f->GetIndex() == index; });
    return idxIt != entries.end() ? *idxIt : nullptr;
}

void CItem::RemoveHardlinksItem()
{
    assert(IsTypeOrFlag(IT_DRIVE));

    if (const auto hardlinks = FindHardlinksItem(); hardlinks != nullptr)
    {
        std::unordered_map<CItem*, ULONGLONG> parentSizes;
        for (const auto* indexSet : hardlinks->GetChildren())
            for (const auto* indexFolder : indexSet->GetChildren())
                for (auto* fileRef : indexFolder->GetChildren())
                {
                    CItem* item = fileRef->GetLinkedItem();
                    if (!item->IsTypeOrFlag(ITF_HARDLINK)) continue;
                    item->SetFlag(ITF_HARDLINK, true);
                    parentSizes[item->GetParent()] += item->GetSizePhysicalRaw();
                }
        for (const auto& [parent, size] : parentSizes)
        {
            parent->UpwardAddSizePhysical(size);
            parent->UpwardSetUndone();
        }

        UpwardSetUndone();
        UpwardSubtractSizePhysical(hardlinks->GetSizePhysical());
        RemoveChild(hardlinks);
    }
}

void CItem::DoHardlinkAdjustment()
{
    if (!IsTypeOrFlag(IT_DRIVE)) return;

    // Create map for duplicate index detection
    std::unordered_map<ULONGLONG, CItem*> indexMapInitial;
    std::unordered_map<ULONGLONG, std::vector<CItem*>> indexDupes;
    indexMapInitial.reserve(GetFilesCount());

    // Look for all indexed items in the tree
    for (std::vector queue({ this }); !queue.empty();)
    {
        // Grab item from queue
        const CItem* qitem = queue.back();
        queue.pop_back();

        // Descend into child items
        if (qitem->IsLeaf()) continue;
        for (const auto& child : qitem->GetChildren())
        {
            // Add for duplicate index detection
            if (const auto index = child->GetIndex(); child->IsRealFile() && index > 0)
            {
                if (const auto [it, inserted] = indexMapInitial.try_emplace(index, child); !inserted)
                {
                    auto& existing = indexDupes[index];
                    if (existing.empty()) existing = { it->second, child };
                    else existing.emplace_back(child);
                }
            }
            // Do not descend into reparse points, WSL trees, or archive internals since indexes may be from other volumes
            else if (!child->IsLeaf() && (child->GetAttributes() & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
                !child->IsTypeOrFlag(ITF_WSL) && !child->IsOpaqueDirectory())
            {
                queue.push_back(child);
            }
        }
    }
    decltype(indexMapInitial){}.swap(indexMapInitial);

    // Get the hardlinks container and its Index Set children
    const auto hardlinksItem = FindHardlinksItem();
    if (hardlinksItem == nullptr) return;

    const auto& indexSets = hardlinksItem->GetChildren();
    std::unordered_map<CItem*, ULONGLONG> parentSizes;
    const std::wstring indexLabel = Localization::Lookup(IDS_COL_INDEX);
    auto hardlinksSize = 0ull;

    // Process hardlinks - create hierarchical structure
    for (const auto& [index, list] : indexDupes)
    {
        auto itemSize = 0ull;
        auto itemSizeMin = std::numeric_limits<ULONGLONG>::max();

        // Determine which Index Set this belongs to (modulus 20, 0-based index)
        const size_t setIndex = static_cast<size_t>(index % HARDLINK_INDEX_SETS);  // 0-19
        CItem* indexSetItem = setIndex < indexSets.size() ? indexSets[setIndex] : nullptr;

        if (indexSetItem == nullptr) continue;

        // Create "Index N" folder under the appropriate Index Set
        const auto indexFolder = CItem::Create(IT_HLINKS_IDX, std::format(L"{} 0x{:016X}", indexLabel, index));
        indexFolder->SetIndex(index);
        indexFolder->GetFolderInfo()->m_children.reserve(list.size());

        // Add file reference entries under the Index folder
        for (auto* item : list)
        {
            const ULONGLONG size = item->GetSizePhysicalRaw();
            itemSize = std::max(itemSize, size);
            itemSizeMin = std::min(itemSizeMin, size);

            // Accumulate physical size to subtract from each file's parent hierarchy after the loop
            parentSizes[item->GetParent()] += size;
            item->SetFlag(ITF_HARDLINK);

            // Store only a direct reference; the snapshot is discarded before tree mutations.
            const auto fileRef = CItem::Create(item);

            // Add to index folder without propagating size upward (addOnly=true)
            indexFolder->AddChild(fileRef, true);
        }

        // Set the physical size on the Index folder - this is what tallies upward
        indexFolder->SetSizePhysical(itemSize);
        if (itemSizeMin != itemSize) indexFolder->SortItemsBySize(false);
        indexFolder->SetFlag(ITF_DONE);

        // Mark index set as undone so it will be re-sorted
        indexSetItem->SetFlag(ITF_DONE, true);

        indexSetItem->SetSizePhysical(indexSetItem->GetSizePhysical() + itemSize);
        hardlinksSize += itemSize;
        indexSetItem->AddChild(indexFolder, true);
    }
    hardlinksItem->UpwardAddSizePhysical(hardlinksSize);
    for (const auto& [parent, size] : parentSizes)
    {
        parent->UpwardSubtractSizePhysical(size);
        parent->UpwardSetUndone();
    }

    // Now sort all the Index Sets and mark done
    for (auto* indexSet : hardlinksItem->GetChildren())
    {
        if (!indexSet->IsTypeOrFlag(IT_HLINKS_SET)) continue;

        // Sort Index folders within this Index Set by size
        indexSet->SortItemsBySize(false);
        indexSet->SetFlag(ITF_DONE);
    }

    // Sort Index Sets within Hardlinks by size and mark done
    hardlinksItem->SortItemsBySize(false);
    hardlinksItem->UpwardSetUndone();
}

std::vector<BYTE> CItem::GetFileHash(const ULONGLONG hashSizeLimit, BlockingQueue<CItem*>* queue, const uint32_t sampleCount,
    bool* const fromCache, const bool bypassCache, CProgressDlg* const progress,
    std::atomic<ULONGLONG>* const hashedBytesOut)
{
    if (fromCache != nullptr) *fromCache = false;
    const bool sampled = sampleCount > 0;
    const ULONGLONG bytesToHash = sampled ? static_cast<ULONGLONG>(sampleCount) * wds::Mi : hashSizeLimit;
    const ULONGLONG expectedBytes = std::min(bytesToHash, GetSizeLogical());
    ULONGLONG totalBytesHashed = 0;
    const auto creditRemaining = [&]
    {
        if (expectedBytes <= totalBytesHashed) return;
        const ULONGLONG delta = expectedBytes - totalBytesHashed;
        if (progress != nullptr) progress->Add(delta);
        if (hashedBytesOut != nullptr) hashedBytesOut->fetch_add(delta, std::memory_order_relaxed);
    };

    if (IsTypeOrFlag(ITF_REMOTE)) { creditRemaining(); return {}; }
    if (sampled && (sampleCount < 2 || GetSizeLogical() < wds::Mi)) { creditRemaining(); return {}; }
    if (!bypassCache)
    {
        if (auto cached = CHashCache::Lookup(this, hashSizeLimit, sampleCount); !cached.empty())
        {
            if (fromCache != nullptr) *fromCache = true;
            creditRemaining();
            return cached;
        }
    }
    const CHashCache::ScopedHashActivity hashActivity(this, hashSizeLimit, sampleCount);
    const HashAlgorithm hashAlgorithm = static_cast<HashAlgorithm>(COptions::FileHashAlgorithm.Obj());
    const auto& hashAlgorithmInfo = HashAlgorithms[hashAlgorithm];
    const bool useXxHash = hashAlgorithm == HASH_XXHASH;

    thread_local std::vector<BYTE> fileBuffer(wds::Mi);
    thread_local std::vector<BYTE> hashBuffer;
    thread_local HashAlgorithm initializedHashAlgorithm = static_cast<HashAlgorithm>(-1);
    thread_local SmartPointer hashAlgHandle(CloseBCryptAlgHandle, BCRYPT_ALG_HANDLE{});
    thread_local SmartPointer hashHandle(BCryptDestroyHash, BCRYPT_HASH_HANDLE{});
    thread_local SmartPointer<XXH3_state_t*> xxHasher(FreeXxHashState, nullptr);

    if (useXxHash)
    {
        if (!xxHasher.IsValid())
        {
            xxHasher = XXH3_createState();
            if (!xxHasher.IsValid()) return {};
        }
        XXH3_64bits_reset(xxHasher);
    }
    else
    {
        // Keep the algorithm provider open across files, including on systems with single-use hashes.
        static const DWORD hashFlags = IsWindows8OrGreater() ? BCRYPT_HASH_REUSABLE_FLAG : 0;
        if (initializedHashAlgorithm != hashAlgorithm)
        {
            hashHandle.Release();
            hashAlgHandle.Release();
            initializedHashAlgorithm = static_cast<HashAlgorithm>(-1);

            DWORD length = 0, returned = 0;
            if (BCryptOpenAlgorithmProvider(&hashAlgHandle, hashAlgorithmInfo.id, MS_PRIMITIVE_PROVIDER, 0) != 0 ||
                BCryptGetProperty(hashAlgHandle, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&length),
                    sizeof(length), &returned, 0) != 0) return {};
            hashBuffer.resize(length);
            initializedHashAlgorithm = hashAlgorithm;
        }

        // Create a fresh hash object for each digest when the provider uses single-use handles.
        if (hashFlags == 0) hashHandle.Release();
        if (!hashHandle.IsValid() && BCryptCreateHash(hashAlgHandle, &hashHandle, nullptr, 0,
            nullptr, 0, hashFlags) != 0) return {};
    }

    // Open content for reading, allowing concurrent readers, writers, and deletes.
    const bool overlappedLocal = !IsTypeOrFlag(ITF_MTP) && (sampled || hashSizeLimit > wds::Mi);
    SmartPointer hFile(CloseHandle, HANDLE{});
    CComPtr<IStream> fileStream;
    if (IsTypeOrFlag(ITF_MTP))
    {
        if (FAILED(OpenMtpStream(this, fileStream))) { creditRemaining(); return {}; }
    }
    else if ((hFile = CreateFile(GetPathLong().c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | (sampled ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN) |
        (overlappedLocal ? FILE_FLAG_OVERLAPPED : 0), nullptr)) == INVALID_HANDLE_VALUE) { creditRemaining(); return {}; }

    // Hash data one read at a time
    HRESULT iReadResult = E_FAIL;
    DWORD iHashResult = 0;
    DWORD iReadBytes = 0;

    if (overlappedLocal)
    {
        iReadResult = ReadFileOverlapped(hFile, GetSizeLogical(), bytesToHash, sampleCount, queue, totalBytesHashed,
            [&](const BYTE* data, DWORD size) -> bool
        {
            UpwardDrivePacman();
            if (progress != nullptr) progress->Add(size);
            if (hashedBytesOut != nullptr) hashedBytesOut->fetch_add(size, std::memory_order_relaxed);
            if (useXxHash) { XXH3_64bits_update(xxHasher, data, size); return true; }
            return (iHashResult = BCryptHashData(hashHandle, const_cast<BYTE*>(data), size, 0)) == 0;
        });
    }
    else while (totalBytesHashed < bytesToHash)
    {
        std::optional<ULONGLONG> offset;
        auto bytesToRead = std::min<ULONGLONG>(bytesToHash - totalBytesHashed, fileBuffer.size());
        if (sampled)
        {
            // Include the prefix and evenly spaced 1 MiB blocks ending at EOF.
            const ULONGLONG span = GetSizeLogical() - wds::Mi;
            const ULONGLONG intervals = sampleCount - 1;
            const ULONGLONG block = totalBytesHashed / wds::Mi;
            const ULONGLONG withinBlock = totalBytesHashed % wds::Mi;
            offset = span / intervals * block + span % intervals * block / intervals + withinBlock;
            bytesToRead = std::min<ULONGLONG>(bytesToRead, wds::Mi - withinBlock);
        }
        if (FAILED(iReadResult = ReadFileContent(hFile, fileStream, fileBuffer.data(),
            static_cast<DWORD>(bytesToRead), &iReadBytes, offset)) || iReadBytes == 0) break;

        UpwardDrivePacman();

        // Hash the data
        if (useXxHash) XXH3_64bits_update(xxHasher, fileBuffer.data(), iReadBytes);
        else
        {
            iHashResult = BCryptHashData(hashHandle, fileBuffer.data(), iReadBytes, 0);
            if (iHashResult != 0) break;
        }

        // Stop if we've reached the hash size limit
        totalBytesHashed += iReadBytes;
        if (progress != nullptr) progress->Add(iReadBytes);
        if (hashedBytesOut != nullptr) hashedBytesOut->fetch_add(iReadBytes, std::memory_order_relaxed);
        if (totalBytesHashed >= bytesToHash || iReadResult == S_FALSE) break;

        queue->WaitIfSuspended();
    }

    if (sampled && totalBytesHashed != bytesToHash) iReadResult = HRESULT_FROM_WIN32(ERROR_HANDLE_EOF);

    // Complete the hashing process and check on errors.
    std::vector<BYTE> result;
    if (useXxHash)
    {
        if (FAILED(iReadResult)) { creditRemaining(); return {}; }
        XXH64_canonical_t canonical;
        XXH64_canonicalFromHash(&canonical, XXH3_64bits_digest(xxHasher));
        result.assign(canonical.digest, canonical.digest + sizeof(canonical.digest));
    }
    else
    {
        // Always finish the hash even after a read failure to reset the reusable handle.
        if (const NTSTATUS iFinishResult = BCryptFinishHash(hashHandle,
            hashBuffer.data(), static_cast<ULONG>(hashBuffer.size()), 0);
            iFinishResult != 0 || FAILED(iReadResult) || iHashResult != 0)
        {
            creditRemaining();
            return {};
        }

        // Truncate the digest (up to 16 bytes) to the width needed for duplicate checks.
        const auto ReducedHashInBytes = std::min<size_t>(16, hashBuffer.size());
        result.assign(hashBuffer.begin(), hashBuffer.begin() + ReducedHashInBytes);
    }

    if (!result.empty() && !IsTypeOrFlag(ITF_MTP))
    {
        BY_HANDLE_FILE_INFORMATION afterInfo{};
        if (GetFileInformationByHandle(hFile, &afterInfo))
        {
            const ULONGLONG afterSize = (static_cast<ULONGLONG>(afterInfo.nFileSizeHigh) << 32) | afterInfo.nFileSizeLow;
            if (afterSize == GetSizeLogical() &&
                std::bit_cast<ULONGLONG>(afterInfo.ftLastWriteTime) == std::bit_cast<ULONGLONG>(GetLastChange()))
            {
                CHashCache::Store(this, hashSizeLimit, sampleCount, result);
            }
        }
    }
    creditRemaining();
    return result;
}

// -----------------------------------------------------------------------------
// Private Helpers
// -----------------------------------------------------------------------------

ULONGLONG CItem::GetProgressRangeMyComputer() const
{
    assert(IsTypeOrFlag(IT_MYCOMPUTER));

    // Sum each root's storage-specific scan range
    ULONGLONG range = 0;
    for (const auto& child : GetChildren())
    {
        range += child->GetProgressRange();
    }
    return range;
}

ULONGLONG CItem::GetProgressRangeDrive() const
{
    auto [total, free] = CDirStatApp::GetFreeDiskSpace(GetPath());

    total -= free;

    return total;
}

COLORREF CItem::GetGraphColor() const
{
    if (IsTypeOrFlag(IT_UNKNOWN))
    {
        return GetIndex() == SPACE_RESERVED ? RGB(100, 130, 165) | CTreeMap::COLORFLAG_DARKER :
            GetIndex() == SPACE_DIRECTORY_INDEXES ? RGB(90, 145, 145) | CTreeMap::COLORFLAG_DARKER :
            RGB(255, 255, 0) | CTreeMap::COLORFLAG_LIGHTER;
    }

    if (IsTypeOrFlag(ITF_PREVIEW))
    {
        return static_cast<COLORREF>(GetIndex());
    }

    if (IsTypeOrFlag(IT_FREESPACE))
    {
        return RGB(100, 100, 100) | CTreeMap::COLORFLAG_DARKER;
    }

    if (IsTypeOrFlag(IT_HLINKS, IT_HLINKS_SET, IT_HLINKS_IDX, IT_HLINKS_FILE))
    {
        return RGB(200, 150, 100) | CTreeMap::COLORFLAG_LIGHTER;
    }

    if (IsTypeOrFlag(IT_FILE))
    {
        return CWinDirStatModel::Get()->GetCushionColor(GetExtension());
    }

    return RGB(0, 0, 0);
}

bool CItem::MustShowReadJobs() const noexcept
{
    if (GetParent() != nullptr)
    {
        return !GetParent()->IsDone();
    }

    return !IsDone();
}

COLORREF CItem::GetPercentageColor() const noexcept
{
    const int i = GetIndent() % COptions::FileTreeColorCount;
    return COptions::FileTreeColors[i];
}

static int CalculateVisualWidth(const std::wstring_view text) noexcept
{
    int visualWidth = 0;
    for (const WCHAR ch : text)
    {
        visualWidth += ((ch >= 0x2E80 && ch <= 0x9FFF) ||
            (ch >= 0xAC00 && ch <= 0xD7A3) ||
            (ch >= 0xFF00 && ch <= 0xFFEF)) ? 2 : 1;
    }
    return visualWidth;
}

std::wstring CItem::GetToolTipText() const
{
    // Conditions
    const bool isDrive    = IsTypeOrFlag(IT_DRIVE);
    const bool isFile     = IsTypeOrFlag(IT_FILE);
    const bool isDirFile  = IsTypeOrFlag(IT_DIRECTORY, IT_FILE);
    const bool isPath     = IsTypeOrFlag(IT_MYCOMPUTER, IT_DRIVE, IT_DIRECTORY);
    const bool isFullPath = IsTypeOrFlag(IT_MYCOMPUTER, IT_DRIVE, IT_DIRECTORY, IT_FILE);

    enum TooltipRow : int
    {
        ROW_NAME,
        ROW_ITEMS,
        ROW_FILES,
        ROW_FOLDERS,
        ROW_PERCENTAGE,
        ROW_SIZE_PHYSICAL,
        ROW_SIZE_LOGICAL,
        ROW_ATTRIBUTES,
        ROW_LAST_CHANGE,
        ROW_OWNER
    };

    const auto& visibility = COptions::GraphViewTooltipVisibility.Obj();

    // Tooltip header with full path (or parent folder path when Name row is shown) or item name
    const bool showNameRow = isFile && COptions::IsColumnVisible(visibility, ROW_NAME);
    std::wstring output = isDirFile
        ? (showNameRow ? GetFolderPath() : GetPath())
        : GetName(isDrive);

    std::vector<std::pair<std::wstring, std::wstring>> activeRows;

    const struct { int row; bool condition; std::wstring_view labelId; int col; } rows[] =
    {
        { ROW_NAME,          isFile,     IDS_COL_NAME,          COL_NAME          },
        { ROW_ITEMS,         isPath,     IDS_COL_ITEMS,         COL_ITEMS         },
        { ROW_FILES,         isPath,     IDS_COL_FILES,         COL_FILES         },
        { ROW_FOLDERS,       isPath,     IDS_COL_FOLDERS,       COL_FOLDERS       },
        { ROW_PERCENTAGE,    true,       IDS_COL_PERCENTAGE,    COL_SIZE_PROPORTION },
        { ROW_SIZE_PHYSICAL, true,       IDS_COL_SIZE_PHYSICAL, COL_SIZE_PHYSICAL },
        { ROW_SIZE_LOGICAL,  isFullPath, IDS_COL_SIZE_LOGICAL,  COL_SIZE_LOGICAL  },
        { ROW_ATTRIBUTES,    isFullPath, IDS_COL_ATTRIBUTES,    COL_ATTRIBUTES    },
        { ROW_LAST_CHANGE,   isFullPath, IDS_COL_LAST_CHANGE,   COL_LAST_CHANGE   },
        { ROW_OWNER,         isDirFile,  IDS_COL_OWNER,         COL_OWNER         },
    };

    for (const auto& [row, condition, labelId, col] : rows)
    {
        if (!condition || !COptions::IsColumnVisible(visibility, row)) continue;
        std::wstring value = row == ROW_PERCENTAGE
            ? FormatDouble((COptions::UseAbsolutePercentages ? GetAbsoluteFraction() : GetFraction()) * 100) + L"%"
            : col == COL_NAME ? std::wstring(GetNameView())
            : col == COL_OWNER ? GetOwner(true)
            : GetText(col);
        if (!value.empty()) activeRows.emplace_back(Localization::Lookup(labelId), std::move(value));
    }

    if (const auto [files, bytes] = GetMftResidentInfo(); files > 0)
    {
        activeRows.emplace_back(Localization::Lookup(IDS_MFT_RESIDENT_FILES),
            std::format(L"{} ({})", FormatCount(files), FormatBytes(bytes)));
    }

    if (!activeRows.empty())
    {
        output.append(L"\n\n");

        // Calculate the maximum visual width of the labels to align the values in the tooltip
        int maxVisualWidth = 0;
        for (const auto& [label, value] : activeRows)
        {
            maxVisualWidth = std::max(maxVisualWidth, CalculateVisualWidth(label));
        }

        // Format the tooltip text with aligned labels and values
        for (const auto& [label, value] : activeRows)
        {
            const int paddingNeeded = maxVisualWidth - CalculateVisualWidth(label);
            output.append(std::format(L"{}{}\t{}\n", label, std::wstring(paddingNeeded, L'\u2007'), value));
        }

        // Remove the trailing newline character if present
        if (output.back() == L'\n') output.pop_back();
    }

    return output;
}
