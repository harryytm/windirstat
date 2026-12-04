// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
#include "TreeMap.h"
#include "Property.h"
#include "LangStrings.h"

class COptions;

constexpr size_t USERDEFINEDCLEANUPACCELERATORCOUNT = 10;
constexpr auto TREELISTCOLORCOUNT = 8;
constexpr auto PERMSRULECOUNT = 5;
inline const int MAX_SCANNING_THREADS = std::max(16, static_cast<int>(std::thread::hardware_concurrency()));

enum REFRESHPOLICY : std::uint8_t
{
    RP_NO_REFRESH,
    RP_REFRESH_THIS_ENTRY,
    RP_REFRESH_THIS_ENTRYS_PARENT
};

enum DARKMODE : std::uint8_t
{
    DM_DISABLED,
    DM_ENABLED,
    DM_USE_WINDOWS
};

enum PROCESSPRIORITY : std::uint8_t
{
    VERY_LOW     = 0,
    LOW          = 1,
    BELOW_NORMAL = 2,
    NORMAL       = 3,
    ABOVE_NORMAL = 4,
    HIGH         = 5
};

enum class GraphPane : std::uint8_t
{
    TreeMap,
    FlameGraph,
    Sunburst,
};

// GraphPaneStyle historically stored treemap layouts (0, 1, 4, 5) alongside
// flame graph (2) and sunburst (3). Decode those values while keeping the
// runtime pane model independent from TreeMapLayout::Style.
constexpr GraphPane DecodeGraphPane(const int persisted) noexcept
{
    if (persisted == 2) return GraphPane::FlameGraph;
    if (persisted == 3) return GraphPane::Sunburst;
    return GraphPane::TreeMap;
}

constexpr int EncodeGraphPane(const GraphPane pane) noexcept
{
    switch (pane)
    {
    case GraphPane::TreeMap: return 0;
    case GraphPane::FlameGraph: return 2;
    case GraphPane::Sunburst: return 3;
    }
    return 0;
}

constexpr int MaxPersistedGraphPane = 5;

// Layout view types
enum LAYOUT_VIEW_TYPE : char
{
    VT_ALLFILES      = 0,
    VT_FILETYPES     = 1,
    VT_VISUALIZATION = 2
};

// Window layouts offered by the layout popup; the persisted value is the card index.
constexpr int LayoutCount = 12;

struct USERDEFINEDCLEANUP
{
    USERDEFINEDCLEANUP() : USERDEFINEDCLEANUP(L"") {}
    USERDEFINEDCLEANUP(const std::wstring_view sEntry) :
        Title(Setting<std::wstring>(sEntry, L"Title", L"")),
        CommandLine(Setting<std::wstring>(sEntry, L"CommandLine", L"")),
        Enabled(Setting(sEntry, L"Enable", false, CheckboxBind(IDC_ENABLED))),
        VirginTitle(Setting(sEntry, L"VirginTitle", true)),
        WorksForDrives(Setting(sEntry, L"WorksForDrives", false, CheckboxBind(IDC_WORKSFORDRIVES))),
        WorksForDirectories(Setting(sEntry, L"WorksForDirectories", false, CheckboxBind(IDC_WORKSFORDIRECTORIES))),
        WorksForFiles(Setting(sEntry, L"WorksForFiles", false, CheckboxBind(IDC_WORKSFORFILES))),
        WorksForUncPaths(Setting(sEntry, L"WorksForUncPaths", false, CheckboxBind(IDC_WORKSFORUNCPATHS))),
        RecurseIntoSubdirectories(Setting(sEntry, L"RecurseIntoSubdirectories",
            false, CheckboxBind(IDC_RECURSEINTOSUBDIRECTORIES))),
        AskForConfirmation(Setting(sEntry, L"AskForConfirmation", false, CheckboxBind(IDC_ASKFORCONFIRMATION))),
        ShowConsoleWindow(Setting(sEntry, L"ShowConsoleWindow", false, CheckboxBind(IDC_SHOWCONSOLEWINDOW))),
        WaitForCompletion(Setting(sEntry, L"WaitForCompletion", false, CheckboxBind(IDC_WAITFORCOMPLETION))),
        RefreshPolicy(Setting(sEntry, L"RefreshPolicy", 0)) {}

    Setting<std::wstring> Title;
    Setting<std::wstring> CommandLine;
    Setting<bool> Enabled;
    Setting<bool> VirginTitle;
    Setting<bool> WorksForDrives;
    Setting<bool> WorksForDirectories;
    Setting<bool> WorksForFiles;
    Setting<bool> WorksForUncPaths;
    Setting<bool> RecurseIntoSubdirectories;
    Setting<bool> AskForConfirmation;
    Setting<bool> ShowConsoleWindow;
    Setting<bool> WaitForCompletion;
    Setting<int> RefreshPolicy;

