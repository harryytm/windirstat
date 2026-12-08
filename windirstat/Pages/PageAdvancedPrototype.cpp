// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "PageAdvancedPrototype.h"
#include "FileTopControl.h"

void CPageAdvancedPrototype::InlineEdit::OnKeyDown(const UINT nChar, const UINT, const UINT)
{
    if (nChar == VK_RETURN || nChar == VK_ESCAPE)
    {
        m_owner->CommitInlineEdit(nChar == VK_RETURN);
        return;
    }
    CallDefaultHandler();
}

void CPageAdvancedPrototype::InlineEdit::OnKillFocus(WindowRef)
{
    m_owner->CommitInlineEdit(true);
    CallDefaultHandler();
}

MessageResult CPageAdvancedPrototype::SettingsList::OnNotify(const WPARAM wParam, const LPARAM lParam)
{
    const auto* header = reinterpret_cast<NMHDR*>(lParam);
    if (header != nullptr && header->code == HDN_BEGINTRACK) m_owner->CommitActiveInlineEditors();
    return CDarkHeaderListCtrl::OnNotify(wParam, lParam);
}

void CPageAdvancedPrototype::SettingsList::OnVScroll(const UINT, const UINT, WindowRef)
{
    m_owner->CommitActiveInlineEditors();
    CallDefaultHandler();
}

void CPageAdvancedPrototype::SettingsList::OnHScroll(const UINT, const UINT, WindowRef)
{
    m_owner->CommitActiveInlineEditors();
    CallDefaultHandler();
}

bool CPageAdvancedPrototype::SettingsList::OnMouseWheel(const UINT, const short, const CPoint)
{
    m_owner->CommitActiveInlineEditors();
    return static_cast<bool>(CallDefaultHandler());
}

HBRUSH CPageAdvancedPrototype::SettingsList::OnCtlColor(CDC* dc, const WindowRef, const UINT type)
{
    const HBRUSH brush = DarkMode::OnCtlColor(dc, type);
    return brush != nullptr ? brush : reinterpret_cast<HBRUSH>(CallDefaultHandler());
}

void CPageAdvancedPrototype::SettingsList::OnComboSelEndOk()
{
    m_owner->CommitInlineCombo(true);
}

void CPageAdvancedPrototype::SettingsList::OnComboCloseUp()
{
    m_owner->CommitInlineCombo(false);
}

CPageAdvancedPrototype::CPageAdvancedPrototype()
    : MessageTarget(IDD, L" Advanced Prototype ")
{
}

size_t CPageAdvancedPrototype::CategoryIndex(const SettingCategory category) noexcept
{
    for (size_t i = 0; i < OrderedCategories.size(); ++i)
        if (OrderedCategories[i] == category) return i;
    return 0;
}

std::wstring CPageAdvancedPrototype::CategoryTitle(const SettingCategory category)
{
    switch (category)
    {
    case SettingCategory::Scanning: return Localization::Lookup(IDS_PAGE_ADVANCED_TITLE);
    case SettingCategory::DirectoryExclusions: return Localization::Lookup(IDS_SCANNING_EXCLUSIONS_DIRECTORY);
    case SettingCategory::FileExclusions: return Localization::Lookup(IDS_SCANNING_EXCLUSIONS_FILE);
    case SettingCategory::Performance: return Localization::Lookup(IDS_PAGE_ADVANCED_PERFORMANCE);
    case SettingCategory::Prompts: return Localization::Lookup(IDS_PAGE_PROMPTS_TITLE);
    case SettingCategory::Expert: return L"Expert";
    default: return {};
    }
}

std::wstring CPageAdvancedPrototype::PromptConfirmationsTitle()
{
    std::wstring title = Localization::Format(IDS_PAGE_PROMPTS_OPERATION_CONFIRMATIONs, L"");
    while (!title.empty() && (title.back() == L' ' || title.back() == L':' || title.back() == L'\uFF1A'))
        title.pop_back();
    return title;
}

