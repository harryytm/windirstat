// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"

static CMessageBoxDlg::List ToList(std::vector<std::wstring> items)
{
    CMessageBoxDlg::List list;
    list.rows.reserve(items.size());
    for (auto& item : items) list.rows.push_back({ std::move(item) });
    return list;
}

CMessageBoxDlg::CMessageBoxDlg(const std::wstring& message, const std::wstring& title, const UINT type, WindowRef pParent,
    std::vector<std::wstring> listViewItems, const std::wstring& checkBoxText, const bool checkBoxValue,
    const std::wstring& heading, const IconPainter iconPainter)
    : CMessageBoxDlg(message, title, type, pParent, ToList(std::move(listViewItems)), checkBoxText, checkBoxValue, heading, iconPainter)
{
}

CMessageBoxDlg::CMessageBoxDlg(const std::wstring& message, const std::wstring& title, const UINT type, WindowRef pParent,
    List listViewItems, const std::wstring& checkBoxText, const bool checkBoxValue,
    const std::wstring& heading, const IconPainter iconPainter)
    : MessageTarget(IDD_MESSAGEBOX, &m_windowRect, pParent)
    , m_message(message)
    , m_heading(heading)
    , m_title(title)
    , m_iconPainter(iconPainter)
    , m_checkboxText(checkBoxText)
    , m_list(std::move(listViewItems))
    , m_checkboxChecked(checkBoxValue)
    , m_elevationShield((type & MB_ELEVATIONSHIELD) != 0)
{
    static constexpr auto buttonTypes = []
    {
        std::array<ButtonContext, MB_RETRYCANCEL + 1> buttons{};
        buttons[MB_OK] = { { { 0, IDS_GENERIC_BLANK }, { 0, IDS_GENERIC_BLANK }, { IDOK, IDS_GENERIC_OK } }, 2 };
        buttons[MB_OKCANCEL] = { { { 0, IDS_GENERIC_BLANK }, { IDOK, IDS_GENERIC_OK },
            { IDCANCEL, IDS_GENERIC_CANCEL } }, 1 };
        buttons[MB_YESNO] = { { { 0, IDS_GENERIC_BLANK }, { IDYES, IDS_GENERIC_YES },
            { IDNO, IDS_GENERIC_NO } }, 1 };
        buttons[MB_YESNOCANCEL] = { { { IDYES, IDS_GENERIC_YES }, { IDNO, IDS_GENERIC_NO },
            { IDCANCEL, IDS_GENERIC_CANCEL } }, 0 };

        // Unused retry and abort actions have placeholder labels.
        buttons[MB_RETRYCANCEL] = { { { 0, IDS_GENERIC_BLANK }, { IDRETRY, IDS_GENERIC_BLANK },
            { IDCANCEL, IDS_GENERIC_CANCEL } }, 1 };
        buttons[MB_ABORTRETRYIGNORE] = { { { IDABORT, IDS_GENERIC_BLANK }, { IDRETRY, IDS_GENERIC_BLANK },
            { IDIGNORE, IDS_GENERIC_BLANK } }, 0 };
        return buttons;
    }();
    const auto buttonType = type & MB_TYPEMASK;
    assert(buttonType < buttonTypes.size());
    m_buttonContext = buttonTypes.at(buttonType);

    // Offset default focus from the first visible button for MB_DEFBUTTON flags.
    if (const size_t defButton = m_buttonContext.focus + ((type & MB_DEFMASK) >> 8);
        defButton < std::size(m_buttonContext.buttons) && m_buttonContext.buttons[defButton].id != 0)
        m_buttonContext.focus = defButton;

    // Set icon based on message box type
    switch (type & MB_ICONMASK)
    {
        case MB_ICONERROR:    m_iconName = IDI_ERROR; break;
        case MB_ICONQUESTION: m_iconName = IDI_QUESTION; break;
        case MB_ICONWARNING:  m_iconName = IDI_WARNING; break;
        default:              m_iconName = IDI_INFORMATION; break;
    }
}

WdsMessageBoxResult CMessageBoxDlg::Show(const std::wstring& message, std::vector<std::wstring> listViewItems,
    const std::wstring& checkboxText, const bool checkboxValue, const UINT type, WindowRef pParent,
    const CSize& initialSize, const std::wstring& title, const std::wstring& heading, const IconPainter iconPainter)
{
    return Show(message, ToList(std::move(listViewItems)), checkboxText, checkboxValue, type, pParent, initialSize, title, heading, iconPainter);
}

