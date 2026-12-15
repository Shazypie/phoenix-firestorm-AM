/**
 * @file fsfloaterinventoryduplicates.cpp
 * @brief Finds duplicate items and folders in the agent's inventory
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "fsfloaterinventoryduplicates.h"

#include "llbutton.h"
#include "llcheckboxctrl.h"
#include "llcombobox.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llinventorypanel.h"
#include "llinventorytype.h"
#include "llscrolllistctrl.h"
#include "lltextbox.h"
#include "llviewerinventory.h"

#include <algorithm>
#include <map>

namespace
{
    struct Candidate
    {
        LLUUID  id;
        time_t  created = 0;
    };

    std::string normalized_name(std::string name)
    {
        LLStringUtil::trim(name);
        LLStringUtil::toLower(name);
        return name;
    }

    std::string type_label(const LLInventoryItem* item)
    {
        std::string label = LLInventoryType::lookupHumanReadable(item->getInventoryType());
        if (!label.empty())
        {
            label[0] = (char)toupper((unsigned char)label[0]);
        }
        return label;
    }
}

FSFloaterInventoryDuplicates::FSFloaterInventoryDuplicates(const LLSD& key)
    : LLFloater(key)
{
}

bool FSFloaterInventoryDuplicates::postBuild()
{
    mResultList = getChild<LLScrollListCtrl>("result_list");
    mMatchCombo = getChild<LLComboBox>("match_combo");
    mSameFolderCheck = getChild<LLCheckBoxCtrl>("same_folder_check");
    mStatusText = getChild<LLTextBox>("status_text");
    mShowBtn = getChild<LLButton>("show_btn");
    mTrashBtn = getChild<LLButton>("trash_btn");

    mResultList->setCommitOnSelectionChange(true);
    mResultList->setCommitCallback([this](LLUICtrl*, const LLSD&) { onSelectionChanged(); });
    mResultList->setDoubleClickCallback([this]() { onShowSelected(); });

    getChild<LLButton>("find_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    getChild<LLButton>("select_extras_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onSelectExtras(); });
    mShowBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { onShowSelected(); });
    mTrashBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { onTrashSelected(); });
    mMatchCombo->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    mSameFolderCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });

    onSelectionChanged();
    return true;
}

void FSFloaterInventoryDuplicates::onOpen(const LLSD& key)
{
    findDuplicates();
}

void FSFloaterInventoryDuplicates::findDuplicates()
{
    mResultList->deleteAllItems();
    mGroups.clear();

    const LLUUID root_id = gInventory.getRootFolderID();
    if (root_id.isNull())
    {
        mStatusText->setText(getString("inventory_not_ready"));
        onSelectionChanged();
        return;
    }

    LLInventoryModelBackgroundFetch& fetch = LLInventoryModelBackgroundFetch::instance();
    const bool fully_loaded = fetch.isEverythingFetched();
    if (!fully_loaded)
    {
        fetch.start();
    }

    const bool match_contents = mMatchCombo->getValue().asString() == "contents";
    const bool same_folder_only = mSameFolderCheck->get();

    // Folders whose contents are not the user's own copies: outfit links and listings.
    std::vector<LLUUID> skipped_roots;
    for (LLFolderType::EType type : { LLFolderType::FT_CURRENT_OUTFIT, LLFolderType::FT_MARKETPLACE_LISTINGS })
    {
        const LLUUID id = gInventory.findCategoryUUIDForType(type);
        if (id.notNull())
        {
            skipped_roots.push_back(id);
        }
    }
    auto is_skipped = [&skipped_roots](const LLUUID& id)
    {
        for (const LLUUID& skipped : skipped_roots)
        {
            if (id == skipped || gInventory.isObjectDescendentOf(id, skipped))
            {
                return true;
            }
        }
        return false;
    };

    LLInventoryModel::cat_array_t cats;
    LLInventoryModel::item_array_t items;
    gInventory.collectDescendents(root_id, cats, items, LLInventoryModel::EXCLUDE_TRASH);

    std::map<std::string, std::vector<Candidate>> buckets;

    // Folders count as duplicates only next to each other: the same name under the same parent.
    for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
    {
        if (!cat || is_skipped(cat->getUUID()))
        {
            continue;
        }
        const std::string key = "folder|" + cat->getParentUUID().asString() + "|" + normalized_name(cat->getName());
        buckets[key].push_back({ cat->getUUID(), 0 });
    }

    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        if (!item || item->getIsLinkType() || is_skipped(item->getUUID()))
        {
            continue;
        }
        std::string key;
        if (match_contents)
        {
            // The asset ID is only known for items the user may see inside.
            const LLUUID asset_id = item->getAssetUUID();
            if (asset_id.isNull())
            {
                continue;
            }
            key = "asset|" + asset_id.asString();
        }
        else
        {
            key = "item|" + std::to_string((S32)item->getInventoryType()) + "|" + normalized_name(item->getName());
        }
        if (same_folder_only)
        {
            key += "|" + item->getParentUUID().asString();
        }
        buckets[key].push_back({ item->getUUID(), item->getCreationDate() });
    }

    std::string date_format = getString("DateFormatString");
    S32 duplicate_count = 0;
    for (auto& [key, candidates] : buckets)
    {
        if (candidates.size() < 2)
        {
            continue;
        }
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate& a, const Candidate& b) { return a.created < b.created; });

        const S32 group_number = (S32)mGroups.size() + 1;
        std::vector<LLUUID>& group = mGroups.emplace_back();
        for (const Candidate& candidate : candidates)
        {
            const LLInventoryObject* obj = gInventory.getObject(candidate.id);
            if (!obj)
            {
                continue;
            }
            group.push_back(candidate.id);

            const LLInventoryItem* item = gInventory.getItem(candidate.id);
            std::string created;
            if (item && candidate.created > 0)
            {
                created = date_format;
                LLSD substitution;
                substitution["datetime"] = (S32)candidate.created;
                LLStringUtil::format(created, substitution);
            }

            // Sort keys keep each group together and its oldest copy first.
            char group_sort[32];
            snprintf(group_sort, sizeof(group_sort), "%08d-%020lld", group_number, (long long)candidate.created);

            LLSD row;
            row["value"] = candidate.id;
            row["columns"][0]["column"] = "group";
            row["columns"][0]["value"] = std::to_string(group_number);
            row["columns"][1]["column"] = "name";
            row["columns"][1]["value"] = obj->getName();
            row["columns"][2]["column"] = "type";
            row["columns"][2]["value"] = item ? type_label(item) : getString("folder_type");
            row["columns"][3]["column"] = "location";
            row["columns"][3]["value"] = make_inventory_path(obj->getParentUUID());
            row["columns"][4]["column"] = "created";
            row["columns"][4]["value"] = created;
            row["columns"][5]["column"] = "group_sort";
            row["columns"][5]["value"] = std::string(group_sort);
            mResultList->addElement(row);
        }
        duplicate_count += (S32)group.size() - 1;
    }
    mResultList->sortByColumn("group_sort", true);

    LLStringUtil::format_map_t args;
    args["[GROUPS]"] = llformat("%d", (S32)mGroups.size());
    args["[EXTRAS]"] = llformat("%d", duplicate_count);
    std::string status = getString(mGroups.empty() ? "status_none" : "status_found", args);
    if (!fully_loaded)
    {
        status += " " + getString("still_loading");
    }
    mStatusText->setText(status);
    onSelectionChanged();
}

void FSFloaterInventoryDuplicates::onSelectionChanged()
{
    const S32 selected = mResultList->getNumSelected();
    mShowBtn->setEnabled(selected == 1);
    mTrashBtn->setEnabled(selected > 0);
}

void FSFloaterInventoryDuplicates::onShowSelected()
{
    const LLUUID id = mResultList->getSelectedValue().asUUID();
    if (id.notNull())
    {
        LLInventoryPanel::openInventoryPanelAndSetSelection(true, id, true);
    }
}

void FSFloaterInventoryDuplicates::onSelectExtras()
{
    mResultList->deselectAllItems(true);
    for (const std::vector<LLUUID>& group : mGroups)
    {
        // Keep the oldest copy; select the rest.
        for (size_t i = 1; i < group.size(); ++i)
        {
            mResultList->setSelectedByValue(group[i], true);
        }
    }
    onSelectionChanged();
}

void FSFloaterInventoryDuplicates::onTrashSelected()
{
    S32 trashed = 0;
    S32 kept = 0;
    for (LLScrollListItem* row : mResultList->getAllSelected())
    {
        const LLUUID id = row->getValue().asUUID();
        if (gInventory.getCategory(id))
        {
            if (get_is_category_removable(&gInventory, id))
            {
                gInventory.removeCategory(id);
                ++trashed;
            }
            else
            {
                ++kept;
            }
        }
        else if (gInventory.getItem(id))
        {
            // Worn items stay put.
            if (get_is_item_removable(&gInventory, id, true))
            {
                gInventory.removeItem(id);
                ++trashed;
            }
            else
            {
                ++kept;
            }
        }
    }

    findDuplicates();

    LLStringUtil::format_map_t args;
    args["[TRASHED]"] = llformat("%d", trashed);
    args["[KEPT]"] = llformat("%d", kept);
    mStatusText->setText(getString(kept > 0 ? "trashed_some_kept" : "trashed", args) + " " + mStatusText->getText());
}