void CPageAdvancedPrototype::InitializePage()
{
    m_list.SubclassDlgItem(IDC_ADVPROTO_LIST, this);
    m_list.SetExtendedStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    m_list.SetRowHeight(ScaleForDpi(22));
    m_list.SetBkColor(DarkMode::SystemColor(COLOR_WINDOW));
    m_list.SetTextBkColor(DarkMode::SystemColor(COLOR_WINDOW));
    m_list.SetTextColor(DarkMode::SystemColor(COLOR_WINDOWTEXT));

    const CRect listRect = m_list.GetClientRect();
    const int valueWidth = ScaleForDpi(120);
    const int settingWidth = std::max(ScaleForDpi(180), listRect.Width() - valueWidth - GetSystemMetrics(SM_CXVSCROLL) - 2);
    m_list.InsertColumn(0, Localization::Lookup(IDS_COL_NAME), LVCFMT_LEFT, settingWidth);
    m_list.InsertColumn(1, L"Value", LVCFMT_LEFT, valueWidth);
    m_list.SetStretchColumn(1, ScaleForDpi(60));

    LOGFONTW lf{};
    if (GetObjectW(GetAppFont(Handle()), sizeof(lf), &lf) != 0)
    {
        lf.lfWeight = FW_BOLD;
        m_boldFont = CFont(lf);
    }

    GetDlgItem(IDC_ADVPROTO_FILTER).SendMessage(EM_SETCUEBANNER, TRUE, L"Filter settings...");

    auto buildChoices = [](const PersistedSetting* prop)
    {
        std::vector<std::wstring> result;
        const auto& info = prop->Binding().list;
        if (!info.choices.empty())
            for (const auto choice : info.choices) result.emplace_back(choice);
        else if (!info.choicesId.empty())
            for (const auto& choice : SplitString(Localization::Lookup(info.choicesId), L',')) result.push_back(choice);
        else if (prop == &COptions::ScanningThreads)
            for (int t = 1; t <= MAX_SCANNING_THREADS; ++t) result.push_back(std::to_wstring(t));
        return result;
    };

    m_entries.clear();
    for (PersistedSetting* prop : PersistedSetting::GetAllProperties())
    {
        const auto& info = prop->Binding().list;
        const auto intInfo = prop->GetIntInfo();
        if (info.category == SettingCategory::None || intInfo.type == SettingValueType::Other) continue;

        std::wstring label = info.isPromptConfirmation ? GetLocalizedMenuText(info.labelId, info.detail)
            : !info.labelId.empty() ? GetLocalizedMenuText(info.labelId) : prop->Entry();
        if (label.empty()) label = prop->Entry();

        wchar_t mnemonic = 0;
        size_t mnemonicPos = std::wstring::npos;
        if (!info.isPromptConfirmation && !info.labelId.empty())
        {
            const auto& raw = Localization::Lookup(info.labelId);
            for (size_t i = 0, visiblePos = 0; i < raw.size(); ++i)
            {
                if (raw[i] == L'&' && i + 1 < raw.size())
                {
                    if (raw[i + 1] == L'&') { ++i; ++visiblePos; continue; }
                    mnemonic = static_cast<wchar_t>(std::towupper(raw[i + 1]));
                    mnemonicPos = visiblePos;
                    break;
                }
                ++visiblePos;
            }
        }

        m_entries.push_back({
            .setting = prop,
            .category = info.category,
            .effect = info.effect,
            .valueType = intInfo.type,
            .label = std::move(label),
            .keyName = prop->Entry(),
            .choices = buildChoices(prop),
            .minValue = intInfo.minValue,
            .maxValue = intInfo.maxValue,
            .defaultValue = intInfo.defaultValue,
            .initialValue = intInfo.value,
            .pendingValue = intInfo.value,
            .isPromptConfirmation = info.isPromptConfirmation,
            .mnemonic = mnemonic,
            .mnemonicPos = mnemonicPos,
        });
    }

    std::ranges::sort(m_entries, [](const SettingEntry& a, const SettingEntry& b)
    {
        const size_t catA = CategoryIndex(a.category);
        const size_t catB = CategoryIndex(b.category);
        if (catA != catB) return catA < catB;
        if (const int cmp = _wcsicmp(a.label.c_str(), b.label.c_str()); cmp != 0) return cmp < 0;
        return _wcsicmp(a.keyName.c_str(), b.keyName.c_str()) < 0;
    });

    RebuildRows();
}