    // This will not transfer the property persistent settings but allows
    // this to be used as a generalized structure in the cleanup page
    USERDEFINEDCLEANUP(const USERDEFINEDCLEANUP& other) : USERDEFINEDCLEANUP() { *this = other; }
    USERDEFINEDCLEANUP(USERDEFINEDCLEANUP&&) noexcept = default;
    USERDEFINEDCLEANUP& operator=(const USERDEFINEDCLEANUP& other)
    {
        Title = other.Title.Obj();
        CommandLine = other.CommandLine.Obj();
        Enabled = other.Enabled.Obj();
        VirginTitle = other.VirginTitle.Obj();
        WorksForDrives = other.WorksForDrives.Obj();
        WorksForDirectories = other.WorksForDirectories.Obj();
        WorksForFiles = other.WorksForFiles.Obj();
        WorksForUncPaths = other.WorksForUncPaths.Obj();
        RecurseIntoSubdirectories = other.RecurseIntoSubdirectories.Obj();
        AskForConfirmation = other.AskForConfirmation.Obj();
        ShowConsoleWindow = other.ShowConsoleWindow.Obj();
        WaitForCompletion = other.WaitForCompletion.Obj();
        RefreshPolicy = other.RefreshPolicy.Obj();
        return *this;
    }
};

