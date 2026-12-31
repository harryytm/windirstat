// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "FinderBasic.h"

static const Localization::Bundle s_emptyBundle;
static std::mutex s_retiredMutex;
static std::vector<std::unique_ptr<Localization::Bundle>> s_retiredBundles;

std::atomic<const Localization::Bundle*> Localization::m_active{ &s_emptyBundle };
std::atomic<uint32_t> Localization::m_generation{ 1 };

const Localization::Bundle& Localization::Active() noexcept
{
    return *m_active.load(std::memory_order_acquire);
}

const std::wstring& Localization::LookupIn(const StringMap& map, const std::wstring_view name)
{
    static const std::wstring empty;
    const auto it = map.find(name);
    return it != map.end() ? it->second : empty;
}

void Localization::Publish(std::unique_ptr<Bundle> bundle)
{
    bundle->sizeUnitsBin = {
        LookupIn(bundle->strings, IDS_SPEC_BYTES),
        LookupIn(bundle->strings, IDS_SPEC_KiB),
        LookupIn(bundle->strings, IDS_SPEC_MiB),
        LookupIn(bundle->strings, IDS_SPEC_GiB),
        LookupIn(bundle->strings, IDS_SPEC_TiB),
    };
    bundle->sizeUnitsDec = {
        LookupIn(bundle->strings, IDS_SPEC_BYTES),
        LookupIn(bundle->strings, IDS_SPEC_KB),
        LookupIn(bundle->strings, IDS_SPEC_MB),
        LookupIn(bundle->strings, IDS_SPEC_GB),
        LookupIn(bundle->strings, IDS_SPEC_TB),
    };
    const Bundle* raw = bundle.get();
    {
        const std::lock_guard lock(s_retiredMutex);
        s_retiredBundles.push_back(std::move(bundle));
    }
    m_active.store(raw, std::memory_order_release);
    m_generation.fetch_add(1, std::memory_order_release);
}

std::wstring Localization::FormatImpl(const std::wstring_view format, const std::wformat_args args)
{
    const auto& formatString = Lookup(format);
    try
    {
        return std::vformat(formatString, args);
    }
    catch (const std::format_error&)
    {
        // Return the raw format string if formatting fails (e.g., malformed custom translation).
        return formatString;
    }
}

const std::wstring& Localization::GetResourceData()
{
    // Prefix a newline so the first section also starts with "\n[".
    static const std::wstring data = L"\n" + GetTextResource(IDR_LANGS);
    return data;
}

bool Localization::CrackStrings(StringMap& map, const std::wstring_view data)
{
    // Read the data line by line
    bool loaded = false;
    for (const auto range : std::views::split(data, L'\n'))
    {
        // Parse the string after the first equals
        std::wstring line(std::from_range, range);
        std::erase(line, L'\r');
        ReplaceString(line, L"\\n", L"\n");
        ReplaceString(line, L"\\t", L"\t");
        const auto separator = line.find(wds::chrEqual);
        if (separator == line.npos) continue;
        map[line.substr(0, separator)].assign(line, separator + 1);
        loaded = true;
    }
    return loaded;
}

std::set<LANGID> Localization::GetLanguageList()
{
    // Collect the section names from the combined language resource
    std::set<std::wstring> uniqueLangs;
    const std::wstring& data = GetResourceData();
    for (size_t pos = data.find(L"\n["); pos != std::wstring::npos; pos = data.find(L"\n[", pos + 1))
    {
        const auto start = pos + 2;
        uniqueLangs.emplace(data, start, data.find(L']', start) - start);
    }

    // Also check for external language files
    FinderBasic finder;
    for (bool b = finder.FindFile(GetAppFolder(), L"lang_*.txt"); b; b = finder.FindNext())
    {
        const auto name = finder.GetFileName().substr(5);
        uniqueLangs.emplace(name.substr(0, name.find(L'.')));
    }

    // Convert to langids
    std::set<LANGID> results;
    for (const auto& lang : uniqueLangs)
    {
        const LCID lcid = LocaleNameToLCID(lang.c_str(), LOCALE_ALLOW_NEUTRAL_NAMES);
        if (lcid == LOCALE_NEUTRAL || lcid == LOCALE_CUSTOM_UNSPECIFIED) continue;
        results.emplace(LANGIDFROMLCID(lcid));
    }

    return results;
}