WdsMessageBoxResult CMessageBoxDlg::Show(const std::wstring& message, List listViewItems,
    const std::wstring& checkboxText, const bool checkboxValue, const UINT type, WindowRef pParent,
    const CSize& initialSize, const std::wstring& title, const std::wstring& heading, const IconPainter iconPainter)
{
    const WindowRef parent = pParent != nullptr ? pParent : WindowRef(GetMainWindow());
    CMessageBoxDlg dlg(message, title, type, parent, std::move(listViewItems), checkboxText, checkboxValue, heading, iconPainter);

    if (initialSize.cx > 0 || initialSize.cy > 0) dlg.m_initialSize = initialSize;
    return { static_cast<int>(dlg.ShowModal()), dlg.m_checkboxChecked };
}

void CMessageBoxDlg::ShiftControls(const std::initializer_list<CWnd*> controls, const int shiftAmount)
{
    for (auto* pCtrl : controls)
    {
        CRect rect = GetChildWindowRect(*pCtrl);
        rect.Offset(0, shiftAmount);
        pCtrl->MoveWindow(rect);
    }

    // Resize dialog
    CRect dialogRect(Handle());
    dialogRect.bottom += shiftAmount;
    MoveWindow(dialogRect);
}

void CMessageBoxDlg::LayoutFooter(const std::initializer_list<CWnd*> controlsToShift)
{
    // Expand checkbox width to the leftmost visible button
    if (m_checkbox.GetStyle() & WS_VISIBLE)
    {
        for (const auto& button : m_buttons)
        {
            if (!button.Handle() || !(button.GetStyle() & WS_VISIBLE)) continue;

            CRect checkBox = GetChildWindowRect(m_checkbox.Handle());
            checkBox.right = GetChildWindowRect(button.Handle()).left;
            if (checkBox.Width() > 0) m_checkbox.MoveWindow(checkBox);
            break;
        }
    }

    if (m_listView.GetStyle() & WS_VISIBLE) return;

    const CRect targetRect = GetChildWindowRect(m_listView.Handle());

    // Find the first footer control below the hidden list.
    int minYBelow = INT_MAX;
    for (const auto* control : controlsToShift)
    {
        const int top = GetChildWindowRect(control->Handle()).top;
        if (top > targetRect.top) minYBelow = std::min(minYBelow, top);
    }

    // Leave 16 logical pixels between the message area and the footer.
    const int space = minYBelow == INT_MAX ? targetRect.Height() : minYBelow - targetRect.top;
    ShiftControls(controlsToShift, -std::max(0, space - ScaleForDpi(16)));
}

static std::pair<CSize, TEXTMETRICW> MeasureText(CDC& dc, const HFONT font, const std::wstring& text,
    const int maxWidth, const UINT flags)
{
    const GdiObjectSelection selectFont(&dc, font);
    CRect rect(0, 0, maxWidth, 0);
    dc.DrawText(text, &rect, flags);
    return { rect.Size(), dc.GetTextMetrics().value_or(TEXTMETRICW{}) };
}

