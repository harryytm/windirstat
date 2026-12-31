// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "ExtensionView.h"
#include "ExtensionListControl.h"

/////////////////////////////////////////////////////////////////////////////

CExtensionView::CExtensionView()
    : m_extensionListControl(this) {}

void CExtensionView::SysColorChanged()
{
    m_extensionListControl.SysColorChanged();
}

void CExtensionView::ShowTypes(const bool show)
{
    m_showTypes = show;
    OnUpdate(nullptr, MODEL_CHANGE_NONE, nullptr);
}

void CExtensionView::SetHighlightExtension(const std::wstring & ext, const bool unregistered)
{
    CWinDirStatModel::Get()->SetHighlightExtension(ext, unregistered);
    if (m_extensionListControl.HasFocus())
    {
        NotifyOtherPanes(MODEL_CHANGE_EXTENSION_SELECTION);
    }
}

int CExtensionView::OnCreate(const LPCREATESTRUCT lpCreateStruct)
{
    if (CWinDirStatPane::OnCreate(lpCreateStruct) == -1)
    {
        return -1;
    }

    constexpr RECT rect = {0, 0, 0, 0};
    m_extensionListControl.Create(LVS_OWNERDATA | LVS_SINGLESEL | LVS_OWNERDRAWFIXED | LVS_SHOWSELALWAYS | WS_CHILD | WS_VISIBLE | LVS_REPORT, rect, this, ID_WDS_CONTROL);
    m_extensionListControl.SetExtendedStyle(m_extensionListControl.GetExtendedStyle() | LVS_EX_HEADERDRAGDROP);
    m_extensionListControl.ApplyListOptions();

    m_extensionListControl.Initialize();
    return 0;
}

static CExtensionData BuildScopedExtensionData(const CItem* scope, const CExtensionData& base)
{
    CExtensionData scoped;
    CItem::ForEachExtensionFile(scope, [&scoped](const CItem* item)
    {
        scoped[item->GetExtension()].AddFile(item->IsTypeOrFlag(IT_FILE) ? item->GetSizeLogical() : item->GetSizePhysicalRaw());
    });
    for (auto& [ext, record] : scoped)
    {
        if (const auto it = base.find(ext); it != base.end()) record.color = it->second.color;
    }
    return scoped;
}

void CExtensionView::OnUpdate(CWnd* /*sender*/, const MODEL_CHANGE change, CItem* /*item*/)
{
    switch (change)
    {
    case MODEL_CHANGE_ZOOM:
        if (!COptions::FilterFileTypesByZoom) break;
        [[fallthrough]];
    case MODEL_CHANGE_NEW_ROOT:
    case MODEL_CHANGE_NONE:
    {
        const bool hadSelection = change != MODEL_CHANGE_NEW_ROOT &&
            m_extensionListControl.GetFirstSelectedIndex() != -1;
        const std::wstring prevExt = hadSelection ? m_extensionListControl.GetSelectedExtension() : std::wstring{};

        auto* model = CWinDirStatModel::Get();
        if (IsShowTypes() && model->IsRootDone())
        {
            const CItem* scope = model->GetExtensionScopeRoot();
            m_extensionListControl.SetRootSize(scope != nullptr ? scope->GetSizeLogical() : 0);
            if (scope == nullptr || scope == model->GetRootItem())
            {
                m_extensionListControl.SetExtensionData(model->GetExtensionData());
            }
            else
            {
                const CExtensionData scoped = BuildScopedExtensionData(scope, *model->GetExtensionData());
                m_extensionListControl.SetExtensionData(&scoped);
            }

            // Refresh the header even when the new rows fit without a vertical scrollbar.
            m_extensionListControl.GetHeader().Invalidate();

            if (m_extensionListControl.HasFocus() && hadSelection)
            {
                m_extensionListControl.SelectExtension(prevExt);
                if (m_extensionListControl.GetFirstSelectedIndex() == -1) SetSelection();
            }
            else
            {
                SetSelection();
                if (m_extensionListControl.GetFirstSelectedIndex() == -1 && hadSelection)
                    m_extensionListControl.SelectExtension(prevExt);
            }
        }
        else
        {
            m_extensionListControl.SetExtensionData(nullptr);
        }

        if (m_extensionListControl.GetFirstSelectedIndex() == -1) SetHighlightExtension({});
        break;
    }

    case MODEL_CHANGE_SELECTION_REFRESH:
        if (IsShowTypes()) SetSelection();
        break;

    case MODEL_CHANGE_TREEMAP_STYLE:
        Invalidate();
        m_extensionListControl.Invalidate();
        m_extensionListControl.GetHeader().Invalidate();
        break;

    case MODEL_CHANGE_LIST_STYLE:
        m_extensionListControl.ApplyListOptions();
        break;

    case MODEL_CHANGE_LANGUAGE:
        m_extensionListControl.UpdateColumnHeaders();
        m_extensionListControl.Invalidate();
        break;
    default:
        break;
    }
}

void CExtensionView::SetSelection()
{
    // Only the first selected file determines the highlighted extension.
    for (const auto* item : CFileTreeControl::Get()->GetAllSelected<CItem>())
    {
        if (!item->IsFileLike()) continue;
        const auto ext = item->GetExtension();
        if (m_extensionListControl.GetFirstSelectedIndex() == -1 ||
            m_extensionListControl.GetSelectedExtension() != ext)
        {
            m_extensionListControl.SelectExtension(ext);
        }
        return;
    }
}

void CExtensionView::OnSize(UINT /*nType*/, const int cx, const int cy)
{
    if (IsWindow(m_extensionListControl.m_hWnd))
    {
        CRect rc(0, 0, cx, cy);
        m_extensionListControl.MoveWindow(rc);
    }
}

void CExtensionView::OnSetFocus(WindowRef /*pOldWnd*/)
{
    m_extensionListControl.SetFocus();
}