//
// COptions. Reads and writes all persistent settings
// like window position, column order etc.
//
class COptions final
{
    inline static constexpr std::wstring_view OptionsGeneral = L"Options";
    inline static constexpr std::wstring_view OptionsCleanups = L"Cleanups";
    inline static constexpr std::wstring_view OptionsTreeMap = L"TreeMapView";
    inline static constexpr std::wstring_view OptionsFileTree = L"FileTreeView";
    inline static constexpr std::wstring_view OptionsDupeTree = L"DupeView";
    inline static constexpr std::wstring_view OptionsExtView = L"ExtView";
    inline static constexpr std::wstring_view OptionsTopView = L"TopView";
    inline static constexpr std::wstring_view OptionsSearch = L"SearchView";
    inline static constexpr std::wstring_view OptionsWatcher = L"Watcher";
    inline static constexpr std::wstring_view OptionsPerms = L"PermissionsView";
    inline static constexpr std::wstring_view OptionsDriveSelect = L"DriveSelect";

public:
    inline static constexpr std::array<std::wstring_view, 6> FileHashAlgorithms{ L"MD5", L"SHA1", L"SHA256", L"SHA384", L"SHA512", L"xxHash" };
    inline static Setting<bool> AutoElevate{ OptionsGeneral, L"AutoElevate", false, CheckboxBind(IDC_AUTO_ELEVATE) };
    inline static Setting<bool> AutoMapDrivesWhenElevated{ OptionsGeneral, L"AutoMapDrivesWhenElevated", true, ExpertBind() };
    inline static Setting<bool> AutomaticallyResizeColumns{ OptionsGeneral, L"AutomaticallyResizeColumns", true, CheckboxBind(IDC_COLUMN_AUTOSIZE) };
    inline static Setting<bool> AutomaticallyResizeColumnsShrink{ OptionsGeneral, L"AutomaticallyResizeColumnsShrink", false, ExpertBind() };
    inline static Setting<bool> CacheFileHashes{ OptionsGeneral, L"CacheFileHashes", true };
    inline static Setting<bool> CacheFileHashesAlwaysStore{ OptionsGeneral, L"CacheFileHashesAlwaysStore", false, ExpertBind() };
    inline static Setting<bool> ExcludeDropboxIgnored{ OptionsGeneral, L"ExcludeDropboxIgnored", false, CheckboxBind(IDC_EXCLUDE_DROPBOX_IGNORED, { SettingCategory::DirectoryExclusions, IDS_EXCLUDE_DROPBOX_IGNORED, {}, SettingEffect::Rescan }) };
    inline static Setting<bool> ExcludeHiddenDirectory{ OptionsGeneral, L"ExcludeHiddenDirectory", false, CheckboxBind(IDC_EXCLUDE_HIDDEN_DIRECTORY, { SettingCategory::DirectoryExclusions, IDS_HIDDEN, {}, SettingEffect::Rescan }) };
    inline static Setting<bool> ExcludeHiddenFile{ OptionsGeneral, L"ExcludeHiddenFile", false, CheckboxBind(IDC_EXCLUDE_HIDDEN_FILE, { SettingCategory::FileExclusions, IDS_HIDDEN, {}, SettingEffect::Rescan }) };
    inline static Setting<bool> ExcludeJunctions{ OptionsGeneral, L"ExcludeJunctions", true, CheckboxBind(IDC_EXCLUDE_JUNCTIONS, { SettingCategory::DirectoryExclusions, IDS_JUNCTIONS, {}, SettingEffect::ReparsePoints }) };
    inline static Setting<bool> ExcludeProtectedDirectory{ OptionsGeneral, L"ExcludeProtectedDirectory", false, CheckboxBind(IDC_EXCLUDE_PROTECTED_DIRECTORY, { SettingCategory::DirectoryExclusions, IDS_PROTECTED, {}, SettingEffect::Rescan }) };
    inline static Setting<bool> ExcludeProtectedFile{ OptionsGeneral, L"ExcludeProtectedFile", false, CheckboxBind(IDC_EXCLUDE_PROTECTED_FILE, { SettingCategory::FileExclusions, IDS_PROTECTED, {}, SettingEffect::Rescan }) };
    inline static Setting<bool> ExcludeSymbolicLinksDirectory{ OptionsGeneral, L"ExcludeSymbolicLinksDirectory", true, CheckboxBind(IDC_EXCLUDE_SYMLINKS_DIRECTORY, { SettingCategory::DirectoryExclusions, IDS_SYMLINKS, {}, SettingEffect::ReparsePoints }) };
    inline static Setting<bool> ExcludeSymbolicLinksFile{ OptionsGeneral, L"ExcludeSymbolicLinksFile", true, CheckboxBind(IDC_EXCLUDE_SYMLINKS_FILE, { SettingCategory::FileExclusions, IDS_SYMLINKS, {}, SettingEffect::ReparsePoints }) };
    inline static Setting<bool> ExcludeVolumeMountPoints{ OptionsGeneral, L"ExcludeVolumeMountPoints", true, CheckboxBind(IDC_EXCLUDE_VOLUME_MOUNT_POINTS, { SettingCategory::DirectoryExclusions, IDS_VOLUME_MOUNT_POINTS, {}, SettingEffect::ReparsePoints }) };
    inline static Setting<bool> FilteringUseRegex{ OptionsGeneral, L"FilteringUseRegex", false };
    inline static Setting<bool> FirstRun{ OptionsGeneral, L"FirstRun", true };
    inline static Setting<bool> FollowVolumeMountPoints{ OptionsGeneral, L"FollowVolumeMountPoints", false, ExpertBind() };
    inline static Setting<bool> GraphViewEnableTooltip{ OptionsGeneral, L"GraphViewEnableTooltip", true, ExpertBind() };
    inline static Setting<bool> GraphViewZoomAnimation{ OptionsGeneral, L"GraphViewZoomAnimation", true };
    inline static Setting<bool> GroupDriveStatsFirst{ OptionsGeneral, L"GroupDriveStatsFirst", true, ExpertBind(SettingEffect::ListStyle) };
    inline static Setting<bool> GroupFiles{ OptionsFileTree, L"GroupFiles", false };
    inline static Setting<bool> GroupFoldersBeforeFiles{ OptionsGeneral, L"GroupFoldersBeforeFiles", true, ExpertBind(SettingEffect::ListStyle) };
    inline static Setting<bool> GroupUnregisteredTypes{ OptionsGeneral, L"GroupUnregisteredTypes", false };
    inline static Setting<bool> ListFullRowSelection{ OptionsGeneral, L"ListFullRowSelection", true, CheckboxBind(IDC_FULL_ROW_SELECTION) };
    inline static Setting<bool> ListGrid{ OptionsGeneral, L"ListGrid", false, CheckboxBind(IDC_SHOW_GRID) };
    inline static Setting<bool> ListStripes{ OptionsGeneral, L"ListStripes", false, CheckboxBind(IDC_SHOW_STRIPES) };
    inline static Setting<bool> PacmanAnimation{ OptionsGeneral, L"PacmanAnimation", true };
    inline static Setting<bool> ProcessHardlinks{ OptionsGeneral, L"ProcessHardlinks", true, CheckboxBind(IDC_PROCESS_HARDLINKS, { SettingCategory::Scanning, IDS_PAGE_ADVANCED_PROCESS_HARDLINKS, {}, SettingEffect::Rescan }) };
    inline static Setting<bool> SampleLargeFiles{ OptionsGeneral, L"SampleLargeFiles", false, CheckboxBind(IDC_SAMPLE_LARGE_FILES, { SettingCategory::Scanning, IDS_PAGE_ADVANCED_SAMPLE_LARGE_FILES, {}, SettingEffect::RescanDuplicates }) };
    inline static Setting<bool> ScanWslDisks{ OptionsGeneral, L"ScanWslDisks", true, CheckboxBind(IDC_SCAN_WSL_DISKS, { SettingCategory::Scanning, IDS_PAGE_ADVANCED_SCAN_WSL_DISKS, {}, SettingEffect::Rescan }) };
    inline static Setting<bool> ShowCreateHardlinkPrompt{ OptionsGeneral, L"ShowCreateHardlinkPrompt", true, CheckboxBind(IDC_PROMPT_CREATE_HARDLINK, PromptConfirmation(IDS_MENU_CREATE_HARDLINK)) };
    inline static Setting<bool> ShowDeletePermanentlyWarning{ OptionsGeneral, L"ShowDeletePermanentlyWarning", true, CheckboxBind(IDC_DELETION_WARNING, PromptConfirmation(IDS_MENU_DELETE)) };
    inline static Setting<bool> ShowDeleteToRecycleBinWarning{ OptionsGeneral, L"ShowDeleteToRecycleBinWarning", true, CheckboxBind(IDC_DELETION_BIN_WARNING, PromptConfirmation(IDS_MENU_DELETE_BIN)) };
    inline static Setting<bool> ShowDisableHibernatePrompt{ OptionsGeneral, L"ShowDisableHibernatePrompt", true, CheckboxBind(IDC_PROMPT_DISABLE_HIBERNATE, PromptConfirmation(IDS_MENU_DISABLE_HIBERNATE)) };
    inline static Setting<bool> ShowDismCleanupPrompt{ OptionsGeneral, L"ShowDismCleanupPrompt", true, CheckboxBind(IDC_PROMPT_DISM_NORMAL, PromptConfirmation(IDS_MENU_DISM, L"/StartComponentCleanup")) };
    inline static Setting<bool> ShowDismResetPrompt{ OptionsGeneral, L"ShowDismResetPrompt", true, CheckboxBind(IDC_PROMPT_DISM_RESET, PromptConfirmation(IDS_MENU_DISM, L"/StartComponentCleanup /ResetBase")) };
    inline static Setting<bool> ShowDupeDetectionCloudLinksWarning{ OptionsGeneral, L"ShowDupeDetectionCloudLinksWarning", true, CheckboxBind(IDC_CLOUD_LINKS_WARNING, { SettingCategory::Prompts, IDS_PAGE_PROMPTS_CLOUD_LINKS }) };
    inline static Setting<bool> ShowElevationPrompt{ OptionsGeneral, L"ShowElevationPrompt", true, CheckboxBind(IDC_ELEVATION_PROMPT, { SettingCategory::Prompts, IDS_PAGE_PROMPTS_ELEVATION_PROMPT }) };
    inline static Setting<bool> ShowEmptyRecycleBinPrompt{ OptionsGeneral, L"ShowEmptyRecycleBinPrompt", true, CheckboxBind(IDC_PROMPT_EMPTY_BIN, PromptConfirmation(IDS_MENU_EMPTY_BIN)) };
    inline static Setting<bool> ShowFilesystemMetadata{ OptionsGeneral, L"ShowFilesystemMetadata", true, ExpertBind(SettingEffect::Rescan) };
    inline static Setting<bool> ShowFileTypes{ OptionsGeneral, L"ShowFileTypes", true };
    inline static Setting<bool> ShowFreeSpace{ OptionsGeneral, L"ShowFreeSpace", false };
    inline static Setting<bool> ShowMicrosoftProgress{ OptionsGeneral, L"ShowMicrosoftProgress", false, CheckboxBind(IDC_SHOW_MICROSOFT_PROGRESS, { SettingCategory::Prompts, IDS_PAGE_PROMPTS_MICROSOFT_PROGRESS }) };
    inline static Setting<bool> ShowRemoveEmptyFoldersPrompt{ OptionsGeneral, L"ShowRemoveEmptyFoldersPrompt", true, CheckboxBind(IDC_PROMPT_REMOVE_EMPTY, PromptConfirmation(IDS_MENU_REMOVE_EMPTY)) };
    inline static Setting<bool> ShowRemoveMotwPrompt{ OptionsGeneral, L"ShowRemoveMotwPrompt", true, CheckboxBind(IDC_PROMPT_REMOVE_MOTW, PromptConfirmation(IDS_MENU_REMOVE_MOTW)) };
    inline static Setting<bool> ShowRemoveShadowCopiesPrompt{ OptionsGeneral, L"ShowRemoveShadowCopiesPrompt", true, CheckboxBind(IDC_PROMPT_REMOVE_SHADOW, PromptConfirmation(IDS_MENU_REMOVE_SHADOW)) };
    inline static Setting<bool> ShowSetDatesPrompt{ OptionsGeneral, L"ShowSetDatesPrompt", true, CheckboxBind(IDC_PROMPT_SET_DATES, PromptConfirmation(IDS_MENU_SET_DATES)) };
    inline static Setting<bool> ShowStatusBar{ OptionsGeneral, L"ShowStatusBar", true };
    inline static Setting<bool> ShowTimeSeconds{ OptionsGeneral, L"ShowTimeSeconds", false, CheckboxBind(IDC_SHOW_TIME_SECONDS) };
    inline static Setting<bool> ShowToolBar{ OptionsGeneral, L"ShowToolBar", true };
    inline static Setting<bool> ShowUnknown{ OptionsGeneral, L"ShowUnknown", false };
    inline static Setting<bool> ShowZoomedFileTypes{ OptionsGeneral, L"ShowZoomedFileTypes", false };
    inline static Setting<bool> SkipDupeDetectionCloudLinks{ OptionsGeneral, L"SkipDupeDetectionCloudLinks", true, CheckboxBind(IDC_SKIP_CLOUD_LINKS, { SettingCategory::Scanning, IDS_PAGE_ADVANCED_SKIP_CLOUD_LINKS }) };
    inline static Setting<bool> SuspendVisualizationRedrawOnResize{ OptionsGeneral, L"SuspendVisualizationRedrawOnResize", false, ExpertBind() };
    inline static Setting<bool> UseBackupRestore{ OptionsGeneral, L"UseBackupRestore", true, CheckboxBind(IDC_BACKUP_RESTORE, { SettingCategory::Scanning, IDS_PAGE_ADVANCED_USE_PRIVILEGES }) };
    inline static Setting<bool> UseBinSizeSuffixes{ OptionsGeneral, L"UseBinSizeSuffixes", true, ExpertBind(SettingEffect::ListStyle) };
    inline static Setting<bool> UseDrawTextCache{ OptionsGeneral, L"UseDrawTextCache", true, ExpertBind(SettingEffect::ListStyle) };
    inline static Setting<bool> UseFastScanEngine{ OptionsGeneral, L"UseFastScanEngine", true };
    inline static Setting<bool> UseFastScanForFolders{ OptionsGeneral, L"UseFastScanForFolders", false, ExpertBind() };
    inline static Setting<bool> UseFastScanMftSparseLoad{ OptionsGeneral, L"UseFastScanMftSparseLoad", true, ExpertBind() };
    inline static Setting<bool> UseMultiSelect{ OptionsGeneral, L"UseMultiSelect", false };
    inline static Setting<bool> UseSizeSuffixes{ OptionsGeneral, L"UseSizeSuffixes", true, CheckboxBind(IDC_SIZE_SUFFIXES) };
    inline static Setting<bool> UseWindowsLocaleSetting{ OptionsGeneral, L"UseWindowsLocaleSetting", true, CheckboxBind(IDC_USE_WINDOWS_LOCALE) };
    inline static Setting<double> MainSplitterPos{ OptionsGeneral, L"MainSplitterPos", -1.0, 0.0, 1.0 };
    inline static Setting<double> SubSplitterPos{ OptionsGeneral, L"SubSplitterPos", -1.0, 0.0, 1.0 };
    inline static Setting<int> ConfigPage{ OptionsGeneral, L"ConfigPage", 0 };
    inline static Setting<int> DarkMode{ OptionsGeneral, L"DarkMode", DM_USE_WINDOWS, DM_DISABLED, DM_USE_WINDOWS };
    inline static Setting<int> FastScanMftChunkMiB{ OptionsGeneral, L"FastScanMftChunkMiB", -1, -1, 1024, ExpertBind() };
    inline static Setting<int> FastScanMftSparseHoleKiB{ OptionsGeneral, L"FastScanMftSparseHoleKiB", -1, -1, 4096, ExpertBind() };
    inline static Setting<int> FileHashAlgorithm{ OptionsGeneral, L"FileHashAlgorithm", HASH_XXHASH, HASH_MD5, HASH_XXHASH, SelectionBind(IDC_HASH_ALGORITHM, 0, { SettingCategory::Performance, IDS_PAGE_ADVANCED_HASH_ALGORITHM, {}, SettingEffect::RescanDuplicates, {}, FileHashAlgorithms }) };
    inline static Setting<int> FilteringMaxAgeComparison{ OptionsGeneral, L"FilteringMaxAgeComparison", 1, 0, 1 };
    inline static Setting<int> FilteringMaxAgeDays{ OptionsGeneral, L"FilteringMaxAgeDays", 0 };
    inline static Setting<int> FilteringSizeComparison{ OptionsGeneral, L"FilteringSizeComparison", 0, 0, 1 };
    inline static Setting<int> FilteringSizeMinimum{ OptionsGeneral, L"FilteringSizeMinimum", 0 };
    inline static Setting<int> FilteringSizeUnits{ OptionsGeneral, L"FilteringSizeUnits", 0 };
    inline static Setting<int> FontSizePercent{ OptionsGeneral, L"FontSizePercent", 0, 0, 200 };
    inline static Setting<int> GraphViewTooltipDelay{ OptionsGeneral, L"GraphViewTooltipDelay", 0, 0, 10000, ExpertBind() };
    inline static Setting<int> GraphViewZoomAnimationLength{ OptionsGeneral,
        L"GraphViewZoomAnimationLength", 280, 1, 2000, ExpertBind() };
    inline static Setting<int> LanguageId{ OptionsGeneral, L"LanguageId", 0 };
    inline static Setting<int> LargeFileCount{ OptionsGeneral, L"LargeFileCount", 50, 0, 10000, IntegerBind(IDC_LARGEST_FILE_COUNT, { SettingCategory::Performance, IDS_PAGE_ADVANCED_LARGEST_COUNT }) };
    inline static Setting<int> LimitNumericInputDelay{ OptionsGeneral, L"LimitNumericInputDelay", 500, 100, 10000, ExpertBind() };
    inline static Setting<int> MinimizeViewThreshold{ OptionsGeneral, L"MinimizeViewThreshold", 10, 1, 10000, ExpertBind() };
    inline static Setting<int> ProcessPriority{ OptionsGeneral, L"ProcessPriority", NORMAL, VERY_LOW, HIGH, SelectionBind(IDC_PROCESS_PRIORITY, 0, { SettingCategory::Performance, IDS_PAGE_ADVANCED_PROCESS_PRIORITY, {}, SettingEffect::None, IDS_PRIORITY_LEVELS }) };
    inline static Setting<int> ScanningThreads{ OptionsGeneral, L"ScanningThreads", 4, 1, MAX_SCANNING_THREADS, SelectionBind(IDC_COMBO_THREADS, 1, { SettingCategory::Performance, IDS_PAGE_ADVANCED_THREADS }) };
    inline static Setting<int> ToolBarSizePercent{ OptionsGeneral, L"ToolBarSizePercent", 0, 0, 200 };
    inline static Setting<int> WindowLayout{ OptionsGeneral, L"WindowLayout", 0, 0, LayoutCount - 1 };
    inline static Setting<RECT> AboutWindowRect{ OptionsGeneral, L"AboutWindowRect" };
    inline static Setting<std::vector<int>> GraphViewTooltipVisibility{ OptionsGeneral, L"GraphViewTooltipVisibility" };
    inline static Setting<WINDOWPLACEMENT> MainWindowPlacement{ OptionsGeneral, L"MainWindowPlacement" };

