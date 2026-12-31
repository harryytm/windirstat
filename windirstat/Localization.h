// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"

struct string_hash {
    using is_transparent = void;
    size_t operator()(const std::wstring_view txt) const { return std::hash<std::wstring_view>{}(txt); }
};

class Localization final
{
public:
    using StringMap = std::unordered_map<std::wstring, std::wstring, string_hash, std::equal_to<>>;
    struct Bundle
    {
        StringMap strings;
        std::array<std::wstring, 5> sizeUnitsBin;
        std::array<std::wstring, 5> sizeUnitsDec;
        LANGID language = MAKELANGID(LANG_ENGLISH, SUBLANG_NEUTRAL);
        bool rightToLeft = false;
    };

private:
    static std::atomic<const Bundle*> m_active;
    static std::atomic<uint32_t> m_generation;
    static const Bundle& Active() noexcept;
    static const std::wstring& LookupIn(const StringMap& map, std::wstring_view name);
    static const std::wstring& GetResourceData();
    static bool CrackStrings(StringMap& map, std::wstring_view data);
    static bool LoadFile(StringMap& map, const std::wstring& file);
    static void Publish(std::unique_ptr<Bundle> bundle);
    static void UpdateWindowText(WindowRef wnd);
    static std::wstring FormatImpl(std::wstring_view format, std::wformat_args args);

    static const std::wstring* FindLabel(const std::wstring_view name)
    {
        if (!name.starts_with(L"ID")) return nullptr;
        const auto& map = Active().strings;
        const auto it = map.find(name);
        assert(it != map.end());
        return it == map.end() ? nullptr : &it->second;
    }

public:
    static const std::wstring& Lookup(const std::wstring_view name)
    {
        return LookupIn(Active().strings, name);
    }

    static const std::array<std::wstring, 5>& GetSizeUnits(const bool binary) noexcept
    {
        return binary ? Active().sizeUnitsBin : Active().sizeUnitsDec;
    }

    template<const std::wstring_view& Id, wchar_t Sep>
    static const std::vector<std::wstring>& LookupSplit()
    {
        thread_local uint32_t cachedGen = 0;
        thread_local std::vector<std::wstring> parts;
        if (const uint32_t gen = GetGeneration(); cachedGen != gen)
        {
            parts = SplitString(Lookup(Id), Sep);
            cachedGen = gen;
        }
        return parts;
    }

    static std::wstring LookupNeutral(const UINT res)
    {
        return LoadResourceString(res, MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL));
    }

    template <typename... Args>
    static std::wstring Format(const std::wstring_view format, const Args&... args)
    {
        return FormatImpl(format, std::make_wformat_args(args...));
    }

    static bool IsRightToLeft() noexcept { return Active().rightToLeft; }
    static LANGID GetLoadedLanguage() noexcept { return Active().language; }
    static LANGID ResolveLanguage(LANGID language);
    static uint32_t GetGeneration() noexcept { return m_generation.load(std::memory_order_acquire); }
    static void UpdateMenu(MenuRef menu);
    static std::wstring TabLabel(std::wstring_view name);
    static void UpdateDialogs(const WindowRef& wnd);
    static bool LoadResource(LANGID language);
    static std::wstring ConvertToWideString(std::string_view text);
    static std::set<LANGID> GetLanguageList();
};