void CPageAdvancedPrototype::RebuildRows(PersistedSetting* preserveSelection)
{
    CommitActiveInlineEditors();

    std::optional<RowKind> prevKind;
    SettingCategory prevCategory = SettingCategory::None;
    PersistedSetting* prevSetting = preserveSelection;
    if (prevSetting != nullptr)
    {
        prevKind = RowKind::Setting;
    }
    else if (const int selected = m_list.GetFirstSelectedIndex();
        selected >= 0 && selected < static_cast<int>(m_rows.size()))
    {
        prevKind = m_rows[selected].kind;
        prevCategory = m_rows[selected].category;
        if (prevKind == RowKind::Setting) prevSetting = m_entries[m_rows[selected].entryIndex].setting;
    }

    const std::wstring filter = GetText(IDC_ADVPROTO_FILTER);
    const bool filtering = !filter.empty();
    const std::wstring promptSubTitle = PromptConfirmationsTitle();
    auto matchesFilter = [&](const SettingEntry& entry, const std::wstring& categoryTitle)
    {
        return filter.empty() ||
            StrStrIW(entry.label.c_str(), filter.c_str()) != nullptr ||
            StrStrIW(entry.keyName.c_str(), filter.c_str()) != nullptr ||
            StrStrIW(categoryTitle.c_str(), filter.c_str()) != nullptr ||
            (entry.isPromptConfirmation && !promptSubTitle.empty() &&
             StrStrIW(promptSubTitle.c_str(), filter.c_str()) != nullptr);
    };

    m_rows.clear();
    for (const SettingCategory category : OrderedCategories)
    {
        const std::wstring title = CategoryTitle(category);
        std::vector<size_t> matches;
        std::vector<size_t> promptConfirmations;
        for (size_t i = 0; i < m_entries.size(); ++i)
        {
            if (m_entries[i].category != category || !matchesFilter(m_entries[i], title)) continue;
            if (category == SettingCategory::Prompts && m_entries[i].isPromptConfirmation)
                promptConfirmations.push_back(i);
            else
                matches.push_back(i);
        }

        const size_t totalCount = matches.size() + promptConfirmations.size();
        if (totalCount == 0) continue;

        const bool expanded = filtering || m_expanded[CategoryIndex(category)];
        m_rows.push_back({ RowKind::Category, category, 0, totalCount, 0, expanded });
        if (!expanded) continue;

        for (const size_t idx : matches) m_rows.push_back({ RowKind::Setting, category, idx, 0, 1, false });
        if (promptConfirmations.empty()) continue;

        const bool subExpanded = filtering || m_promptConfirmationsExpanded;
        m_rows.push_back({ RowKind::SubGroup, category, 0, promptConfirmations.size(), 1, subExpanded });
        if (subExpanded)
            for (const size_t idx : promptConfirmations) m_rows.push_back({ RowKind::Setting, category, idx, 0, 2, false });
    }

    m_rebuilding = true;
    const ScopedRedrawPause redraw(&m_list);
    m_list.SetItemCountEx(static_cast<int>(m_rows.size()), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    int selectRow = -1;
    for (int i = 0; i < static_cast<int>(m_rows.size()); ++i)
    {
        const RowItem& row = m_rows[i];
        const bool match = prevKind.has_value() && row.kind == *prevKind &&
            (*prevKind == RowKind::Setting ? m_entries[row.entryIndex].setting == prevSetting
                                           : row.category == prevCategory);
        if (match) selectRow = i;
        m_list.SetItemState(i, match ? (LVIS_SELECTED | LVIS_FOCUSED) : 0, LVIS_SELECTED | LVIS_FOCUSED);
    }
    if (selectRow >= 0)
    {
        m_list.SetSelectionMark(selectRow);
        m_list.EnsureVisible(selectRow, false);
    }
    m_rebuilding = false;
    m_list.RedrawItems(0, std::max(0, static_cast<int>(m_rows.size()) - 1));

    UpdateStatusText();
}

void CPageAdvancedPrototype::UpdateStatusText()
{
    if (const SettingEntry* entry = GetSelectedEntry(); entry != nullptr)
    {
        std::wstring defaultLabel;
        if (entry->valueType == SettingValueType::Bool)
            defaultLabel = GetLocalizedMenuText(entry->defaultValue != 0 ? IDS_GENERIC_YES : IDS_GENERIC_NO);
        else if (!entry->choices.empty())
        {
            const int idx = entry->defaultValue - entry->setting->Binding().selectionOffset.value_or(0);
            defaultLabel = (idx >= 0 && idx < static_cast<int>(entry->choices.size()))
                ? entry->choices[idx] : std::to_wstring(entry->defaultValue);
        }

        const std::wstring text = defaultLabel.empty()
            ? std::format(L"{} [{}..{}, default: {}]", entry->keyName, entry->minValue, entry->maxValue, entry->defaultValue)
            : std::format(L"{} (default: {})", entry->keyName, defaultLabel);
        SetText(IDC_ADVPROTO_STATUS, text);
        return;
    }

    size_t visibleCount = 0;
    for (const auto& row : m_rows)
        if (row.kind == RowKind::Category) visibleCount += row.groupCount;

    const size_t modifiedCount = static_cast<size_t>(std::ranges::count_if(m_entries,
        [](const SettingEntry& e) { return e.pendingValue != e.defaultValue || e.invalidText.has_value(); }));
    SetText(IDC_ADVPROTO_STATUS, modifiedCount > 0
        ? std::format(L"{} settings ({} customized)", visibleCount, modifiedCount)
        : std::format(L"{} settings", visibleCount));
}

std::wstring CPageAdvancedPrototype::FormatValueText(const SettingEntry& entry) const
{
    if (entry.invalidText) return *entry.invalidText;
    if (entry.valueType == SettingValueType::Bool)
        return GetLocalizedMenuText(entry.pendingValue != 0 ? IDS_GENERIC_YES : IDS_GENERIC_NO);
    if (!entry.choices.empty())
    {
        const int idx = entry.pendingValue - entry.setting->Binding().selectionOffset.value_or(0);
        if (idx >= 0 && idx < static_cast<int>(entry.choices.size())) return entry.choices[idx];
    }
    return std::to_wstring(entry.pendingValue);
}

CPageAdvancedPrototype::SettingEntry* CPageAdvancedPrototype::GetSelectedEntry()
{
    const int selected = m_list.GetFirstSelectedIndex();
    if (selected < 0 || selected >= static_cast<int>(m_rows.size()) || m_rows[selected].kind != RowKind::Setting) return nullptr;
    return &m_entries[m_rows[selected].entryIndex];
}

void CPageAdvancedPrototype::SetAllCategoriesExpanded(const bool expanded)
{
    CommitActiveInlineEditors();
    if (std::ranges::all_of(m_expanded, [expanded](const bool e) { return e == expanded; }) &&
        m_promptConfirmationsExpanded == expanded) return;
    m_expanded.fill(expanded);
    m_promptConfirmationsExpanded = expanded;
    RebuildRows();
}

void CPageAdvancedPrototype::ApplyPendingValue(const int rowIndex, const size_t entryIndex, const int value)
{
    SettingEntry& entry = m_entries[entryIndex];
    if (entry.pendingValue != value || entry.invalidText.has_value())
    {
        entry.pendingValue = value;
        entry.invalidText.reset();
        entry.touched = true;
        SetModified();
    }
    if (rowIndex >= 0 && rowIndex < static_cast<int>(m_rows.size())) m_list.RedrawItems(rowIndex, rowIndex);
    UpdateStatusText();
}

void CPageAdvancedPrototype::BeginInlineEdit(const int rowIndex)
{
    if (rowIndex < 0 || rowIndex >= static_cast<int>(m_rows.size()) || m_rows[rowIndex].kind != RowKind::Setting) return;

    CommitActiveInlineEditors();
    m_list.EnsureVisible(rowIndex, false);

    CRect rc;
    if (!m_list.GetSubItemRect(rowIndex, 1, rc)) return;

    const size_t entryIndex = m_rows[rowIndex].entryIndex;
    const SettingEntry& entry = m_entries[entryIndex];
    if (entry.valueType == SettingValueType::Bool) return;

    m_editingRow = rowIndex;
    m_editingEntry = entryIndex;

    auto initControl = [&](CWnd& ctrl, const auto createFn)
    {
        if (ctrl.Handle() != nullptr) return;
        createFn();
        ctrl.SetFont(GetAppFont(Handle()));
        DarkMode::AdjustControls(ctrl.Handle());
    };

    if (!entry.choices.empty())
    {
        initControl(m_inlineCombo, [&]
        {
            m_inlineCombo.Create(WS_CHILD | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, CRect{}, &m_list, InlineComboId);
        });
        m_inlineCombo.SendNativeMessage(CB_RESETCONTENT);
        for (const auto& choice : entry.choices) m_inlineCombo.AddString(choice);
        m_inlineCombo.SetCurSel(entry.pendingValue - entry.setting->Binding().selectionOffset.value_or(0));
        m_inlineCombo.MoveWindow(CRect{ rc.left, rc.top, rc.right, rc.top + ScaleForDpi(180) });
        m_inlineCombo.ShowWindow(SW_SHOW);
        m_inlineCombo.SetFocus();
        m_inlineCombo.SendNativeMessage(CB_SHOWDROPDOWN, TRUE);
        return;
    }

    InlineEdit& edit = (entry.minValue >= 0) ? m_inlineEdit : m_inlineSignedEdit;
    const DWORD style = WS_CHILD | WS_BORDER | ES_AUTOHSCROLL | (entry.minValue >= 0 ? ES_NUMBER : 0);
    const UINT id = (entry.minValue >= 0) ? InlineEditId : InlineSignedEditId;
    initControl(edit, [&] { edit.Create(style, CRect{}, &m_list, id); });

    // Set text before Attach so switching from a larger previous value does not clamp/beep.
    edit.SetText(entry.invalidText ? *entry.invalidText : std::to_wstring(entry.pendingValue));
    if (entry.minValue >= 0)
        NumericInputLimiter::Attach(edit, static_cast<ULONGLONG>(entry.minValue), static_cast<ULONGLONG>(entry.maxValue));
    edit.MoveWindow(rc);
    edit.ShowWindow(SW_SHOW);
    edit.SetFocus();
    edit.SetSel(0, -1);
}

void CPageAdvancedPrototype::CommitInlineEdit(const bool accept)
{
    if (m_committingInline || m_editingEntry == SIZE_MAX) return;
    InlineEdit* activeEdit = (m_inlineEdit.Handle() != nullptr && m_inlineEdit.IsWindowVisible()) ? &m_inlineEdit
        : (m_inlineSignedEdit.Handle() != nullptr && m_inlineSignedEdit.IsWindowVisible()) ? &m_inlineSignedEdit : nullptr;
    if (activeEdit == nullptr) return;
    const ScopedValue<bool> guard(m_committingInline, true);

    const std::wstring text = activeEdit->GetText();
    activeEdit->ShowWindow(SW_HIDE);

    const int row = std::exchange(m_editingRow, -1);
    const size_t entryIndex = std::exchange(m_editingEntry, SIZE_MAX);
    if (!accept || entryIndex >= m_entries.size()) return;

    SettingEntry& entry = m_entries[entryIndex];
    wchar_t* end = nullptr;
    errno = 0;
    const long long parsed = text.empty() ? 0 : std::wcstoll(text.c_str(), &end, 10);
    if (!text.empty() && end != text.c_str() && *end == L'\0' && errno != ERANGE &&
        parsed >= entry.minValue && parsed <= entry.maxValue)
    {
        ApplyPendingValue(row, entryIndex, static_cast<int>(parsed));
        return;
    }

    entry.invalidText = text;
    entry.touched = true;
    SetModified();
    if (row >= 0 && row < static_cast<int>(m_rows.size())) m_list.RedrawItems(row, row);
    UpdateStatusText();
}

void CPageAdvancedPrototype::CommitInlineCombo(const bool accept)
{
    if (m_committingInline || m_editingEntry == SIZE_MAX ||
        m_inlineCombo.Handle() == nullptr || !m_inlineCombo.IsWindowVisible()) return;
    const ScopedValue<bool> guard(m_committingInline, true);

    const int sel = m_inlineCombo.GetCurSel();
    m_inlineCombo.ShowWindow(SW_HIDE);

    const int row = std::exchange(m_editingRow, -1);
    const size_t entryIndex = std::exchange(m_editingEntry, SIZE_MAX);
    if (!accept || entryIndex >= m_entries.size()) return;

    const SettingEntry& entry = m_entries[entryIndex];
    if (sel >= 0 && sel < static_cast<int>(entry.choices.size()))
        ApplyPendingValue(row, entryIndex, sel + entry.setting->Binding().selectionOffset.value_or(0));
}

void CPageAdvancedPrototype::CommitActiveInlineEditors()
{
    CommitInlineEdit(true);
    CommitInlineCombo(true);
}

void CPageAdvancedPrototype::ResetRow(const int rowIndex)
{
    if (rowIndex < 0 || rowIndex >= static_cast<int>(m_rows.size()) || m_rows[rowIndex].kind != RowKind::Setting) return;
    CommitActiveInlineEditors();
    const size_t entryIndex = m_rows[rowIndex].entryIndex;
    const SettingEntry& entry = m_entries[entryIndex];
    if (entry.pendingValue != entry.defaultValue || entry.invalidText.has_value())
        ApplyPendingValue(rowIndex, entryIndex, entry.defaultValue);
}

void CPageAdvancedPrototype::ToggleRow(const int rowIndex)
{
    if (rowIndex < 0 || rowIndex >= static_cast<int>(m_rows.size())) return;
    const RowItem& row = m_rows[rowIndex];
    if (row.kind != RowKind::Setting)
    {
        if (!GetText(IDC_ADVPROTO_FILTER).empty()) return;
        if (row.kind == RowKind::Category) m_expanded[CategoryIndex(row.category)] = !row.groupExpanded;
        else m_promptConfirmationsExpanded = !row.groupExpanded;
        RebuildRows();
        return;
    }

    if (m_entries[row.entryIndex].valueType != SettingValueType::Bool)
    {
        BeginInlineEdit(rowIndex);
        return;
    }

    CommitActiveInlineEditors();
    ApplyPendingValue(rowIndex, row.entryIndex, m_entries[row.entryIndex].pendingValue != 0 ? 0 : 1);
}

void CPageAdvancedPrototype::OnListGetDispInfo(NMHDR* header, LRESULT* result)
{
    *result = 0;
    auto* dispInfo = reinterpret_cast<NMLVDISPINFO*>(header);
    const int item = dispInfo->item.iItem;
    if ((dispInfo->item.mask & LVIF_TEXT) == 0 || item < 0 || item >= static_cast<int>(m_rows.size()) ||
        dispInfo->item.pszText == nullptr || dispInfo->item.cchTextMax <= 0) return;

    const RowItem& row = m_rows[item];
    const std::wstring prefix(static_cast<size_t>(row.indentLevel) * 4, L' ');
    std::wstring text;
    if (row.kind != RowKind::Setting)
    {
        if (dispInfo->item.iSubItem == 0)
        {
            const wchar_t arrow = row.groupExpanded ? L'\u25BC' : L'\u25B6';
            const std::wstring title = (row.kind == RowKind::Category)
                ? CategoryTitle(row.category) : PromptConfirmationsTitle();
            text = std::format(L"{}{} {} ({})", prefix, arrow, title, row.groupCount);
        }
    }
    else if (dispInfo->item.iSubItem == 0)
    {
        text = prefix + m_entries[row.entryIndex].label;
    }
    else if (m_entries[row.entryIndex].valueType != SettingValueType::Bool)
    {
        text = FormatValueText(m_entries[row.entryIndex]);
    }

    wcsncpy_s(dispInfo->item.pszText, dispInfo->item.cchTextMax, text.c_str(), _TRUNCATE);
}

void CPageAdvancedPrototype::OnListCustomDraw(NMHDR* header, LRESULT* result)
{
    *result = CDRF_DODEFAULT;
    auto* customDraw = reinterpret_cast<NMLVCUSTOMDRAW*>(header);
    if (customDraw->nmcd.dwDrawStage == CDDS_PREPAINT)
    {
        *result = CDRF_NOTIFYITEMDRAW;
        return;
    }

    const int item = static_cast<int>(customDraw->nmcd.dwItemSpec);
    if (item < 0 || item >= static_cast<int>(m_rows.size())) return;

    const RowItem& row = m_rows[item];
    const bool isGroup = row.kind != RowKind::Setting;
    const bool isBool = !isGroup && m_entries[row.entryIndex].valueType == SettingValueType::Bool;
    const bool isModified = !isGroup &&
        (m_entries[row.entryIndex].pendingValue != m_entries[row.entryIndex].defaultValue ||
         m_entries[row.entryIndex].invalidText.has_value());
    const bool showMnemonic = !isGroup && m_entries[row.entryIndex].mnemonic != 0 &&
        (SendMessage(WM_QUERYUISTATE) & UISF_HIDEACCEL) == 0;
    const bool isSelected = (m_list.GetItemState(item, LVIS_SELECTED) & LVIS_SELECTED) != 0;

    if (customDraw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT)
    {
        customDraw->nmcd.uItemState &= ~(CDIS_SELECTED | CDIS_FOCUS);
        customDraw->clrTextBk = DarkMode::SystemColor(
            isGroup ? (DarkMode::IsDarkModeActive() ? COLOR_MENUBAR : COLOR_BTNFACE) : COLOR_WINDOW);
        customDraw->clrText = DarkMode::SystemColor(COLOR_WINDOWTEXT);

        LRESULT flags = (isBool || showMnemonic) ? CDRF_NOTIFYSUBITEMDRAW : 0;
        if (isSelected) flags |= CDRF_NOTIFYPOSTPAINT;
        if ((isGroup || isModified) && m_boldFont.Handle() != nullptr)
        {
            SelectObject(customDraw->nmcd.hdc, m_boldFont.Handle());
            flags |= CDRF_NEWFONT;
        }
        if (flags != 0) *result = flags;
        return;
    }

    if (customDraw->nmcd.dwDrawStage == CDDS_ITEMPOSTPAINT)
    {
        if (isSelected)
        {
            CRect rowRect;
            if (m_list.GetItemRect(item, rowRect, LVIR_BOUNDS))
            {
                const COLORREF frameColor = DarkMode::Color(GetFocus() == m_list.Handle()
                    ? DarkMode::ColorRole::Selection : DarkMode::ColorRole::DisabledText);
                CDC::Borrow(customDraw->nmcd.hdc).Draw3dRect(rowRect, frameColor, frameColor);
            }
        }
        return;
    }

    const bool drawBool = isBool && customDraw->iSubItem == 1;
    const bool drawMnemonic = showMnemonic && customDraw->iSubItem == 0;

    if (customDraw->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM))
    {
        customDraw->nmcd.uItemState &= ~(CDIS_SELECTED | CDIS_FOCUS);
        if (drawBool || drawMnemonic) *result = CDRF_NOTIFYPOSTPAINT;
    }
    else if (customDraw->nmcd.dwDrawStage == (CDDS_ITEMPOSTPAINT | CDDS_SUBITEM))
    {
        if (!drawBool && !drawMnemonic) return;

        CRect cellRect;
        if (!m_list.GetSubItemRect(item, customDraw->iSubItem, cellRect)) return;

        if (drawBool)
        {
            const SIZE sz = GetCheckGlyphSize(m_list.Handle(), customDraw->nmcd.hdc);
            const int x = cellRect.left + ScaleForDpi(6);
            const int y = cellRect.top + (cellRect.Height() - sz.cy) / 2;
            DrawCheckGlyph(m_list.Handle(), customDraw->nmcd.hdc, CRect{ x, y, x + sz.cx, y + sz.cy },
                m_entries[row.entryIndex].pendingValue != 0 ? BST_CHECKED : BST_UNCHECKED);
            return;
        }

        const SettingEntry& entry = m_entries[row.entryIndex];
        const std::wstring prefix = std::wstring(static_cast<size_t>(row.indentLevel) * 4, L' ') +
            entry.label.substr(0, entry.mnemonicPos);
        const std::wstring ch = entry.label.substr(entry.mnemonicPos, 1);

        auto dc = CDC::Borrow(customDraw->nmcd.hdc);
        const HFONT activeFont = (isModified && m_boldFont.Handle() != nullptr)
            ? static_cast<HFONT>(m_boldFont.Handle()) : GetAppFont(Handle());
        const GdiObjectSelection selectFont(&dc, activeFont);

        TEXTMETRICW tm{};
        SIZE prefixSize{}, charSize{};
        GetTextMetricsW(customDraw->nmcd.hdc, &tm);
        GetTextExtentPoint32W(customDraw->nmcd.hdc, prefix.c_str(), static_cast<int>(prefix.size()), &prefixSize);
        GetTextExtentPoint32W(customDraw->nmcd.hdc, ch.c_str(), static_cast<int>(ch.size()), &charSize);

        const int x = cellRect.left + 2 + prefixSize.cx;
        const int maxRight = cellRect.right - 2;
        if (x < maxRight && charSize.cx > 0)
        {
            const int width = std::min(static_cast<int>(charSize.cx), maxRight - x);
            const int y = cellRect.top + (cellRect.Height() - tm.tmHeight) / 2 + tm.tmAscent + 1;
            dc.FillSolidRect(x, y, width, 1, DarkMode::SystemColor(COLOR_WINDOWTEXT));
        }
    }
}