    inline static Setting<int> UserDefinedCleanupCount{ OptionsCleanups, L"Count", 0, 0, std::numeric_limits<int>::max() };

    inline static Setting<bool> ShowVisualization{ OptionsTreeMap, L"ShowVisualization", true };
    inline static Setting<bool> TreeMapContrastLabels{ OptionsTreeMap, L"TreeMapContrastLabels", CTreeMap::GetDefaults().contrastLabels };
    inline static Setting<bool> TreeMapGrid{ OptionsTreeMap, L"TreeMapGrid", (CTreeMap::GetDefaults().grid) };
    inline static Setting<bool> TreeMapShowExtensions{ OptionsTreeMap, L"TreeMapShowExtensions", (CTreeMap::GetDefaults().showExtensions) };
    inline static Setting<bool> TreeMapShowFolderFrames{ OptionsTreeMap, L"TreeMapShowFolderFrames", (CTreeMap::GetDefaults().showFolderFrames) };
    inline static Setting<bool> TreeMapUseLogical{ OptionsTreeMap, L"TreeMapUseLogicalSize", false };
    inline static Setting<COLORREF> TreeMapGridColor{ OptionsTreeMap, L"TreeMapGridColor", CTreeMap::GetDefaults().gridColor };
    inline static Setting<COLORREF> TreeMapHighlightColor{ OptionsTreeMap, L"TreeMapHighlightColor", RGB(255, 255, 255) };
    inline static Setting<int> GraphPaneStyle{ OptionsTreeMap, L"GraphPaneStyle", EncodeGraphPane(GraphPane::TreeMap), 0, MaxPersistedGraphPane };
    inline static Setting<int> TreeMapAmbientLightPercent{ OptionsTreeMap, L"TreeMapAmbientLightPercent", CTreeMap::GetDefaults().GetAmbientLightPercent(), 0, 100 };
    inline static Setting<int> TreeMapBrightness{ OptionsTreeMap, L"TreeMapBrightness", CTreeMap::GetDefaults().GetBrightnessPercent(), 0, 100 };
    inline static Setting<int> TreeMapFolderFramesDrawThreshold{ OptionsTreeMap, L"TreeMapFolderFramesDrawThreshold", CTreeMap::GetDefaults().folderFramesDrawThreshold, 3, 128, ExpertBind(SettingEffect::TreeMapStyle) };
    inline static Setting<int> TreeMapFolderFramesMaxDepth{ OptionsTreeMap, L"TreeMapFolderFramesMaxDepth", CTreeMap::GetDefaults().folderFramesMaxDepth, 0, 16, ExpertBind(SettingEffect::TreeMapStyle) };
    inline static Setting<int> TreeMapHeightFactor{ OptionsTreeMap, L"TreeMapHeightFactor", CTreeMap::GetDefaults().GetHeightPercent(), 0, 200 };
    inline static Setting<int> TreeMapLightSourceX{ OptionsTreeMap, L"TreeMapLightSourceX", CTreeMap::GetDefaults().GetLightSourceXPercent(), -200, 200 };
    inline static Setting<int> TreeMapLightSourceY{ OptionsTreeMap, L"TreeMapLightSourceY", CTreeMap::GetDefaults().GetLightSourceYPercent(), -200, 200 };
    inline static Setting<int> TreeMapMaxDepth{ OptionsTreeMap, L"TreeMapMaxDepth", 6, 1, 64, ExpertBind(SettingEffect::TreeMapStyle) };
    inline static Setting<int> TreeMapSaturation{ OptionsTreeMap, L"TreeMapSaturation", CTreeMap::GetDefaults().GetSaturationPercent(), 0, 100 };
    inline static Setting<int> TreeMapScaleFactor{ OptionsTreeMap, L"TreeMapScaleFactor", CTreeMap::GetDefaults().GetScaleFactorPercent(), 0, 100 };
    inline static Setting<int> TreeMapStyle{ OptionsTreeMap, L"TreeMapStyle", static_cast<int>(CTreeMap::GetDefaults().style), static_cast<int>(TreeMapLayout::Style::Rows), static_cast<int>(TreeMapLayout::Style::Moore) };
    inline static Setting<std::vector<int>> TreeMapCustomPreset{ OptionsTreeMap, L"TreeMapCustomPreset" };

