// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "ItemDupe.h"
#include "FileDupeControl.h"
#include "Filtering.h"

CItemDupe::CItemDupe(const std::vector<BYTE>& hash, const bool sampled) :
    m_hashString(FormatHex(hash, false)), m_kind(NodeKind::HashGroup), m_sampled(sampled)
{
}

static constexpr std::array columns{ COL_NAME, COL_ITEMS, COL_SIZE_PHYSICAL, COL_SIZE_LOGICAL, COL_LAST_CHANGE };

std::wstring CItemDupe::GetText(const int subitem) const
{
    // Root node
    if (m_kind == NodeKind::Root)
        return subitem == COL_ITEMDUP_NAME ? Localization::Lookup(IDS_DUPLICATE_FILES) : std::wstring{};

    if (m_kind == NodeKind::HashFile)
    {
        if (subitem == COL_ITEMDUP_SIZE_LOGICAL) return FormatBytes(m_item->GetSizeLogical());
        return GetLinkedText(subitem, columns);
    }

    if (m_kind == NodeKind::FolderFile)
        return subitem == COL_ITEMDUP_NAME ? m_item->GetText(COL_NAME) : GetLinkedText(subitem, columns);

    if (m_kind == NodeKind::Folder)
    {
        if (subitem == COL_ITEMDUP_NAME) return m_item->GetText(COL_NAME);
        if (subitem == COL_ITEMDUP_ITEMS) return FormatCount(m_dupFiles);
        if (subitem == COL_ITEMDUP_SIZE_PHYSICAL) return FormatBytes(m_sizePhysical);
        if (subitem == COL_ITEMDUP_SIZE_LOGICAL) return FormatBytes(m_sizeLogical);
        if (subitem == COL_ITEMDUP_LAST_CHANGE) return m_item->GetText(COL_LAST_CHANGE);
        return {};
    }

    // Hash groups display the combined sizes and file count.
    if (subitem == COL_ITEMDUP_NAME) return GetHashAndExtensions();
    if (subitem == COL_ITEMDUP_SIZE_PHYSICAL) return FormatBytes(m_sizePhysical);
    if (subitem == COL_ITEMDUP_SIZE_LOGICAL) return FormatBytes(m_sizeLogical);
    if (subitem == COL_ITEMDUP_ITEMS) return FormatCount(GetChildren().size());
    return {};
}

int CItemDupe::CompareSibling(const CTreeListItem* tlib, const int subitem) const
{
    // Root node
    if (m_kind == NodeKind::Root) return 0;

    if (m_kind == NodeKind::HashFile) return CompareLinked(tlib, subitem, columns);

    const auto* other = static_cast<const CItemDupe*>(tlib);
    if (m_kind == NodeKind::Folder || m_kind == NodeKind::FolderFile)
    {
        if (COptions::GroupFoldersBeforeFiles && IsFolderNode() != other->IsFolderNode())
            return IsFolderNode() ? -2 : 2;
        if (subitem == COL_ITEMDUP_NAME) return m_item->CompareSibling(other->m_item, COL_NAME);
        if (subitem == COL_ITEMDUP_ITEMS) return usignum(IsFolderNode() ? m_dupFiles : 1ul, other->IsFolderNode() ? other->m_dupFiles : 1ul);
        if (subitem == COL_ITEMDUP_SIZE_PHYSICAL)
            return usignum(IsFolderNode() ? m_sizePhysical : m_item->GetSizePhysicalRaw(),
                other->IsFolderNode() ? other->m_sizePhysical : other->m_item->GetSizePhysicalRaw());
        if (subitem == COL_ITEMDUP_SIZE_LOGICAL)
            return usignum(IsFolderNode() ? m_sizeLogical : m_item->GetSizeLogical(),
                other->IsFolderNode() ? other->m_sizeLogical : other->m_item->GetSizeLogical());
        if (subitem == COL_ITEMDUP_LAST_CHANGE) return m_item->CompareSibling(other->m_item, COL_LAST_CHANGE);
        return 0;
    }

    // Hash groups compare their aggregate values. The sort direction expects -1, 0, or 1.
    if (subitem == COL_ITEMDUP_NAME) return signum(m_hashString.compare(other->m_hashString));
    if (subitem == COL_ITEMDUP_SIZE_PHYSICAL) return usignum(m_sizePhysical, other->m_sizePhysical);
    if (subitem == COL_ITEMDUP_SIZE_LOGICAL) return usignum(m_sizeLogical, other->m_sizeLogical);
    if (subitem == COL_ITEMDUP_ITEMS) return usignum(m_children.size(), other->m_children.size());
    return 0;
}