void CPageAdvancedPrototype::OnListClick(NMHDR* header, LRESULT* result)
{
    *result = 0;
    const auto* activate = reinterpret_cast<NMITEMACTIVATE*>(header);
    if (activate->iItem < 0 || activate->iItem >= static_cast<int>(m_rows.size())) return;
    if (m_rows[activate->iItem].kind != RowKind::Setting || activate->iSubItem == 1)
        ToggleRow(activate->iItem);
}

void CPageAdvancedPrototype::OnListDoubleClick(NMHDR* header, LRESULT* result)
{
    *result = 0;
    ToggleRow(reinterpret_cast<NMITEMACTIVATE*>(header)->iItem);
}

void CPageAdvancedPrototype::OnListItemChanged(NMHDR* header, LRESULT* result)
{
    *result = 0;
    if (m_rebuilding) return;
    const auto* listView = reinterpret_cast<NMLISTVIEW*>(header);
    if ((listView->uChanged & LVIF_STATE) != 0 &&
        ((listView->uNewState ^ listView->uOldState) & LVIS_SELECTED) != 0)
    {
        UpdateStatusText();
    }
}

void CPageAdvancedPrototype::OnListKeyDown(NMHDR* header, LRESULT* result)
{
    *result = 0;
    const auto vkey = reinterpret_cast<NMLVKEYDOWN*>(header)->wVKey;
    const int selected = m_list.GetFirstSelectedIndex();
    if (selected < 0 || selected >= static_cast<int>(m_rows.size())) return;

    const RowItem& row = m_rows[selected];
    if (vkey == VK_SPACE || vkey == VK_RETURN)
        ToggleRow(selected);
    else if (vkey == VK_F2 && row.kind == RowKind::Setting && m_entries[row.entryIndex].valueType != SettingValueType::Bool)
        BeginInlineEdit(selected);
    else if (vkey == VK_DELETE && row.kind == RowKind::Setting)
        ResetRow(selected);
    else if (row.kind != RowKind::Setting && GetText(IDC_ADVPROTO_FILTER).empty() &&
        ((vkey == VK_LEFT && row.groupExpanded) || (vkey == VK_RIGHT && !row.groupExpanded)))
        ToggleRow(selected);
}

