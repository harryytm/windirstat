// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "FirstRunDlg.h"
#include "PageGeneral.h"

static bool CanWritePortableIni()
{
    const std::wstring ini = GetAppFileName(L"ini");
    const bool exists = GetFileAttributesW(ini.c_str()) != INVALID_FILE_ATTRIBUTES;
    const SmartPointer handle(CloseHandle, CreateFileW(ini.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        exists ? OPEN_EXISTING : CREATE_NEW,
        exists ? 0 : (FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE), nullptr));
    return handle != INVALID_HANDLE_VALUE;
}

static bool ApplyFontSizePreview(const int settingPercent)
{
    const int previousPercent = GetFontSizePercent();
    const int nextPercent = ResolveTextScalePercent(settingPercent);
    if (nextPercent == previousPercent) return false;

    COptions::RescaleFontDependentState(previousPercent, nextPercent);
    SetFontSizePercent(nextPercent);
    return true;
}

template<typename T>
static void ReadComboData(const CComboBox& combo, T& value)
{
    if (const int index = combo.GetCurSel(); index != CB_ERR)
        value = static_cast<T>(combo.GetItemData(index));
}

static void PopulateScaleCombo(CComboBox& combo, const int selectedPercent)
{
    const auto addEntry = [&](const int percent)
    {
        const std::wstring label = percent == 0
            ? GetLocalizedMenuText(IDS_GENERIC_USE_WINDOWS_SETTING)
            : std::format(L"{}%", percent);
        const int index = combo.AddString(label);
        combo.SetItemData(index, percent);
        if (percent == selectedPercent) combo.SetCurSel(index);
    };
    addEntry(0);
    for (const int percent : TextScalePercents)
        if (percent != 0) addEntry(percent);
}

CFirstRunDlg::CFirstRunDlg(State& state)
    : MessageTarget(IDD_FIRST_RUN)
    , m_state(state)
{
}

bool CFirstRunDlg::Show()
{
    const LANGID originalLanguage = static_cast<LANGID>(COptions::LanguageId);
    const int originalDarkMode = CPageGeneral::CurrentDarkMode();
    const int originalFontSize = COptions::FontSizePercent;
    const bool systemRegistered = CPageGeneral::IsContextMenuRegistered(HKEY_LOCAL_MACHINE);
    const bool isRegistered = systemRegistered || CPageGeneral::IsContextMenuRegistered(HKEY_CURRENT_USER);

    State state{
        .language = originalLanguage,
        .darkMode = originalDarkMode,
        .fontSizePercent = originalFontSize,
        .toolBarSizePercent = COptions::ToolBarSizePercent,
        .portableMode = CDirStatApp::InPortableMode(),
        .contextMenu = isRegistered,
        .contextMenuInitial = isRegistered,
        .systemContextMenu = systemRegistered,
        .canWriteIni = CanWritePortableIni(),
    };
    for (auto&& [dst, setting] : std::views::zip(state.checkboxValues, CheckboxBindings)) dst = *setting;

    INT_PTR result = IDCANCEL;
    do
    {
        CFirstRunDlg dlg(state);
        result = dlg.ShowModal();
    } while (result == IDRETRY);

    COptions::FirstRunCompleted = true;
    if (result != IDOK)
    {
        COptions::LanguageId = static_cast<int>(originalLanguage);
        Localization::LoadResource(originalLanguage);
        COptions::DarkMode = originalDarkMode;
        DarkMode::SetAppDarkMode();
        COptions::FontSizePercent = originalFontSize;
        ApplyFontSizePreview(originalFontSize);
        return false;
    }

    COptions::LanguageId = static_cast<int>(state.language);
    COptions::DarkMode = state.darkMode;
    COptions::FontSizePercent = state.fontSizePercent;
    COptions::ToolBarSizePercent = state.toolBarSizePercent;
    SetToolBarSizePercent(ResolveTextScalePercent(state.toolBarSizePercent));
    for (auto&& [val, setting] : std::views::zip(state.checkboxValues, CheckboxBindings)) *setting = val;
    COptions::ShowElevationPrompt = false;

    if (state.portableMode != CDirStatApp::InPortableMode())
    {
        if (const DWORD error = CDirStatApp::Get()->SetPortableMode(state.portableMode); error != ERROR_SUCCESS)
            DisplayError(TranslateError(error));
    }

    if (state.contextMenu != state.contextMenuInitial && (IsElevationActive() || !state.systemContextMenu))
        CPageGeneral::SetContextMenuRegistration(state.contextMenu);

    COptions::RefreshVirginCleanupTitles();
    PersistedSetting::WritePersistedProperties();
    return true;
}