bool CMessageBoxDlg::OnInitDialog()
{
    CLayoutDialog::OnInitDialog();
    Localization::UpdateDialogs(*this);

    m_iconCtrl.SubclassDlgItem(IDC_MESSAGE_ICON, this);
    m_messageCtrl.SubclassDlgItem(IDC_MESSAGE_TEXT, this);
    m_checkbox.SubclassDlgItem(IDC_MESSAGE_CHECKBOX, this);
    m_listView.SubclassDlgItem(IDC_MESSAGE_LISTVIEW, this);

    // Set window title and message
    SetText(m_title);
    m_messageCtrl.SetText(m_message);

    // Control IDs follow the left-to-right order used by the layout and command handler.
    static_assert(IDC_MESSAGE_BUTTONLEFT + 1 == IDC_MESSAGE_BUTTONMIDDLE &&
        IDC_MESSAGE_BUTTONLEFT + 2 == IDC_MESSAGE_BUTTONRIGHT);
    for (auto [i, button] : std::views::enumerate(m_buttons))
    {
        const auto& [id, label] = m_buttonContext.buttons[i];
        button.SubclassDlgItem(IDC_MESSAGE_BUTTONLEFT + static_cast<UINT>(i), this);
        button.ShowWindow(id != 0 ? SW_SHOW : SW_HIDE);
        button.SetText(Localization::Lookup(label));
        if (m_elevationShield && (id == IDYES || id == IDOK)) button.SetElevationShield();
    }

    // Set display icon
    const CSize iconSize = m_iconCtrl.GetClientRect().Size();
    m_icon.Release();
    if (m_iconPainter != nullptr) m_icon = Icons::MakeIcon(std::min(iconSize.cx, iconSize.cy), m_iconPainter);
    if (!m_icon.IsValid()) LoadIconWithScaleDown(nullptr, m_iconName, iconSize.cx, iconSize.cy, &m_icon);
    m_iconCtrl.ModifyStyle(0, SS_REALSIZECONTROL);
    m_iconCtrl.SetIcon(m_icon.IsValid() ? m_icon.Get() : LoadIconW(nullptr, m_iconName));

    // Configure optional owner-data list view
    m_listView.ShowWindow(m_list.rows.empty() ? SW_HIDE : SW_SHOW);
    if (!m_list.rows.empty())
    {
        if (m_list.sort)
        {
            std::ranges::sort(m_list.rows, [](const auto& a, const auto& b)
            {
                const size_t count = std::min(a.size(), b.size());
                for (size_t i = 0; i < count; ++i)
                {
                    if (const int cmp = StrCmpLogicalW(a[i].c_str(), b[i].c_str()); cmp != 0)
                        return cmp < 0;
                }
                return a.size() < b.size();
            });
        }
        size_t columnCount = 0;
        for (const auto& row : m_list.rows) columnCount = std::max(columnCount, row.size());
        if (columnCount > 0)
        {
            m_listView.SetExtendedStyle(m_listView.GetExtendedStyle() | LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT);
            for (size_t col = 0; col < columnCount; ++col) m_listView.InsertColumn(static_cast<int>(col), L"");
            m_columnWidths.assign(columnCount, 0);
            const int padding = ScaleForDpi(18);
            for (const auto& row : m_list.rows)
            {
                for (size_t col = 0; col < row.size(); ++col)
                    m_columnWidths[col] = std::max(m_columnWidths[col], m_listView.GetStringWidth(row[col]) + padding);
            }
            m_listView.SetItemCountEx(static_cast<int>(m_list.rows.size()), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
        }
    }

    // Hide checkbox if no text set
    m_checkbox.SetText(m_checkboxText);
    SetChecked(IDC_MESSAGE_CHECKBOX, m_checkboxChecked);
    m_checkbox.ShowWindow(m_checkboxText.empty() ? SW_HIDE : SW_SHOW);

    if (!m_heading.empty())
    {
        m_headingCtrl.Create(m_heading.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            GetChildWindowRect(m_messageCtrl.Handle()), this, HeadingControlId);
        m_headingCtrl.SetWindowPos(&m_iconCtrl, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (LOGFONTW lf{}; GetObjectW(m_messageCtrl.GetFont(), static_cast<int>(sizeof(lf)), &lf) != 0)
        {
            lf.lfHeight = static_cast<LONG>(std::lround(lf.lfHeight * 1.35));
            lf.lfWeight = FW_SEMIBOLD;
            m_headingFont = CFont(lf);
            m_headingCtrl.SetFont(m_headingFont);
        }
    }

    // Apply dark mode
    DarkMode::AdjustControls(*this);
    if (DarkMode::IsDarkModeActive())
    {
        const COLORREF listBackColor = DarkMode::SystemColor(COLOR_WINDOW);
        m_listView.SetBkColor(listBackColor);
        m_listView.SetTextBkColor(listBackColor);
        m_listView.SetTextColor(DarkMode::SystemColor(COLOR_WINDOWTEXT));
    }

    // Move the footer below the message when the list has no rows.
    LayoutFooter({ &m_checkbox, &m_buttons[0], &m_buttons[1], &m_buttons[2] });

    // Measure and lay out message text
    const CRect rectMessage = GetChildWindowRect(m_messageCtrl.Handle());
    const CRect rectList = GetChildWindowRect(m_listView.Handle());
    m_listGap = rectList.top - rectMessage.bottom;
    m_minListTop = rectList.top;

    const int messageBorders = rectMessage.Width() - m_messageCtrl.GetClientRect().Width();
    CRect rectWindow(Handle());
    int initialWidthExpansion = std::max(0, ScaleForDpi(m_initialSize.cx) - rectWindow.Width());
    if (!m_heading.empty() && !m_autoWidth)
    {
        CClientDC dc(&m_messageCtrl);
        const int headingWidth = MeasureText(dc, m_headingCtrl.GetFont(), m_heading, LONG_MAX,
            DT_CALCRECT | DT_NOPREFIX | DT_EXPANDTABS).first.cx + messageBorders;
        const int maxExpansion = std::max(0, ScaleForDpi(std::max<int>(m_initialSize.cx, 640)) - rectWindow.Width());
        initialWidthExpansion = std::max(initialWidthExpansion, std::clamp(headingWidth - rectMessage.Width(), 0, maxExpansion));
    }
    const int textWidth = LayoutMessageText(rectMessage.Width() + initialWidthExpansion - messageBorders, false);
    const int deltaWidth = m_autoWidth ?
        std::max(initialWidthExpansion, textWidth + messageBorders - rectMessage.Width()) : initialWidthExpansion;

    // Fit the list height to its rows when the caller did not request a fixed height.
    if (!m_list.rows.empty() && m_initialSize.cy == 0)
    {
        const CRect listRect = GetChildWindowRect(m_listView.Handle());
        RECT itemRect{};
        const int rowHeight = m_listView.GetItemRect(0, itemRect, LVIR_BOUNDS) && itemRect.bottom > itemRect.top
            ? (itemRect.bottom - itemRect.top) : ScaleForDpi(18);
        const int visibleRows = std::clamp(static_cast<int>(m_list.rows.size()), 1, 10);
        const int borders = listRect.Height() - m_listView.GetClientRect().Height();
        const int desiredHeight = visibleRows * rowHeight + GetSystemMetrics(SM_CYHSCROLL) + borders;
        if (const int delta = desiredHeight - listRect.Height(); delta != 0)
        {
            m_listView.SetWindowPos(nullptr, 0, 0, listRect.Width(), desiredHeight, SWP_NOMOVE | SWP_NOZORDER);
            ShiftControls({ &m_checkbox, &m_buttons[0], &m_buttons[1], &m_buttons[2] }, delta);
        }
    }

    // Activate automatic layout management (snapshots current positions)
    m_layout.AddControl(IDC_MESSAGE_ICON, 0, 0, 0, 0);
    if (m_headingCtrl.Handle() != nullptr) m_layout.AddControl(HeadingControlId, 0, 0, 1, 0);
    m_layout.AddControl(IDC_MESSAGE_TEXT, 0, 0, 1, 0);
    m_layout.AddControl(IDC_MESSAGE_LISTVIEW, 0, 0, 1, 1);
    m_layout.AddControl(IDC_MESSAGE_CHECKBOX, 0, 1, 0, 0);
    for (const auto id : { IDC_MESSAGE_BUTTONLEFT, IDC_MESSAGE_BUTTONMIDDLE, IDC_MESSAGE_BUTTONRIGHT })
        m_layout.AddControl(id, 1, 1, 0, 0);
    m_layout.OnInitDialog(true);

    // Apply width and final height expansion
    rectWindow = GetWindowRect();
    const int newWidth = rectWindow.Width() + deltaWidth;
    const int newHeight = std::max(ScaleForDpi(m_initialSize.cy), rectWindow.Height());
    if (deltaWidth != 0 || newHeight != rectWindow.Height())
    {
        SetWindowPos(nullptr, 0, 0, newWidth, newHeight, SWP_NOMOVE | SWP_NOZORDER);
    }
    UpdateListViewColumnWidth();

    // Remove resizable border
    if (m_autoWidth) ModifyStyle(WS_THICKFRAME, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);

    // Center dialog
    CenterWindow();

    // Set focus to default button
    auto& focus = m_buttons[m_buttonContext.focus];
    SendMessage(DM_SETDEFID, focus.GetDlgCtrlID());
    focus.SetFocus();
    return false;
}

void CMessageBoxDlg::UpdateListViewColumnWidth()
{
    if (m_columnWidths.empty() || !m_listView.Handle()) return;

    int remaining = m_listView.GetClientRect().Width();
    const size_t last = m_columnWidths.size() - 1;
    for (size_t col = 0; col < last; ++col)
    {
        const int width = m_columnWidths[col];
        if (m_listView.GetColumnWidth(static_cast<int>(col)) != width)
            m_listView.SetColumnWidth(static_cast<int>(col), width);
        remaining -= width;
    }

    const int lastWidth = last == 0 ? remaining : std::max(m_columnWidths[last], remaining);
    if (m_listView.GetColumnWidth(static_cast<int>(last)) != lastWidth)
        m_listView.SetColumnWidth(static_cast<int>(last), lastWidth);
}

CMessageBoxDlg::TextLayout CMessageBoxDlg::MeasureMessageLayout(const int maxWidth, const bool wrap) const
{
    const CRect rectIcon = GetChildWindowRect(m_iconCtrl.Handle());
    constexpr UINT baseFlags = DT_CALCRECT | DT_NOPREFIX | DT_EXPANDTABS;
    const UINT flags = wrap ? baseFlags | DT_WORDBREAK : baseFlags;
    const int calcWidth = wrap ? maxWidth : LONG_MAX;

    CClientDC dc(&m_messageCtrl);
    const auto [msgSize, msgTm] = MeasureText(dc, m_messageCtrl.GetFont(), m_message, calcWidth, flags);
    TextLayout layout{ 0, 0, rectIcon.top, msgSize.cy, msgSize.cx };
    if (!m_heading.empty() && m_headingCtrl.Handle())
    {
        const auto [headingSize, headingTm] = MeasureText(dc, m_headingCtrl.GetFont(), m_heading, calcWidth, flags);
        // Painted vector icons sit slightly lower in their canvas than native warning icons.
        const int headingOffset = m_iconPainter != nullptr ? headingTm.tmInternalLeading / 2 : headingTm.tmInternalLeading;
        layout.headingTop = rectIcon.top - headingOffset;
        layout.headingHeight = headingSize.cy;
        layout.messageTop = layout.headingTop + headingSize.cy + ScaleForDpi(6);
        layout.textWidth = std::max<int>(layout.textWidth, headingSize.cx);
    }
    else if (msgSize.cy <= msgTm.tmHeight && msgSize.cy < rectIcon.Height())
        layout.messageTop = rectIcon.top + (rectIcon.Height() - msgSize.cy) / 2;

    return layout;
}

int CMessageBoxDlg::LayoutMessageText(const int maxWidth, const bool reflow)
{
    if (!m_messageCtrl.Handle() || maxWidth <= 0) return 0;

    const CRect rectMessage = GetChildWindowRect(m_messageCtrl.Handle());
    auto layout = MeasureMessageLayout(maxWidth, reflow || !m_autoWidth);
    if (!m_heading.empty() && m_headingCtrl.Handle())
    {
        m_headingCtrl.SetWindowPos(nullptr, rectMessage.left, layout.headingTop,
            rectMessage.Width(), layout.headingHeight, SWP_NOZORDER | (reflow ? SWP_NOACTIVATE : 0u));
    }

    if (!reflow)
    {
        m_messageCtrl.SetWindowPos(nullptr, rectMessage.left, layout.messageTop,
            rectMessage.Width(), layout.messageHeight, SWP_NOZORDER);
        if (const int extra = layout.messageTop + layout.messageHeight - rectMessage.bottom; extra > 0)
            ShiftControls({ &m_listView, &m_checkbox, &m_buttons[0], &m_buttons[1], &m_buttons[2] }, extra);
        return layout.textWidth;
    }

    if (m_listView.Handle() && (m_listView.GetStyle() & WS_VISIBLE))
    {
        const CRect listRect = GetChildWindowRect(m_listView.Handle());
        const int desiredListTop = std::max<int>(m_minListTop, layout.messageTop + layout.messageHeight + m_listGap);
        const int maxListTop = std::max<int>(m_minListTop, listRect.bottom - std::min<int>(listRect.Height(), ScaleForDpi(36)));
        const int listTop = std::min(desiredListTop, maxListTop);
        layout.messageHeight = std::min<int>(layout.messageHeight, std::max(0, listTop - m_listGap - layout.messageTop));
        if (listTop != listRect.top)
            m_listView.SetWindowPos(nullptr, listRect.left, listTop,
                listRect.Width(), listRect.bottom - listTop, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    else if (m_buttons.back().Handle())
    {
        const int maxBottom = GetChildWindowRect(m_buttons.back().Handle()).top - m_listGap - ScaleForDpi(16);
        layout.messageHeight = std::min<int>(layout.messageHeight, std::max(0, maxBottom - layout.messageTop));
    }

    m_messageCtrl.SetWindowPos(nullptr, rectMessage.left, layout.messageTop,
        rectMessage.Width(), layout.messageHeight, SWP_NOZORDER | SWP_NOACTIVATE);
    if (m_headingCtrl.Handle()) m_headingCtrl.Invalidate();
    m_messageCtrl.Invalidate();
    return layout.textWidth;
}

void CMessageBoxDlg::OnSize(const UINT nType, const int cx, const int cy)
{
    CLayoutDialog::OnSize(nType, cx, cy);
    if (!m_autoWidth && m_minListTop > 0) LayoutMessageText(m_messageCtrl.GetClientRect().Width(), true);
    UpdateListViewColumnWidth();
}

LRESULT CMessageBoxDlg::OnSizing(const WPARAM edge, const LPARAM lParam) const
{
    if (m_autoWidth || m_minListTop == 0 || !m_messageCtrl.Handle()) return false;

    auto* rect = reinterpret_cast<RECT*>(lParam);
    const CRect curWindow = GetWindowRect();
    const int msgWidth = m_messageCtrl.GetClientRect().Width() + (rect->right - rect->left - curWindow.Width());
    if (msgWidth <= 0) return false;

    const auto layout = MeasureMessageLayout(msgWidth, true);
    const int messageBottom = layout.messageTop + layout.messageHeight;
    int minHeight = 0;
    if (m_listView.Handle() && (m_listView.GetStyle() & WS_VISIBLE))
    {
        const CRect listRect = GetChildWindowRect(m_listView.Handle());
        minHeight = std::max<int>(m_minListTop, messageBottom + m_listGap)
            + std::min<int>(listRect.Height(), ScaleForDpi(36)) + curWindow.Height() - listRect.bottom;
    }
    else if (m_buttons.back().Handle())
    {
        minHeight = messageBottom + m_listGap + ScaleForDpi(16)
            + curWindow.Height() - GetChildWindowRect(m_buttons.back().Handle()).top;
    }

    minHeight = std::min<int>(minHeight, GetWorkArea(Handle()).Height());
    if (rect->bottom - rect->top >= minHeight) return false;

    if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) rect->top = rect->bottom - minHeight;
    else rect->bottom = rect->top + minHeight;
    return true;
}

void CMessageBoxDlg::OnListViewCustomDraw(NMHDR* pNMHDR, LRESULT* pResult)
{
    *pResult = CDRF_DODEFAULT;

    // Let the native list draw light-theme rows.
    if (!DarkMode::IsDarkModeActive()) return;

    if (auto* customDraw = reinterpret_cast<NMLVCUSTOMDRAW*>(pNMHDR);
        customDraw->nmcd.dwDrawStage == CDDS_PREPAINT)
    {
        *pResult = CDRF_NOTIFYITEMDRAW;
    }
    else if (customDraw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT)
    {
        customDraw->clrText = DarkMode::SystemColor(COLOR_WINDOWTEXT);
        customDraw->clrTextBk = DarkMode::SystemColor(COLOR_WINDOW);
    }
}

void CMessageBoxDlg::OnListViewGetDispInfo(NMHDR* pNMHDR, LRESULT* pResult) const
{
    *pResult = false;

    const auto& item = reinterpret_cast<const NMLVDISPINFO*>(pNMHDR)->item;
    if (!(item.mask & LVIF_TEXT) || item.iItem < 0 ||
        static_cast<size_t>(item.iItem) >= m_list.rows.size() || !item.pszText || item.cchTextMax <= 0)
    {
        return;
    }

    const auto& row = m_list.rows[item.iItem];
    if (item.iSubItem < 0 || static_cast<size_t>(item.iSubItem) >= row.size()) return;

    wcsncpy_s(item.pszText, item.cchTextMax, row[item.iSubItem].c_str(), _TRUNCATE);
}

void CMessageBoxDlg::OnListViewItemChanging(NMHDR* pNMHDR, LRESULT* pResult)
{
    const auto* listView = reinterpret_cast<NMLISTVIEW*>(pNMHDR);
    *pResult = (listView->uChanged & LVIF_STATE) != 0 &&
        ((listView->uNewState ^ listView->uOldState) & LVIS_SELECTED) != 0;
}

void CMessageBoxDlg::OnButton(const UINT controlId)
{
    m_checkboxChecked = IsChecked(IDC_MESSAGE_CHECKBOX);
    CloseModal(m_buttonContext.buttons[controlId - IDC_MESSAGE_BUTTONLEFT].id);
}

HBRUSH CMessageBoxDlg::OnCtlColor(CDC* pDC, WindowRef pWnd, const UINT nCtlColor)
{
    // Let DarkMode handle setting the colors first
    const HBRUSH brush = CLayoutDialog::OnCtlColor(pDC, pWnd, nCtlColor);

    // Match the checkbox background to the dialog face in either theme.
    if (const int nID = pWnd.GetDlgCtrlID(); nID == IDC_MESSAGE_CHECKBOX)
    {
        pDC->SetBkColor(DarkMode::SystemColor(COLOR_BTNFACE));
        pDC->SetDCBrushColor(pDC->GetBkColor());
        return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    }

    // Match icon and message text backgrounds to the light-mode top area
    else if (!DarkMode::IsDarkModeActive() && (nID == IDC_MESSAGE_ICON || nID == IDC_MESSAGE_TEXT || nID == HeadingControlId))
    {
        if (nID == HeadingControlId && !DarkMode::IsHighContrastActive()) pDC->SetTextColor(RGB(0, 51, 153));
        pDC->SetBkColor(GetSysColor(COLOR_WINDOW));
        return GetSysColorBrush(COLOR_WINDOW);
    }

    return brush;
}

bool CMessageBoxDlg::OnEraseBkgnd(CDC* pDC) const
{
    const CRect rect = GetClientRect();

    const COLORREF topColor = DarkMode::SystemColor(COLOR_WINDOW);
    const COLORREF footerColor = DarkMode::SystemColor(COLOR_BTNFACE);
    const COLORREF lineColor = DarkMode::IsDarkModeActive()
        ? DarkMode::SystemColor(COLOR_BTNHIGHLIGHT) : GetSysColor(COLOR_3DSHADOW);

    const int lineY = m_buttons.back().Handle() ?
        GetChildWindowRect(m_buttons.back().Handle()).top - ScaleForDpi(12) : rect.bottom - ScaleForDpi(46);

    // Paint the top area
    pDC->FillSolidRect(CRect(rect.left, rect.top, rect.right, lineY), topColor);

    // Paint the footer area
    pDC->FillSolidRect(CRect(rect.left, lineY, rect.right, rect.bottom), footerColor);

    // Draw the 1px separator
    const CPen pen(PS_SOLID, 1, lineColor);
    const GdiObjectSelection soPen(pDC, &pen);
    pDC->MoveTo(0, lineY);
    pDC->LineTo(rect.right, lineY);

    return true;
}

// Global wrapper functions
int ShowMessageBox(const std::wstring& message, const UINT type)
{
    if (!DarkMode::IsDarkModeActive() && (type & MB_ELEVATIONSHIELD) == 0)
        return MessageBoxW(GetDialogOwner(), message.c_str(), wds::strWinDirStat, type);

    return ShowMessageBox(nullptr, message, wds::strWinDirStat, type);
}

int ShowMessageBox(const HWND wnd, const std::wstring& message, const std::wstring& title, const UINT type)
{
    if (!DarkMode::IsDarkModeActive() && (type & MB_ELEVATIONSHIELD) == 0)
    {
        return MessageBox(wnd, message.c_str(), title.c_str(), type);
    }

    CMessageBoxDlg dlg(message, title, type, WindowRef(wnd));
    return static_cast<int>(dlg.ShowModal());
}