void CPageAdvancedPrototype::OnContextMenu(const WindowRef wnd, CPoint pos)
{
    if (wnd.Handle() != m_list.Handle()) return;
    CommitActiveInlineEditors();

    if (pos.x == -1 && pos.y == -1)
    {
        const int selected = m_list.GetFirstSelectedIndex();
        CRect rc;
        pos = (selected >= 0 && m_list.GetItemRect(selected, rc))
            ? m_list.ToScreen(CPoint{ rc.left + ScaleForDpi(16), rc.bottom })
            : m_list.ToScreen(CPoint{ ScaleForDpi(16), ScaleForDpi(16) });
    }
    else if (const int hit = m_list.HitTest(m_list.ToClient(pos)); hit >= 0)
    {
        m_list.SetItemState(hit, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }

    const int selected = m_list.GetFirstSelectedIndex();
    const bool canReset = selected >= 0 && selected < static_cast<int>(m_rows.size()) &&
        m_rows[selected].kind == RowKind::Setting &&
        (m_entries[m_rows[selected].entryIndex].pendingValue != m_entries[m_rows[selected].entryIndex].defaultValue ||
         m_entries[m_rows[selected].entryIndex].invalidText.has_value());
    const bool filtering = !GetText(IDC_ADVPROTO_FILTER).empty();

    constexpr UINT CmdReset = 1, CmdExpandAll = 2, CmdCollapseAll = 3;
    CMenu menu = CMenu::CreatePopup();
    menu.Append(MF_STRING | (canReset ? MF_ENABLED : MF_GRAYED), CmdReset, L"Reset");
    menu.Append(MF_SEPARATOR, 0, nullptr);
    menu.Append(MF_STRING | (!filtering ? MF_ENABLED : MF_GRAYED), CmdExpandAll, L"Expand all branches");
    menu.Append(MF_STRING | (!filtering ? MF_ENABLED : MF_GRAYED), CmdCollapseAll, L"Collapse all branches");

    switch (menu.ShowPopup(TPM_RETURNCMD | TPM_RIGHTBUTTON, pos, this))
    {
    case CmdReset: ResetRow(selected); break;
    case CmdExpandAll: SetAllCategoriesExpanded(true); break;
    case CmdCollapseAll: SetAllCategoriesExpanded(false); break;
    default: break;
    }
}

LRESULT CPageAdvancedPrototype::OnUpdateUiState(WPARAM, LPARAM)
{
    const LRESULT res = CallDefaultHandler();
    if (m_list.Handle() != nullptr) m_list.Invalidate();
    return res;
}

bool CPageAdvancedPrototype::PreprocessMessage(MSG* pMsg)
{
    if (pMsg != nullptr && pMsg->message == WM_SYSCHAR && Handle() != nullptr && IsWindowVisible())
    {
        const wchar_t ch = static_cast<wchar_t>(std::towupper(static_cast<wint_t>(pMsg->wParam)));
        const int rowCount = static_cast<int>(m_rows.size());
        const int start = (m_list.GetFirstSelectedIndex() + 1 + rowCount) % std::max(1, rowCount);

        int matchRow = -1;
        for (int offset = 0; offset < rowCount; ++offset)
        {
            const int idx = (start + offset) % rowCount;
            if (m_rows[idx].kind == RowKind::Setting && m_entries[m_rows[idx].entryIndex].mnemonic == ch)
            {
                matchRow = idx;
                break;
            }
        }

        if (matchRow < 0)
        {
            for (const auto& entry : m_entries)
            {
                if (entry.mnemonic != ch) continue;
                SetText(IDC_ADVPROTO_FILTER, L"");
                m_expanded[CategoryIndex(entry.category)] = true;
                RebuildRows(entry.setting);
                matchRow = m_list.GetFirstSelectedIndex();
                break;
            }
        }

        if (matchRow >= 0)
        {
            m_list.SetItemState(matchRow, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            m_list.SetSelectionMark(matchRow);
            m_list.EnsureVisible(matchRow, false);
            m_list.SetFocus();
            ToggleRow(matchRow);
            return true;
        }
    }
    return CSettingsPage::PreprocessMessage(pMsg);
}

std::optional<CPropertyPage::ValidationError> CPageAdvancedPrototype::PrepareSettings()
{
    CommitActiveInlineEditors();

    for (auto& entry : m_entries)
    {
        if (!entry.touched || !entry.invalidText) continue;

        int rowIndex = -1;
        for (int i = 0; i < static_cast<int>(m_rows.size()); ++i)
            if (m_rows[i].kind == RowKind::Setting && &m_entries[m_rows[i].entryIndex] == &entry) { rowIndex = i; break; }

        if (rowIndex < 0)
        {
            SetText(IDC_ADVPROTO_FILTER, L"");
            m_expanded[CategoryIndex(entry.category)] = true;
            if (entry.isPromptConfirmation) m_promptConfirmationsExpanded = true;
            RebuildRows(entry.setting);
            rowIndex = m_list.GetFirstSelectedIndex();
        }
        if (rowIndex >= 0)
        {
            m_list.SetItemState(rowIndex, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            BeginInlineEdit(rowIndex);
        }

        return ValidationError
        {
            (entry.minValue >= 0 ? m_inlineEdit : m_inlineSignedEdit).Handle(),
            std::format(L"{}\n[{}, {}]", TranslateError(ERROR_INVALID_DATA), entry.minValue, entry.maxValue),
        };
    }

    bool listStyle = false, treeMapStyle = false, reparsePoints = false, rescan = false, rescanDuplicates = false;
    bool priorityChanged = false, folderHistoryChanged = false, largeFileChanged = false, treeMapFramesChanged = false;
    int newFolderHistory = 0;

    std::vector<size_t> appliedIndices;
    for (size_t i = 0; i < m_entries.size(); ++i)
    {
        const SettingEntry& entry = m_entries[i];
        if (!entry.touched || entry.pendingValue == entry.initialValue) continue;

        appliedIndices.push_back(i);
        Stage([s = entry.setting, value = entry.pendingValue] { s->SetEditableInt(value); });

        if (entry.effect == SettingEffect::ListStyle) listStyle = true;
        else if (entry.effect == SettingEffect::TreeMapStyle) treeMapStyle = true;
        else if (entry.effect == SettingEffect::ReparsePoints) reparsePoints = true;
        else if (entry.effect == SettingEffect::Rescan) rescan = true;
        else if (entry.effect == SettingEffect::RescanDuplicates) rescanDuplicates = true;

        if (entry.setting == &COptions::ProcessPriority) priorityChanged = true;
        else if (entry.setting == &COptions::FolderHistoryCount) { folderHistoryChanged = true; newFolderHistory = entry.pendingValue; }
        else if (entry.setting == &COptions::LargeFileCount) largeFileChanged = true;
        else if (entry.setting == &COptions::TreeMapFolderFramesDrawThreshold ||
                 entry.setting == &COptions::TreeMapFolderFramesMaxDepth) treeMapFramesChanged = true;
    }

    if (folderHistoryChanged)
    {
        auto history = COptions::SelectDrivesFolder.Obj();
        history.resize(std::min(static_cast<size_t>(newFolderHistory), history.size()));
        Stage(COptions::SelectDrivesFolder, std::move(history));
    }

    if (appliedIndices.empty()) return {};

    const bool triggerRescan = rescan || (COptions::ScanForDuplicates && rescanDuplicates);
    StageEffect([this, appliedIndices = std::move(appliedIndices), listStyle, treeMapStyle,
        treeMapFramesChanged, reparsePoints, triggerRescan, priorityChanged, largeFileChanged]
    {
        if (priorityChanged) SetBackgroundPriorityMode(false);

        if (treeMapFramesChanged)
        {
            COptions::TreeMapOptions.folderFramesDrawThreshold = COptions::TreeMapFolderFramesDrawThreshold;
            COptions::TreeMapOptions.folderFramesMaxDepth = COptions::TreeMapFolderFramesMaxDepth;
            COptions::SetTreeMapOptions(COptions::TreeMapOptions, false);
        }

        if (triggerRescan)
            CWinDirStatModel::Get()->StartScan(CWinDirStatModel::Get()->GetScanPathSpec());
        else if (reparsePoints)
            CWinDirStatModel::Get()->RefreshReparsePointItems();

        if (largeFileChanged) CFileTopControl::Get()->SortItems();
        if (listStyle || largeFileChanged) CWinDirStatModel::Get()->NotifyPanes(MODEL_CHANGE_LIST_STYLE);
        if (treeMapStyle || treeMapFramesChanged) CWinDirStatModel::Get()->NotifyPanes(MODEL_CHANGE_TREEMAP_STYLE);

        if (Handle() != nullptr)
        {
            for (const size_t i : appliedIndices)
            {
                m_entries[i].initialValue = m_entries[i].pendingValue;
                m_entries[i].touched = false;
            }
            UpdateStatusText();
            if (m_list.Handle() != nullptr) m_list.Invalidate();
        }
    });

    return {};
}
