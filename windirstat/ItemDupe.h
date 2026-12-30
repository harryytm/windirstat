// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

#include "pch.h"
#include "ItemWrapperNode.h"

// Columns
using ITEMDUPCOLUMNS = enum : std::uint8_t
{
    COL_ITEMDUP_NAME,
    COL_ITEMDUP_ITEMS,
    COL_ITEMDUP_SIZE_PHYSICAL,
    COL_ITEMDUP_SIZE_LOGICAL,
    COL_ITEMDUP_LAST_CHANGE,
    COL_ITEMDUP_PERCENT
};

class CItemDupe final : public CItemWrapperNode<CItemDupe>
{
public:
    enum class NodeKind : std::uint8_t { Root, HashGroup, HashFile, Folder, FolderFile };

private:
    std::wstring m_hashString;
    mutable std::wstring m_caption;
    ULONGLONG m_sizePhysical = 0;
    ULONGLONG m_sizeLogical = 0;
    ULONG m_dupFiles = 0;
    NodeKind m_kind = NodeKind::Root;
    bool m_sampled = false;
    bool m_cached = false;
    mutable bool m_captionDirty = true;
    std::pair<ULONGLONG, ULONGLONG> GetDuplicateFraction() const;

public:
    CItemDupe(const CItemDupe&) = delete;
    CItemDupe(CItemDupe&&) = delete;
    CItemDupe& operator=(const CItemDupe&) = delete;
    CItemDupe& operator=(CItemDupe&&) = delete;
    CItemDupe() = default;
    CItemDupe(const std::vector<BYTE> & hash, bool sampled = false, bool cached = false);
    explicit CItemDupe(CItem* item, NodeKind kind = NodeKind::HashFile) : CItemWrapperNode(item), m_kind(kind) {}

    // Inherited Overrides
    std::wstring GetText(int subitem) const override;
    int CompareSibling(const CTreeListItem* tlib, int subitem) const override;
    HICON GetIcon() override;

    NodeKind GetKind() const { return m_kind; }
    bool IsFolderNode() const { return m_kind == NodeKind::Folder; }
    bool IsFullyDuplicated() const;
    std::wstring_view GetHash() const noexcept { return m_hashString; }
    bool IsSampled() const { return m_sampled; }
    bool IsCached() const { return m_cached; }
    void SetCached(const bool cached) { m_cached = cached; m_captionDirty = true; }
    std::wstring GetHashAndExtensions() const;
    const std::vector<CItemDupe*>& GetChildren() const { return m_children; }
    void RecalculatePhysicalSize();
    void AddFolderStats(ULONGLONG logicalSize, ULONGLONG physicalSize)
    {
        ++m_dupFiles;
        m_sizeLogical += logicalSize;
        m_sizePhysical += physicalSize;
    }
    void AttachFolderChild(CItemDupe* child) { child->SetParent(this); m_children.push_back(child); }
    void AddDupeItemChildren(std::span<CItemDupe* const> children, bool publishVisible = true);
    void RemoveDupeItemChildren(const std::unordered_set<const CTreeListItem*>& children);
};
