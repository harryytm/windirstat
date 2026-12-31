// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
#include "ItemPerm.h"

constexpr bool IsGzipPath(const std::wstring_view path) noexcept
{
    constexpr std::wstring_view ext = L".gz";
    return path.size() >= ext.size() &&
        IsEqualIgnoreCase(path.substr(path.size() - ext.size()), ext);
}

constexpr bool IsStdoutPath(const std::wstring_view path) noexcept
{
    constexpr std::array<std::wstring_view, 6> targets = {
        L"-", L"stdout", L"stdout-csv", L"stdout-json", L"stdout-csv.gz", L"stdout-json.gz"
    };

    return std::ranges::any_of(targets, [path](const std::wstring_view target) noexcept {
        return IsEqualIgnoreCase(path, target);
    });
}

constexpr bool IsJsonPath(std::wstring_view path) noexcept
{
    if (IsGzipPath(path)) path.remove_suffix(3);
    if (IsEqualIgnoreCase(path, L"stdout-json")) return true;

    constexpr std::wstring_view ext = L".json";
    return path.size() >= ext.size() &&
        IsEqualIgnoreCase(path.substr(path.size() - ext.size()), ext);
}

bool SaveResults(const std::wstring& path, CItem* rootItem, CProgressDlg* pdlg = nullptr, const std::wstring& outputPipe = {});
CItem* LoadResults(const std::wstring& path, CProgressDlg* pdlg = nullptr);
bool SaveDuplicates(const std::wstring& path, const CItemDupe* rootDupe, const std::wstring& outputPipe = {});
bool SavePermissions(const std::wstring& path, std::span<const CItemPerm* const> items, const std::wstring& outputPipe = {});