bool CFirstRunDlg::OnInitDialog()
{
    m_combo.SubclassDlgItem(IDC_COMBO, this);
    m_darkModeCombo.SubclassDlgItem(IDC_DARK_MODE, this);
    m_fontSizeCombo.SubclassDlgItem(IDC_FONT_SIZE, this);
    m_toolBarSizeCombo.SubclassDlgItem(IDC_TOOLBAR_SIZE, this);
    Localization::UpdateDialogs(*this);
    SetText(CMainFrame::GetFullBaseTitle());

    const HICON icon = LoadIconW(GetAppInstance(), MAKEINTRESOURCEW(IDR_MAINFRAME));
    SetIcon(icon, false);
    SetIcon(icon, true);

    CPageGeneral::PopulateLanguageCombo(m_combo, m_state.language);

    for (const auto& [mode, labelId] : {
        std::pair{ std::to_underlying(DM_USE_WINDOWS), std::wstring_view{ IDS_GENERIC_USE_WINDOWS_SETTING } },
        std::pair{ std::to_underlying(DM_ENABLED), std::wstring_view{ IDS_GENERIC_YES } },
        std::pair{ std::to_underlying(DM_DISABLED), std::wstring_view{ IDS_GENERIC_NO } } })
    {
        const int index = m_darkModeCombo.AddString(GetLocalizedMenuText(labelId));
        m_darkModeCombo.SetItemData(index, mode);
        if (mode == m_state.darkMode) m_darkModeCombo.SetCurSel(index);
    }

    PopulateScaleCombo(m_fontSizeCombo, m_state.fontSizePercent);
    PopulateScaleCombo(m_toolBarSizeCombo, m_state.toolBarSizePercent);

    for (auto&& [val, setting] : std::views::zip(m_state.checkboxValues, CheckboxBindings))
        SetChecked(setting->Bind().controlId, val);
    SetChecked(IDC_PORTABLE_MODE, m_state.portableMode);
    SetChecked(IDC_CONTEXT_MENU, m_state.contextMenu);

    if (CDirStatApp::IsForcedPortableMode() || !m_state.canWriteIni)
        GetDlgItem(IDC_PORTABLE_MODE).EnableWindow(false);
    if (m_state.systemContextMenu && !IsElevationActive())
        GetDlgItem(IDC_CONTEXT_MENU).EnableWindow(false);

    if (!m_state.windowRect.IsEmpty())
    {
        const CRect current = GetWindowRect();
        const CRect work = GetWorkArea(Handle());
        const CPoint center = m_state.windowRect.Center();
        const int left = std::clamp(center.x - current.Width() / 2, work.left, std::max(work.left, work.right - current.Width()));
        const int top = std::clamp(center.y - current.Height() / 2, work.top, std::max(work.top, work.bottom - current.Height()));
        SetWindowPos(nullptr, left, top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    DarkMode::AdjustControls(Handle());
    UpdateElevationShield();

    if (m_state.focusControlId != 0)
    {
        GetDlgItem(static_cast<int>(m_state.focusControlId)).SetFocus();
        return false;
    }
    return true;
}

void CFirstRunDlg::CaptureControls()
{
    ReadComboData(m_combo, m_state.language);
    ReadComboData(m_darkModeCombo, m_state.darkMode);
    ReadComboData(m_fontSizeCombo, m_state.fontSizePercent);
    ReadComboData(m_toolBarSizeCombo, m_state.toolBarSizePercent);

    for (auto&& [val, setting] : std::views::zip(m_state.checkboxValues, CheckboxBindings))
        val = IsChecked(setting->Bind().controlId);
    m_state.portableMode = IsChecked(IDC_PORTABLE_MODE);
    m_state.contextMenu = IsChecked(IDC_CONTEXT_MENU);
    m_state.windowRect = GetWindowRect();
}

void CFirstRunDlg::OnOK()
{
    CaptureControls();
    CloseModal(IDOK);
}

void CFirstRunDlg::OnLanguageChanged()
{
    const LANGID previous = Localization::GetLoadedLanguage();
    CaptureControls();
    if (Localization::ResolveLanguage(m_state.language) == previous) return;

    m_state.focusControlId = IDC_COMBO;
    Localization::LoadResource(m_state.language);
    CloseModal(IDRETRY);
}

void CFirstRunDlg::OnDarkModeChanged()
{
    const int previous = m_state.darkMode;
    CaptureControls();
    if (m_state.darkMode == previous) return;

    m_state.focusControlId = IDC_DARK_MODE;
    COptions::DarkMode = m_state.darkMode;
    if (DarkMode::SetAppDarkMode()) CloseModal(IDRETRY);
}

void CFirstRunDlg::OnFontSizeChanged()
{
    const int previous = m_state.fontSizePercent;
    CaptureControls();
    if (m_state.fontSizePercent == previous) return;

    m_state.focusControlId = IDC_FONT_SIZE;
    COptions::FontSizePercent = m_state.fontSizePercent;
    if (ApplyFontSizePreview(m_state.fontSizePercent)) CloseModal(IDRETRY);
}