static LANGID LookupSupportedTag(const wchar_t* name, const std::set<LANGID>& languages)
{
    const LCID lcid = LocaleNameToLCID(name, LOCALE_ALLOW_NEUTRAL_NAMES);
    if (lcid == LOCALE_NEUTRAL || lcid == LOCALE_CUSTOM_UNSPECIFIED) return 0;
    const LANGID lang = LANGIDFROMLCID(lcid);
    return languages.contains(lang) ? lang : 0;
}

static LANGID MatchSupportedTag(const wchar_t* tag, const std::set<LANGID>& languages)
{
    if (const LANGID exact = LookupSupportedTag(tag, languages); exact != 0) return exact;
    const std::wstring_view view(tag);
    if (const size_t dash = view.find(L'-'); dash != view.npos)
        return LookupSupportedTag(std::wstring(view.substr(0, dash)).c_str(), languages);
    return 0;
}

LANGID Localization::ResolveLanguage(const LANGID language)
{
    const auto languages = GetLanguageList();
    if (language != 0 && languages.contains(language)) return language;

    // Windows 8/10/11 "Preferred languages" (Apps & websites), matching GlobalizationPreferences.Languages.
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, LR"(Control Panel\International\User Profile)", L"Languages",
        RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &bytes) == ERROR_SUCCESS && bytes > sizeof(wchar_t))
    {
        std::wstring buffer(bytes / sizeof(wchar_t) + 2, L'\0');
        if (RegGetValueW(HKEY_CURRENT_USER, LR"(Control Panel\International\User Profile)", L"Languages",
            RRF_RT_REG_MULTI_SZ, nullptr, buffer.data(), &bytes) == ERROR_SUCCESS)
        {
            for (const wchar_t* tag = buffer.c_str(); *tag != L'\0'; tag += wcslen(tag) + 1)
                if (const LANGID match = MatchSupportedTag(tag, languages); match != 0) return match;
        }
    }

    // Windows 7 fallback: MUI preferred UI languages, then active UI language, then English.
    ULONG count = 0;
    ULONG size = 0;
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) && size > 1)
    {
        std::wstring buffer(size, L'\0');
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &size))
        {
            for (const wchar_t* tag = buffer.c_str(); *tag != L'\0'; tag += wcslen(tag) + 1)
                if (const LANGID match = MatchSupportedTag(tag, languages); match != 0) return match;
        }
    }

    if (const std::wstring uiName = GetLocaleString(LOCALE_SNAME, GetUserDefaultUILanguage()); !uiName.empty())
        if (const LANGID match = MatchSupportedTag(uiName.c_str(), languages); match != 0) return match;
    return MAKELANGID(LANG_ENGLISH, SUBLANG_NEUTRAL);
}

bool Localization::LoadResource(const LANGID language)
{
    const LANGID resolved = language == 0 ? ResolveLanguage(0) : language;
    const LCID lcid = MAKELCID(resolved, SORT_DEFAULT);
    auto bundle = std::make_unique<Bundle>();
    bundle->strings.reserve(Active().strings.empty() ? 800 : Active().strings.size());

    // Parse a "[language]" section of the combined resource up to the next section
    bool englishLoaded = false;
    const auto crackSection = [&](const std::wstring& name)
    {
        if (englishLoaded && name == L"en") return true;
        const std::wstring_view data = GetResourceData();
        const std::wstring header = L"\n[" + name + L"]";
        const size_t start = data.find(header);
        if (start == data.npos) return false;
        const auto body = start + header.size();
        return CrackStrings(bundle->strings, data.substr(body, data.find(L"\n[", body) - body));
    };

    // Load English strings first as a baseline fallback
    englishLoaded = crackSection(L"en");
    bool loaded = true;
    if (GetLocaleInfo(lcid, LOCALE_SLANGUAGE, nullptr, 0) != 0)
    {
        // External translations take precedence. Within each source prefer the full locale name.
        const std::wstring folder = GetAppFolder() + L"\\";
        const auto loadExternal = [&](const std::wstring& name)
        {
            const auto file = L"lang_" + name + L".txt";
            return FinderBasic::DoesFileExist(folder, file) && LoadFile(bundle->strings, folder + file);
        };
        const auto locale = GetLocaleString(LOCALE_SNAME, resolved);
        loaded = loadExternal(locale);
        if (!loaded)
        {
            const auto iso = GetLocaleString(LOCALE_SISO639LANGNAME, resolved);
            loaded = loadExternal(iso) || crackSection(locale) || crackSection(iso);
        }
        if (loaded)
        {
            bundle->language = resolved;
            bundle->rightToLeft = GetLocaleString(LOCALE_IREADINGLAYOUT, lcid) == L"1";
        }
    }
    Publish(std::move(bundle));
    return loaded;
}

