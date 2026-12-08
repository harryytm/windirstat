// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
#include "PageShared.h"

//
// CPageAdvancedPrototype. Data-driven categorized settings list prototype.
//
class CPageAdvancedPrototype final : public MessageTarget<CPageAdvancedPrototype, CSettingsPage>
{
public:
    enum : std::uint8_t { IDD = IDD_PAGE_ADVANCED_PROTOTYPE };

    CPageAdvancedPrototype();
    ~CPageAdvancedPrototype() override = default;

    static std::span<const RouteEntry> Routes();

protected:
    void InitializePage() override;
    std::optional<ValidationError> PrepareSettings() override;
    bool PreprocessMessage(MSG* pMsg) override;

private:
    static constexpr UINT InlineEditId = 1;
    static constexpr UINT InlineComboId = 2;
    static constexpr UINT InlineSignedEditId = 3;
    static constexpr std::array OrderedCategories =
    {
        SettingCategory::Scanning,
        SettingCategory::DirectoryExclusions,
        SettingCategory::FileExclusions,
        SettingCategory::Performance,
        SettingCategory::Prompts,
        SettingCategory::Expert,
    };

    class InlineEdit final : public MessageTarget<InlineEdit, CEdit>
    {
    public:
        explicit InlineEdit(CPageAdvancedPrototype* owner) : m_owner(owner) {}
        static std::span<const RouteEntry> Routes();

    private:
        UINT OnGetDlgCode() { return DLGC_WANTALLKEYS; }
        void OnKeyDown(UINT nChar, UINT nRepCnt, UINT nFlags);
        void OnKillFocus(WindowRef pNewWnd);
        CPageAdvancedPrototype* m_owner = nullptr;
    };

    class SettingsList final : public MessageTarget<SettingsList, CDarkHeaderListCtrl>
    {
    public:
        explicit SettingsList(CPageAdvancedPrototype* owner) : m_owner(owner) {}
        static std::span<const RouteEntry> Routes();

    protected:
        MessageResult OnNotify(WPARAM wParam, LPARAM lParam) override;

    private:
        void OnVScroll(UINT nSBCode, UINT nPos, WindowRef pScrollBar);
        void OnHScroll(UINT nSBCode, UINT nPos, WindowRef pScrollBar);
        bool OnMouseWheel(UINT nFlags, short zDelta, CPoint point);
        HBRUSH OnCtlColor(CDC* dc, WindowRef window, UINT type);
        void OnComboSelEndOk();
        void OnComboCloseUp();
        CPageAdvancedPrototype* m_owner = nullptr;
    };

    struct SettingEntry
    {
        PersistedSetting* setting = nullptr;
        SettingCategory category = SettingCategory::None;
        SettingEffect effect = SettingEffect::None;
        SettingValueType valueType = SettingValueType::Other;
        std::wstring label;
        std::wstring keyName;
        std::vector<std::wstring> choices;
        int minValue = 0;
        int maxValue = 0;
        int defaultValue = 0;
        int initialValue = 0;
        int pendingValue = 0;
        bool isPromptConfirmation = false;
        wchar_t mnemonic = 0;
        size_t mnemonicPos = std::wstring::npos;
        bool touched = false;
        std::optional<std::wstring> invalidText;
    };

    enum class RowKind : uint8_t { Category, SubGroup, Setting };

    struct RowItem
    {
        RowKind kind = RowKind::Setting;
        SettingCategory category = SettingCategory::None;
        size_t entryIndex = 0;
        size_t groupCount = 0;
        uint8_t indentLevel = 0;
        bool groupExpanded = false;
    };

    static size_t CategoryIndex(SettingCategory category) noexcept;
    static std::wstring CategoryTitle(SettingCategory category);
    static std::wstring PromptConfirmationsTitle();