    inline static Setting<bool> ShowTimeSpent{ OptionsFileTree, L"ShowTimeSpent", true };
    inline static Setting<bool> UseAbsolutePercentages{ OptionsFileTree, L"UseAbsolutePercentages", true };
    inline static Setting<COLORREF> FileTreeColors[TREELISTCOLORCOUNT] =
    {
        { OptionsFileTree, L"FileTreeColor0", RGB(64, 64, 140) },
        { OptionsFileTree, L"FileTreeColor1", RGB(140, 64, 64) },
        { OptionsFileTree, L"FileTreeColor2", RGB(64, 140, 64) },
        { OptionsFileTree, L"FileTreeColor3", RGB(140, 140, 64) },
        { OptionsFileTree, L"FileTreeColor4", RGB(0, 0, 255) },
        { OptionsFileTree, L"FileTreeColor5", RGB(255, 0, 0) },
        { OptionsFileTree, L"FileTreeColor6", RGB(0, 255, 0) },
        { OptionsFileTree, L"FileTreeColor7", RGB(255, 255, 0) }
    };
    inline static Setting<int> FileTreeColorCount{ OptionsFileTree, L"FileTreeColorCount", 8, 1, TREELISTCOLORCOUNT };
    inline static Setting<int> SizeProportionIndent{ OptionsFileTree, L"SizeProportionIndent", 16, 0, 1000, ExpertBind(SettingEffect::ListStyle) };
    inline static Setting<std::vector<int>> FileTreeColumnOrder{ OptionsFileTree, L"ColumnOrder" };
    inline static Setting<std::vector<int>> FileTreeColumnVisibility{ OptionsFileTree, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> FileTreeColumnWidths{ OptionsFileTree, L"ColumnWidths" };

    inline static Setting<bool> ScanForDuplicates{ OptionsDupeTree, L"ScanForDuplicates", false };
    inline static Setting<std::vector<int>> DupeViewColumnOrder{ OptionsDupeTree, L"ColumnOrder" };
    inline static Setting<std::vector<int>> DupeViewColumnVisibility{ OptionsDupeTree, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> DupeViewColumnWidths{ OptionsDupeTree, L"ColumnWidths" };

    inline static Setting<std::vector<int>> ExtViewColumnOrder{ OptionsExtView, L"ColumnOrder" };
    inline static Setting<std::vector<int>> ExtViewColumnVisibility{ OptionsExtView, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> ExtViewColumnWidths{ OptionsExtView, L"ColumnWidths" };

    inline static Setting<std::vector<int>> TopViewColumnOrder{ OptionsTopView, L"ColumnOrder" };
    inline static Setting<std::vector<int>> TopViewColumnVisibility{ OptionsTopView, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> TopViewColumnWidths{ OptionsTopView, L"ColumnWidths" };

    inline static Setting<bool> SearchCase{ OptionsSearch, L"SearchCase", false };
    inline static Setting<bool> SearchIncludeFiles{ OptionsSearch, L"SearchIncludeFiles", true };
    inline static Setting<bool> SearchIncludeFolders{ OptionsSearch, L"SearchIncludeFolders", true };
    inline static Setting<bool> SearchRegex{ OptionsSearch, L"SearchRegex", false };
    inline static Setting<bool> SearchWholePhrase{ OptionsSearch, L"SearchWholePhrase", false };
    inline static Setting<int> SearchHistoryCount{ OptionsSearch, L"SearchHistoryCount", 10, 0, 100, ExpertBind() };
    inline static Setting<int> SearchMaxResults{ OptionsSearch, L"SearchMaxResults", 10000, 1, 1000000, ExpertBind() };
    inline static Setting<int> SearchPhysicalUnits{ OptionsSearch, L"SearchPhysicalUnits", 2, 0, 4 };
    inline static Setting<int> SearchSizeUnits{ OptionsSearch, L"SearchSizeUnits", 2, 0, 4 };
    inline static Setting<RECT> SearchWindowRect{ OptionsSearch, L"WindowRect" };
    inline static Setting<std::vector<int>> SearchViewColumnOrder{ OptionsSearch, L"ColumnOrder" };
    inline static Setting<std::vector<int>> SearchViewColumnVisibility{ OptionsSearch, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> SearchViewColumnWidths{ OptionsSearch, L"ColumnWidths" };
    inline static Setting<std::wstring> SearchHistory{ OptionsSearch, L"SearchHistory" };
    inline static Setting<std::wstring> SearchOwner{ OptionsSearch, L"SearchOwner" };
    inline static Setting<std::wstring> SearchPhysicalMaximum{ OptionsSearch, L"SearchPhysicalMaximum" };
    inline static Setting<std::wstring> SearchPhysicalMinimum{ OptionsSearch, L"SearchPhysicalMinimum" };
    inline static Setting<std::wstring> SearchSizeMaximum{ OptionsSearch, L"SearchSizeMaximum" };
    inline static Setting<std::wstring> SearchSizeMinimum{ OptionsSearch, L"SearchSizeMinimum" };
    inline static Setting<std::wstring> SearchTerm{ OptionsSearch, L"SearchTerm" };

    inline static Setting<bool> WatcherAutoScroll{ OptionsWatcher, L"AutoScroll", true };
    inline static Setting<std::vector<int>> WatcherColumnOrder{ OptionsWatcher, L"ColumnOrder" };
    inline static Setting<std::vector<int>> WatcherColumnVisibility{ OptionsWatcher, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> WatcherColumnWidths{ OptionsWatcher, L"ColumnWidths" };

    inline static Setting<COLORREF> PermsColor[PERMSRULECOUNT] =
    {
        { OptionsPerms, L"Color0", RGB(200, 0, 0) },
        { OptionsPerms, L"Color1", RGB(200, 100, 0) },
        { OptionsPerms, L"Color2", RGB(0, 100, 200) },
        { OptionsPerms, L"Color3", RGB(0, 150, 0) },
        { OptionsPerms, L"Color4", RGB(150, 0, 200) }
    };
    // Level values are 0 (any) or 1 + PERMSLEVEL enumeration value (excluding Special)
    inline static Setting<int> PermsColorLevel[PERMSRULECOUNT] =
    {
        { OptionsPerms, L"ColorLevel0", 0, 0, 5 },
        { OptionsPerms, L"ColorLevel1", 0, 0, 5 },
        { OptionsPerms, L"ColorLevel2", 0, 0, 5 },
        { OptionsPerms, L"ColorLevel3", 0, 0, 5 },
        { OptionsPerms, L"ColorLevel4", 0, 0, 5 }
    };
    inline static Setting<std::vector<int>> PermsViewColumnOrder{ OptionsPerms, L"ColumnOrder" };
    inline static Setting<std::vector<int>> PermsViewColumnVisibility{ OptionsPerms, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> PermsViewColumnWidths{ OptionsPerms, L"ColumnWidths" };
    inline static Setting<std::wstring> PermsColorAccount[PERMSRULECOUNT] =
    {
        { OptionsPerms, L"ColorAccount0", L"" },
        { OptionsPerms, L"ColorAccount1", L"" },
        { OptionsPerms, L"ColorAccount2", L"" },
        { OptionsPerms, L"ColorAccount3", L"" },
        { OptionsPerms, L"ColorAccount4", L"" }
    };
    inline static Setting<std::wstring> PermsExcludeRegex{ OptionsPerms, L"ExcludeRegex", L"" };

    inline static Setting<int> FolderHistoryCount{ OptionsDriveSelect, L"FolderHistoryCount", 10, 0, 100, IntegerBind(IDC_FOLDER_HISTORY_COUNT, { SettingCategory::Performance, IDS_PAGE_ADVANCED_FOLDER_HISTORY }) };
    inline static Setting<int> SelectCloudProvider{ OptionsDriveSelect, L"SelectCloudProvider", 0, 0, 2 };
    inline static Setting<int> SelectDrivesRadio{ OptionsDriveSelect, L"SelectDrivesRadio", 0, 0, 2 };
    inline static Setting<RECT> CloudSelectWindowRect{ OptionsDriveSelect, L"CloudConnectionsRect" };
    inline static Setting<RECT> DriveSelectWindowRect{ OptionsDriveSelect, L"WindowRect" };
    inline static Setting<std::vector<int>> DriveListColumnOrder{ OptionsDriveSelect, L"ColumnOrder" };
    inline static Setting<std::vector<int>> DriveListColumnVisibility{ OptionsDriveSelect, L"ColumnVisibility" };
    inline static Setting<std::vector<int>> DriveListColumnWidths{ OptionsDriveSelect, L"ColumnWidths" };
    inline static Setting<std::vector<std::wstring>> SelectDrivesCloud{ OptionsDriveSelect, L"SelectDrivesCloud" };
    inline static Setting<std::vector<std::wstring>> SelectDrivesDrives{ OptionsDriveSelect, L"SelectDrivesDrives" };
    inline static Setting<std::vector<std::wstring>> SelectDrivesFolder{ OptionsDriveSelect, L"SelectDrivesFolder" };
    inline static Setting<std::wstring> FilteringExcludeDirs{ OptionsDriveSelect, L"FilteringExcludeDirs", {}, TextBind(IDC_FILTERING_EXCLUDE_DIRS) };
    inline static Setting<std::wstring> FilteringExcludeFiles{ OptionsDriveSelect, L"FilteringExcludeFiles", {}, TextBind(IDC_FILTERING_EXCLUDE_FILES) };
    inline static Setting<std::wstring> FilteringIncludeDirs{ OptionsDriveSelect, L"FilteringIncludeDirs", {}, TextBind(IDC_FILTERING_INCLUDE_DIRS) };
    inline static Setting<std::wstring> FilteringIncludeFiles{ OptionsDriveSelect, L"FilteringIncludeFiles", {}, TextBind(IDC_FILTERING_INCLUDE_FILES) };

    inline static CTreeMap::Options TreeMapOptions;
    inline static std::vector<USERDEFINEDCLEANUP> UserDefinedCleanups;

    static void SanitizeRect(RECT& rect);
    static bool IsColumnVisible(const std::vector<int>& visibility, int subitem) noexcept;
    static void SetColumnVisible(std::vector<int>& visibility, int subitem, bool visible);
    static void LoadAppSettings();
    static void RescaleFontDependentState(int oldPercent, int newPercent);
    static void PreProcessPersistedSettings();
    static void PostProcessPersistedSettings();
    static void SetUserDefinedCleanups(const std::vector<USERDEFINEDCLEANUP>& cleanups);
    static void SetTreeMapOptions(const CTreeMap::Options& options, bool notify = true);
    static void SaveCustomTreeMapPreset(const CTreeMap::Options& options);
    static std::optional<CTreeMap::Options> GetCustomTreeMapPreset();

    static LCID GetLocaleForFormatting();
};