void Localization::UpdateMenu(MenuRef menu)
{
    for (const int i : std::views::iota(0, menu.GetItemCount()))
    {
        const std::wstring text = menu.GetItemText(i);
        if (text.empty()) continue;

        if (const auto* label = FindLabel(text))
        {
            MENUITEMINFOW mi{ .cbSize = sizeof(MENUITEMINFOW), .fMask = MIIM_ID };
            menu.GetItemInfo(i, &mi);

            // Build the menu text with localized string and accelerator
            std::wstring menuText = *label;
            if (mi.wID != UINT_MAX)
            {
                const auto accel = GetAcceleratorString(mi.wID);
                if (!accel.empty()) menuText.append(L"\t").append(accel);
            }

            // Set the item text
            mi.fMask = MIIM_STRING;
            mi.dwTypeData = menuText.data();
            menu.SetItemInfo(i, &mi);
        }

        if (const auto sub = menu.GetSubMenu(i); sub != nullptr) UpdateMenu(sub);
    }
}

std::wstring Localization::TabLabel(const std::wstring_view name)
{
    if (const auto* label = FindLabel(name)) return L" " + *label + L" ";
    return std::wstring(name);
}

void Localization::UpdateWindowText(WindowRef wnd)
{
    wnd.SetFont(GetAppFont(wnd.Handle()));

    // Update window text if it's a localizable ID
    const auto* label = FindLabel(wnd.GetText());
    if (label != nullptr) wnd.SetText(*label);

    // Apply RTL reading to all buttons and only to statics with a translated label.
    std::array<WCHAR, MAX_CLASS_NAME> className{};
    GetClassNameW(wnd.Handle(), className.data(), static_cast<int>(className.size()));
    if (_wcsicmp(className.data(), WC_BUTTON) == 0 ||
        (label != nullptr && _wcsicmp(className.data(), WC_STATIC) == 0))
        wnd.ModifyStyleEx(WS_EX_RTLREADING, IsRightToLeft() ? WS_EX_RTLREADING : 0);
}

void Localization::UpdateDialogs(const WindowRef& wnd)
{
    UpdateWindowText(wnd);

    for (auto child = wnd.GetWindow(GW_CHILD); child != nullptr;
        child = child.GetWindow(GW_HWNDNEXT))
    {
        UpdateWindowText(child);
    }
}

bool Localization::LoadFile(StringMap& map, const std::wstring& file)
{
    // The UTF-8 decoder takes a signed int byte count.
    std::ifstream f(file, std::ios::binary | std::ios::ate);
    const std::streamoff size = f.tellg();
    if (size <= 0 || size > std::numeric_limits<int>::max()) return false;

    // Process the data after reading the complete file.
    std::string data(static_cast<size_t>(size), '\0');
    return f.seekg(0) && f.read(data.data(), size) && CrackStrings(map, ConvertToWideString(data));
}

std::wstring Localization::ConvertToWideString(const std::string_view text)
{
    if (text.empty()) return {};

    const int length = static_cast<int>(text.size());
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    if (required <= 0) return {};

    std::wstring out;
    out.resize_and_overwrite(static_cast<size_t>(required), [&](wchar_t* data, size_t) noexcept {
        return static_cast<size_t>(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            text.data(), length, data, required));
    });

    return out;
}