    void RebuildRows(PersistedSetting* preserveSelection = nullptr);
    void ToggleRow(int rowIndex);
    void SetAllCategoriesExpanded(bool expanded);
    void BeginInlineEdit(int rowIndex);
    void CommitInlineEdit(bool accept);
    void CommitInlineCombo(bool accept);
    void CommitActiveInlineEditors();
    void ApplyPendingValue(int rowIndex, size_t entryIndex, int value);
    void ResetRow(int rowIndex);
    void UpdateStatusText();
    std::wstring FormatValueText(const SettingEntry& entry) const;
    SettingEntry* GetSelectedEntry();

    void OnFilterChanged() { RebuildRows(); }
    void OnListGetDispInfo(NMHDR* header, LRESULT* result);
    void OnListCustomDraw(NMHDR* header, LRESULT* result);
    void OnListClick(NMHDR* header, LRESULT* result);
    void OnListDoubleClick(NMHDR* header, LRESULT* result);
    void OnListItemChanged(NMHDR* header, LRESULT* result);
    void OnListKeyDown(NMHDR* header, LRESULT* result);
    void OnContextMenu(WindowRef wnd, CPoint pos);
    LRESULT OnUpdateUiState(WPARAM wParam, LPARAM lParam);
    void OnResetPreferencesClicked() { CDirStatApp::Get()->RestartApplication(true); }

    SettingsList m_list{ this };
    InlineEdit m_inlineEdit{ this };
    InlineEdit m_inlineSignedEdit{ this };
    CComboBox m_inlineCombo;
    CFont m_boldFont;
    std::vector<SettingEntry> m_entries;
    std::vector<RowItem> m_rows;
    std::array<bool, OrderedCategories.size()> m_expanded{ true, true, true, true, true, false };
    bool m_promptConfirmationsExpanded = true;
    int m_editingRow = -1;
    size_t m_editingEntry = SIZE_MAX;
    bool m_committingInline = false;
    bool m_rebuilding = false;
};

inline std::span<const RouteEntry> CPageAdvancedPrototype::InlineEdit::Routes()
{
    static constexpr std::array entries
    {
        Route::Window<&OnGetDlgCode>(WM_GETDLGCODE),
        Route::Window<&OnKeyDown>(WM_KEYDOWN),
        Route::Window<&OnKillFocus>(WM_KILLFOCUS),
    };
    return entries;
}

inline std::span<const RouteEntry> CPageAdvancedPrototype::SettingsList::Routes()
{
    static constexpr std::array entries
    {
        Route::Window<&OnVScroll>(WM_VSCROLL),
        Route::Window<&OnHScroll>(WM_HSCROLL),
        Route::Window<&OnMouseWheel>(WM_MOUSEWHEEL),
        Route::Window<&OnCtlColor>(WM_CTLCOLOR),
        Route::Control<&OnComboSelEndOk>(CBN_SELENDOK, InlineComboId),
        Route::Control<&OnComboCloseUp>(CBN_CLOSEUP, InlineComboId),
    };
    return entries;
}

inline std::span<const RouteEntry> CPageAdvancedPrototype::Routes()
{
    static constexpr std::array entries
    {
        Route::Control<&OnFilterChanged>(EN_CHANGE, IDC_ADVPROTO_FILTER),
        Route::Control<&OnResetPreferencesClicked>(BN_CLICKED, IDC_RESET_PREFERENCES),
        Route::Notify<&OnListGetDispInfo>(LVN_GETDISPINFO, IDC_ADVPROTO_LIST),
        Route::Notify<&OnListCustomDraw>(NM_CUSTOMDRAW, IDC_ADVPROTO_LIST),
        Route::Notify<&OnListClick>(NM_CLICK, IDC_ADVPROTO_LIST),
        Route::Notify<&OnListDoubleClick>(NM_DBLCLK, IDC_ADVPROTO_LIST),
        Route::Notify<&OnListItemChanged>(LVN_ITEMCHANGED, IDC_ADVPROTO_LIST),
        Route::Notify<&OnListKeyDown>(LVN_KEYDOWN, IDC_ADVPROTO_LIST),
        Route::Window<&OnContextMenu>(WM_CONTEXTMENU),
        Route::Window<&OnUpdateUiState>(WM_UPDATEUISTATE),
    };
    return entries;
}
