// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"

class CFirstRunDlg final : public MessageTarget<CFirstRunDlg, CDialog>
{
public:
    static bool Show();

private:
    static constexpr std::array CheckboxBindings
    {
        &COptions::AutoElevate,
        &COptions::UseSizeSuffixes,
        &COptions::ListFullRowSelection,
        &COptions::ListGrid,
        &COptions::ListStripes,
        &COptions::UseWindowsLocaleSetting,
    };

    struct State
    {
        LANGID language = 0;
        int darkMode = 0;
        int fontSizePercent = 0;
        int toolBarSizePercent = 0;
        std::array<bool, CheckboxBindings.size()> checkboxValues{};
        bool portableMode = false;
        bool contextMenu = false;
        bool contextMenuInitial = false;
        bool systemContextMenu = false;
        bool canWriteIni = true;
        UINT focusControlId = 0;
        CRect windowRect{};
    };

    explicit CFirstRunDlg(State& state);

    bool OnInitDialog() override;
    void OnOK() override;
    void CaptureControls();
    void OnLanguageChanged();
    void OnDarkModeChanged();
    void OnFontSizeChanged();
    void UpdateElevationShield() { if (IsElevationAvailable()) GetDlgItem(IDOK).SetElevationShield(IsChecked(IDC_AUTO_ELEVATE)); }

    CComboBox m_combo;
    CComboBox m_darkModeCombo;
    CComboBox m_fontSizeCombo;
    CComboBox m_toolBarSizeCombo;
    State& m_state;

public:
    static std::span<const RouteEntry> Routes();
};

inline std::span<const RouteEntry> CFirstRunDlg::Routes()
{
    static constexpr std::array entries
    {
        Route::Control<&OnLanguageChanged>(CBN_SELENDOK, IDC_COMBO),
        Route::Control<&OnDarkModeChanged>(CBN_SELENDOK, IDC_DARK_MODE),
        Route::Control<&OnFontSizeChanged>(CBN_SELENDOK, IDC_FONT_SIZE),
        Route::Control<&UpdateElevationShield>(BN_CLICKED, IDC_AUTO_ELEVATE),
    };
    return entries;
}