HICON CItemDupe::GetIcon()
{
    // Group rows use the duplicate icon even before they become visible.
    const auto icon = GetIconHandler()->GetDupesImage();
    return m_item == nullptr || GetViewState() == nullptr ? icon : GetWrapperIcon(icon);
}

static std::wstring FormatDupeCaption(const bool sampled, const std::wstring& caption)
{
    return sampled ? std::format(L"{}: {}", Localization::Lookup(IDS_PROBABLE_DUPLICATES), caption) : caption;
}

std::wstring CItemDupe::GetHashAndExtensions() const
{
    if (!m_captionDirty) return FormatDupeCaption(m_sampled, m_caption);

    // Create set of unique extensions
    std::unordered_set<std::wstring> extensionsSet;
    for (const auto& child : m_children)
    {
        auto extension = child->m_item->GetExtension();
        if (extension.empty()) extension = L".???";
        extensionsSet.insert(std::move(extension));
    }

    // Limit only the comma-separated extension list, leaving the full hash visible.
    m_caption = m_hashString + L" (";
    constexpr std::wstring_view separator = L", ";
    const auto start = m_caption.size();
    for (const auto& extension : extensionsSet)
    {
        const size_t length = m_caption.size() - start;
        const size_t extra = length == 0 ? 0 : separator.size();
        if (length + extra + extension.size() > 128) break;
        if (length != 0) m_caption += separator;
        m_caption += extension;
    }
    m_caption += L')';
    m_captionDirty = false;
    return FormatDupeCaption(m_sampled, m_caption);
}

void CItemDupe::AddDupeItemChildren(std::span<CItemDupe* const> children)
{
    if (children.empty()) return;

    std::scoped_lock guard(m_protect);

    // Adjust parent item sizes
    for (CItemDupe* child : children)
    {
        if (const auto* childItem = child->GetLinkedItem())
        {
            m_sizeLogical += childItem->GetSizeLogical();
            m_sizePhysical += childItem->GetSizePhysicalRaw();
        }
        child->SetParent(this);
    }

    m_children.append_range(children);
    m_captionDirty = true;
    if (!IsVisible() || !IsExpanded()) return;

    // Publish visible rows with a single list insertion.
    const std::vector<CTreeListItem*> rows(children.begin(), children.end());
    CFileDupeControl::Get()->OnChildrenAdded(this, rows);
}

void CItemDupe::RecalculatePhysicalSize()
{
    m_sizePhysical = 0;
    for (auto* child : m_children) m_sizePhysical += child->GetLinkedItem()->GetSizePhysicalRaw();
}

bool CItemDupe::IsFullyDuplicated() const
{
    // Require a complete, unfiltered subtree so hidden or skipped files are never silently deleted.
    if (!IsFolderNode() || m_item == nullptr || !m_item->IsDone() || m_item->IsTypeOrFlag(ITF_SCANERROR)) return false;
    if (CFiltering::IsFilterActive() || COptions::ExcludeHiddenDirectory || COptions::ExcludeHiddenFile ||
        COptions::ExcludeProtectedDirectory || COptions::ExcludeProtectedFile || COptions::ExcludeDropboxIgnored)
        return false;
    if (m_item->GetFilesCount() == 0 || m_dupFiles < m_item->GetFilesCount()) return false;
    if (m_item->IsOpaqueDirectory() || m_item->IsWslRoot()) return false;
    std::vector<const CItem*> stack{ m_item };
    while (!stack.empty())
    {
        const CItem* cur = stack.back();
        stack.pop_back();
        if (cur->IsLeaf()) continue;
        for (const CItem* child : cur->GetChildren())
        {
            if (child->IsTypeOrFlag(IT_FILE)) continue;
            if (child->IsOpaqueDirectory() || child->IsWslRoot()) return false;
            stack.push_back(child);
        }
    }
    return true;
}

void CItemDupe::RemoveDupeItemChildren(const std::unordered_set<const CTreeListItem*>& children)
{
    // The control detaches all affected rows before pruning groups and their children.
    std::scoped_lock guard(m_protect);
    std::erase_if(m_children, [&](CItemDupe* child)
    {
        if (!children.contains(child)) return false;
        if (const auto* childItem = child->GetLinkedItem())
        {
            m_sizeLogical -= childItem->GetSizeLogical();
            m_sizePhysical -= childItem->GetSizePhysicalRaw();
        }
        delete child;
        m_captionDirty = true;
        return true;
    });
}
