/**
 * @file fsfloaterinventoryorganizer.cpp
 * @brief Inventory Organizer: finds duplicate and demo items and folders so they can be deleted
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

#include "fsfloaterinventoryorganizer.h"

#include "llavatarname.h"
#include "llbutton.h"
#include "llcheckboxctrl.h"
#include "llcombobox.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llinventorypanel.h"
#include "llinventorytype.h"
#include "llnotificationsutil.h"
#include "llscrolllistctrl.h"
#include "llscrolllistitem.h"
#include "lltextbox.h"
#include "lltexteditor.h"
#include "llviewerinventory.h"

#include <algorithm>
#include <functional>
#include <boost/algorithm/string/join.hpp>

namespace
{
    struct Candidate
    {
        LLUUID  id;
        time_t  created = 0;
        bool    folder = false;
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

    // Short form for the list: C M T, with a dash for each permission missing.
    std::string perms_short(U32 mask)
    {
        std::string text;
        text += (mask & PERM_COPY) ? "C " : "- ";
        text += (mask & PERM_MODIFY) ? "M " : "- ";
        text += (mask & PERM_TRANSFER) ? "T" : "-";
        return text;
    }

    bool is_letter(char c)
    {
        return isalpha((unsigned char)c) != 0;
    }

    bool is_upper(char c)
    {
        return isupper((unsigned char)c) != 0;
    }

    bool is_lower(char c)
    {
        return islower((unsigned char)c) != 0;
    }

    // True if the name contains the word "demo" or "demos" in any case, on its own or
    // joined in camel case ("HairDemo", "DEMO_Hair"), but not inside a longer word such
    // as "demon" or "demolition".
    bool name_has_demo_word(const std::string& name)
    {
        std::string lower = name;
        LLStringUtil::toLower(lower);

        auto ends_word = [&](size_t end)
        {
            return end >= name.size()
                || !is_letter(name[end])
                || (is_upper(name[end]) && is_lower(name[end - 1]));
        };

        size_t pos = 0;
        while ((pos = lower.find("demo", pos)) != std::string::npos)
        {
            const bool starts_word = pos == 0
                || !is_letter(name[pos - 1])
                || (is_lower(name[pos - 1]) && is_upper(name[pos]));
            if (starts_word)
            {
                const size_t end = pos + 4;
                if (ends_word(end) || (end < lower.size() && lower[end] == 's' && ends_word(end + 1)))
                {
                    return true;
                }
            }
            ++pos;
        }
        return false;
    }

    bool has_ancestor_in(const LLUUID& id, const std::set<LLUUID>& folders)
    {
        const LLInventoryObject* obj = gInventory.getObject(id);
        LLUUID parent_id = obj ? obj->getParentUUID() : LLUUID::null;
        while (parent_id.notNull())
        {
            if (folders.count(parent_id))
            {
                return true;
            }
            const LLViewerInventoryCategory* parent = gInventory.getCategory(parent_id);
            parent_id = parent ? parent->getParentUUID() : LLUUID::null;
        }
        return false;
    }

    std::set<LLUUID> delete_permanently(const uuid_vec_t& ids, S32& deleted, S32& skipped);

    void add_column(LLSD& row, const std::string& column, const LLSD& value)
    {
        LLSD cell;
        cell["column"] = column;
        cell["value"] = value;
        row["columns"].append(cell);
    }
}

FSFloaterInventoryOrganizer::FSFloaterInventoryOrganizer(const LLSD& key)
    : LLFloater(key)
{
}

FSFloaterInventoryOrganizer::~FSFloaterInventoryOrganizer()
{
    for (auto& [id, connection] : mNameRequests)
    {
        connection.disconnect();
    }
}

bool FSFloaterInventoryOrganizer::postBuild()
{
    // Duplicates tab
    mDupList = getChild<LLScrollListCtrl>("dup_list");
    mMatchCombo = getChild<LLComboBox>("dup_match_combo");
    mSameFolderCheck = getChild<LLCheckBoxCtrl>("dup_same_folder_check");
    mIdenticalOnlyCheck = getChild<LLCheckBoxCtrl>("dup_identical_only_check");
    mDupStatus = getChild<LLTextBox>("dup_status");
    mDupDetails = getChild<LLTextEditor>("dup_details");
    mDupShowBtn = getChild<LLButton>("dup_show_btn");
    mDupDeleteBtn = getChild<LLButton>("dup_delete_btn");

    mDupDetails->setReadOnly(true);
    mDupList->setCommitOnSelectionChange(true);
    mDupList->setCommitCallback([this](LLUICtrl*, const LLSD&) { onDupSelectionChanged(); });
    mDupList->setDoubleClickCallback([this]() { showSelected(mDupList); });

    getChild<LLButton>("dup_find_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    getChild<LLButton>("dup_select_extras_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { selectExtras(); });
    getChild<LLButton>("dup_select_all_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&)
        {
            mDupList->selectAll();
            onDupSelectionChanged();
        });
    mDupShowBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { showSelected(mDupList); });
    mDupDeleteBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { confirmAndDelete(mDupList); });
    getChild<LLButton>("dup_delete_extras_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onDeleteExtras(); });
    mMatchCombo->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    mSameFolderCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });

    // Demos tab
    mDemoList = getChild<LLScrollListCtrl>("demo_list");
    mDemoStatus = getChild<LLTextBox>("demo_status");
    mDemoShowBtn = getChild<LLButton>("demo_show_btn");
    mDemoDeleteBtn = getChild<LLButton>("demo_delete_btn");

    mDemoList->setCommitOnSelectionChange(true);
    mDemoList->setCommitCallback([this](LLUICtrl*, const LLSD&) { onDemoSelectionChanged(); });
    mDemoList->setDoubleClickCallback([this]() { showSelected(mDemoList); });

    getChild<LLButton>("demo_find_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDemos(); });
    getChild<LLButton>("demo_select_all_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&)
        {
            mDemoList->selectAll();
            onDemoSelectionChanged();
        });
    mDemoShowBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { showSelected(mDemoList); });
    mDemoDeleteBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { confirmAndDelete(mDemoList); });
    getChild<LLButton>("demo_delete_all_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&)
        {
            mDemoList->selectAll();
            onDemoSelectionChanged();
            confirmAndDelete(mDemoList);
        });

    onDupSelectionChanged();
    onDemoSelectionChanged();
    return true;
}

void FSFloaterInventoryOrganizer::onOpen(const LLSD& key)
{
    findDuplicates();
    findDemos();
}

uuid_vec_t FSFloaterInventoryOrganizer::excludedRoots() const
{
    // Folders whose contents are not the user's own copies: outfit links and listings.
    uuid_vec_t roots;
    for (LLFolderType::EType type : { LLFolderType::FT_CURRENT_OUTFIT, LLFolderType::FT_MARKETPLACE_LISTINGS })
    {
        const LLUUID id = gInventory.findCategoryUUIDForType(type);
        if (id.notNull())
        {
            roots.push_back(id);
        }
    }
    return roots;
}

bool FSFloaterInventoryOrganizer::isExcluded(const LLUUID& id, const uuid_vec_t& skipped_roots) const
{
    for (const LLUUID& skipped : skipped_roots)
    {
        if (id == skipped || gInventory.isObjectDescendentOf(id, skipped))
        {
            return true;
        }
    }
    return isPendingDelete(id);
}

bool FSFloaterInventoryOrganizer::isPendingDelete(const LLUUID& id) const
{
    return !mPendingDelete.empty() && (mPendingDelete.count(id) || has_ancestor_in(id, mPendingDelete));
}

const FSFloaterInventoryOrganizer::FolderInfo& FSFloaterInventoryOrganizer::getFolderInfo(const LLUUID& folder_id)
{
    auto found = mFolderInfo.find(folder_id);
    if (found != mFolderInfo.end())
    {
        return found->second;
    }

    FolderInfo info;
    std::vector<std::string> parts;
    LLInventoryModel::cat_array_t* cats = nullptr;
    LLInventoryModel::item_array_t* items = nullptr;
    gInventory.getDirectDescendentsOf(folder_id, cats, items);
    if (items)
    {
        for (const LLPointer<LLViewerInventoryItem>& item : *items)
        {
            if (!item)
            {
                continue;
            }
            ++info.items;
            const LLUUID asset_id = item->getAssetUUID();
            if (asset_id.isNull())
            {
                info.all_known = false;
            }
            const time_t created = item->getCreationDate();
            if (created > 0 && (info.oldest == 0 || created < info.oldest))
            {
                info.oldest = created;
            }
            parts.push_back("i|" + normalized_name(item->getName()) + "|" + std::to_string((S32)item->getType())
                            + "|" + (asset_id.notNull() ? asset_id.asString() : std::string("?")));
        }
    }
    if (cats)
    {
        for (const LLPointer<LLViewerInventoryCategory>& cat : *cats)
        {
            if (!cat)
            {
                continue;
            }
            const FolderInfo& child = getFolderInfo(cat->getUUID());
            info.folders += 1 + child.folders;
            info.items += child.items;
            info.all_known = info.all_known && child.all_known;
            if (child.oldest > 0 && (info.oldest == 0 || child.oldest < info.oldest))
            {
                info.oldest = child.oldest;
            }
            parts.push_back("f|" + normalized_name(cat->getName()) + "|" + child.signature);
        }
    }

    std::sort(parts.begin(), parts.end());
    std::string joined;
    for (const std::string& part : parts)
    {
        joined += part;
        joined += '\n';
    }
    info.signature = llformat("%016llx-%d-%d", (unsigned long long)std::hash<std::string>{}(joined), info.items, info.folders);
    return mFolderInfo[folder_id] = info;
}

std::string FSFloaterInventoryOrganizer::formatDate(time_t date) const
{
    if (date <= 0)
    {
        return std::string();
    }
    std::string text = getString("DateFormatString");
    LLSD substitution;
    substitution["datetime"] = (S32)date;
    LLStringUtil::format(text, substitution);
    return text;
}

std::string FSFloaterInventoryOrganizer::creatorLabel(const LLUUID& creator_id)
{
    if (creator_id.isNull())
    {
        return std::string();
    }
    LLAvatarName av_name;
    if (LLAvatarNameCache::get(creator_id, &av_name))
    {
        return av_name.getCompleteName();
    }
    if (!mNameRequests.count(creator_id))
    {
        mNameRequests[creator_id] = LLAvatarNameCache::get(creator_id,
            [this](const LLUUID& id, const LLAvatarName& name) { onAvatarNameReady(id, name); });
    }
    return getString("loading_name");
}

void FSFloaterInventoryOrganizer::onAvatarNameReady(const LLUUID& id, const LLAvatarName& av_name)
{
    auto request = mNameRequests.find(id);
    if (request != mNameRequests.end())
    {
        request->second.disconnect();
        mNameRequests.erase(request);
    }

    const std::string name = av_name.getCompleteName();
    for (LLScrollListCtrl* list : { mDupList, mDemoList })
    {
        const LLScrollListColumn* column = list->getColumn("creator");
        if (!column)
        {
            continue;
        }
        for (LLScrollListItem* row : list->getAllData())
        {
            auto creator = mCreatorOf.find(row->getValue().asUUID());
            if (creator != mCreatorOf.end() && creator->second == id)
            {
                if (LLScrollListCell* cell = row->getColumn(column->mIndex))
                {
                    cell->setValue(name);
                }
            }
        }
    }
    updateDupDetails();
}

LLSD FSFloaterInventoryOrganizer::makeRow(const LLUUID& id, const std::string& sort_key)
{
    LLSD row;
    row["value"] = id;
    row["columns"] = LLSD::emptyArray();

    const LLInventoryObject* obj = gInventory.getObject(id);
    const LLViewerInventoryItem* item = gInventory.getItem(id);

    std::string type, created, creator, perms, contents;
    if (item)
    {
        type = type_label(item);
        created = formatDate(item->getCreationDate());
        const LLUUID creator_id = item->getCreatorUUID();
        mCreatorOf[id] = creator_id;
        creator = creatorLabel(creator_id);
        perms = perms_short(item->getPermissions().getMaskOwner());
    }
    else
    {
        const FolderInfo& info = getFolderInfo(id);
        type = getString("folder_type");
        created = formatDate(info.oldest);
        LLStringUtil::format_map_t args;
        args["[ITEMS]"] = llformat("%d", info.items);
        args["[FOLDERS]"] = llformat("%d", info.folders);
        contents = getString("contents_format", args);
    }

    add_column(row, "name", obj ? obj->getName() : std::string());
    add_column(row, "type", type);
    add_column(row, "location", obj ? make_inventory_path(obj->getParentUUID()) : std::string());
    add_column(row, "created", created);
    add_column(row, "creator", creator);
    add_column(row, "perms", perms);
    add_column(row, "contents", contents);
    add_column(row, "sort", sort_key);
    return row;
}

// --------------------------------------------------------------------------
// Duplicates
// --------------------------------------------------------------------------

void FSFloaterInventoryOrganizer::findDuplicates()
{
    mDupList->deleteAllItems();
    mGroups.clear();
    mGroupOf.clear();
    mMatchOf.clear();
    mDifferencesOf.clear();
    mFolderInfo.clear();

    const LLUUID root_id = gInventory.getRootFolderID();
    if (root_id.isNull())
    {
        mDupStatus->setText(getString("inventory_not_ready"));
        onDupSelectionChanged();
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
    const uuid_vec_t skipped_roots = excludedRoots();

    LLInventoryModel::cat_array_t cats;
    LLInventoryModel::item_array_t items;
    gInventory.collectDescendents(root_id, cats, items, LLInventoryModel::EXCLUDE_TRASH);

    std::vector<std::vector<Candidate>> groups;

    // Folders: first the same name next to each other (such as a box unpacked twice into
    // the same place), then, unless limited to one folder, the same name and the same
    // contents anywhere.
    {
        std::map<std::string, std::vector<Candidate>> neighbours;
        for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
        {
            if (!cat || LLFolderType::lookupIsProtectedType(cat->getPreferredType())
                || isExcluded(cat->getUUID(), skipped_roots))
            {
                continue;
            }
            const std::string key = cat->getParentUUID().asString() + "|" + normalized_name(cat->getName());
            neighbours[key].push_back({ cat->getUUID(), getFolderInfo(cat->getUUID()).oldest, true });
        }

        std::map<std::string, std::vector<Candidate>> anywhere;
        for (auto& [key, candidates] : neighbours)
        {
            if (candidates.size() > 1)
            {
                groups.push_back(candidates);
            }
            else if (!same_folder_only)
            {
                const Candidate& candidate = candidates.front();
                const LLViewerInventoryCategory* cat = gInventory.getCategory(candidate.id);
                anywhere[normalized_name(cat->getName()) + "|" + getFolderInfo(candidate.id).signature].push_back(candidate);
            }
        }
        for (auto& [key, candidates] : anywhere)
        {
            if (candidates.size() > 1)
            {
                groups.push_back(candidates);
            }
        }
    }

    // Items
    {
        std::map<std::string, std::vector<Candidate>> buckets;
        for (const LLPointer<LLViewerInventoryItem>& item : items)
        {
            if (!item || item->getIsLinkType() || isExcluded(item->getUUID(), skipped_roots))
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
            buckets[key].push_back({ item->getUUID(), item->getCreationDate(), false });
        }
        for (auto& [key, candidates] : buckets)
        {
            if (candidates.size() > 1)
            {
                groups.push_back(candidates);
            }
        }
    }

    for (std::vector<Candidate>& group : groups)
    {
        std::stable_sort(group.begin(), group.end(),
                         [](const Candidate& a, const Candidate& b) { return a.created < b.created; });
    }

    // Everything inside an extra copy of a folder goes with that folder, so it is not
    // listed again on its own: a folder unpacked twice shows up as one set, not as one
    // set per item inside it.
    std::set<LLUUID> extra_folders;
    for (const std::vector<Candidate>& group : groups)
    {
        if (group.front().folder)
        {
            for (size_t i = 1; i < group.size(); ++i)
            {
                extra_folders.insert(group[i].id);
            }
        }
    }
    if (!extra_folders.empty())
    {
        for (std::vector<Candidate>& group : groups)
        {
            group.erase(std::remove_if(group.begin(), group.end(),
                            [&extra_folders](const Candidate& c) { return has_ancestor_in(c.id, extra_folders); }),
                        group.end());
        }
    }

    // Put the sets in a steady order: by the oldest copy's name.
    groups.erase(std::remove_if(groups.begin(), groups.end(),
                                [](const std::vector<Candidate>& g) { return g.size() < 2; }),
                 groups.end());
    std::stable_sort(groups.begin(), groups.end(),
        [](const std::vector<Candidate>& a, const std::vector<Candidate>& b)
        {
            const LLInventoryObject* oa = gInventory.getObject(a.front().id);
            const LLInventoryObject* ob = gInventory.getObject(b.front().id);
            return LLStringUtil::compareDict(oa ? oa->getName() : std::string(), ob ? ob->getName() : std::string()) < 0;
        });

    S32 extra_count = 0;
    for (const std::vector<Candidate>& candidates : groups)
    {
        const S32 group_index = (S32)mGroups.size();
        std::vector<LLUUID>& group = mGroups.emplace_back();

        const LLUUID oldest_id = candidates.front().id;
        const LLViewerInventoryItem* oldest_item = gInventory.getItem(oldest_id);
        const LLInventoryObject* oldest_obj = gInventory.getObject(oldest_id);

        for (size_t position = 0; position < candidates.size(); ++position)
        {
            const LLUUID id = candidates[position].id;
            const LLInventoryObject* obj = gInventory.getObject(id);
            if (!obj || !oldest_obj)
            {
                continue;
            }
            group.push_back(id);
            mGroupOf[id] = group_index;

            // How this copy compares with the oldest one.
            std::string match = "match_kept";
            std::vector<std::string> differences;
            if (position > 0)
            {
                const LLViewerInventoryItem* item = gInventory.getItem(id);
                if (item && oldest_item)
                {
                    const LLUUID asset = item->getAssetUUID();
                    const LLUUID oldest_asset = oldest_item->getAssetUUID();
                    if (asset.notNull() && oldest_asset.notNull())
                    {
                        match = asset == oldest_asset ? "match_identical" : "match_different";
                    }
                    else
                    {
                        match = "match_unknown";
                    }
                    if (item->getInventoryType() != oldest_item->getInventoryType())
                    {
                        differences.push_back(getString("diff_type"));
                    }
                    if (item->getDescription() != oldest_item->getDescription())
                    {
                        differences.push_back(getString("diff_description"));
                    }
                    if (item->getCreatorUUID() != oldest_item->getCreatorUUID())
                    {
                        differences.push_back(getString("diff_creator"));
                    }
                    if (item->getPermissions().getMaskOwner() != oldest_item->getPermissions().getMaskOwner())
                    {
                        differences.push_back(getString("diff_permissions"));
                    }
                    if (item->getPermissions().getMaskNextOwner() != oldest_item->getPermissions().getMaskNextOwner())
                    {
                        differences.push_back(getString("diff_next_owner"));
                    }
                }
                else
                {
                    const FolderInfo& info = getFolderInfo(id);
                    const FolderInfo& oldest_info = getFolderInfo(oldest_id);
                    if (info.signature != oldest_info.signature)
                    {
                        match = "match_different";
                    }
                    else
                    {
                        match = (info.all_known && oldest_info.all_known) ? "match_identical" : "match_same_names";
                    }
                    if (info.items != oldest_info.items || info.folders != oldest_info.folders)
                    {
                        differences.push_back(getString("diff_contents_count"));
                    }
                }
                if (obj->getName() != oldest_obj->getName())
                {
                    differences.push_back(getString("diff_name"));
                }
                if (obj->getParentUUID() != oldest_obj->getParentUUID())
                {
                    differences.push_back(getString("diff_folder"));
                }
            }
            mMatchOf[id] = match;
            mDifferencesOf[id] = differences;

            // Sort keys keep each set together with its oldest copy first.
            LLSD row = makeRow(id, llformat("%08d-%06d", group_index, (S32)position));
            add_column(row, "group", std::to_string(group_index + 1));
            add_column(row, "match", getString(match));
            mDupList->addElement(row);
        }
        extra_count += (S32)group.size() - 1;
    }
    mDupList->sortByColumn("sort", true);

    LLStringUtil::format_map_t args;
    args["[GROUPS]"] = llformat("%d", (S32)mGroups.size());
    args["[EXTRAS]"] = llformat("%d", extra_count);
    std::string status = getString(mGroups.empty() ? "dup_status_none" : "dup_status_found", args);
    if (!fully_loaded)
    {
        status += " " + getString("still_loading");
    }
    if (!mLastDeleteStatus.empty())
    {
        status = mLastDeleteStatus + " " + status;
    }
    mDupStatus->setText(status);
    onDupSelectionChanged();
}

void FSFloaterInventoryOrganizer::onDupSelectionChanged()
{
    const S32 selected = mDupList->getNumSelected();
    mDupShowBtn->setEnabled(selected == 1);
    mDupDeleteBtn->setEnabled(selected > 0);
    updateDupDetails();
}

void FSFloaterInventoryOrganizer::updateDupDetails()
{
    if (mDupList->getNumSelected() != 1)
    {
        LLStringUtil::format_map_t args;
        args["[COUNT]"] = llformat("%d", mDupList->getNumSelected());
        mDupDetails->setText(mDupList->getNumSelected() > 1 ? getString("details_many", args) : getString("details_none"));
        return;
    }

    const LLUUID id = mDupList->getSelectedValue().asUUID();
    const LLInventoryObject* obj = gInventory.getObject(id);
    auto group = mGroupOf.find(id);
    if (!obj || group == mGroupOf.end())
    {
        mDupDetails->setText(LLStringUtil::null);
        return;
    }

    std::vector<std::string> lines;
    LLStringUtil::format_map_t args;
    args["[NAME]"] = obj->getName();
    args["[PATH]"] = make_inventory_path(obj->getParentUUID());

    if (const LLViewerInventoryItem* item = gInventory.getItem(id))
    {
        const LLPermissions& perm = item->getPermissions();
        auto perm_words = [this](U32 mask)
        {
            std::vector<std::string> words;
            if (mask & PERM_COPY) words.push_back(getString("perm_copy"));
            if (mask & PERM_MODIFY) words.push_back(getString("perm_modify"));
            if (mask & PERM_TRANSFER) words.push_back(getString("perm_transfer"));
            return words.empty() ? getString("perm_none") : boost::algorithm::join(words, ", ");
        };
        const std::string created = formatDate(item->getCreationDate());
        args["[TYPE]"] = type_label(item);
        args["[CREATED]"] = created.empty() ? getString("unknown") : created;
        args["[CREATOR]"] = creatorLabel(item->getCreatorUUID());
        args["[PERMS]"] = perm_words(perm.getMaskOwner());
        args["[NEXT]"] = perm_words(perm.getMaskNextOwner());
        args["[DESC]"] = item->getDescription().empty() ? getString("none") : item->getDescription();
        args["[CONTENT]"] = getString(item->getAssetUUID().notNull() ? "content_known" : "content_hidden");
        lines.push_back(getString("details_item_title", args));
        lines.push_back(getString("details_where", args));
        lines.push_back(getString("details_created", args));
        lines.push_back(getString("details_perms", args));
        lines.push_back(getString("details_desc", args));
    }
    else
    {
        const FolderInfo& info = getFolderInfo(id);
        const std::string created = formatDate(info.oldest);
        args["[ITEMS]"] = llformat("%d", info.items);
        args["[FOLDERS]"] = llformat("%d", info.folders);
        args["[CREATED]"] = created.empty() ? getString("unknown") : created;
        args["[CONTENT]"] = getString(info.all_known ? "content_known" : "content_hidden");
        lines.push_back(getString("details_folder_title", args));
        lines.push_back(getString("details_where", args));
        lines.push_back(getString("details_contents", args));
    }

    const std::vector<LLUUID>& members = mGroups[group->second];
    args["[SET]"] = llformat("%d", group->second + 1);
    args["[COPIES]"] = llformat("%d", (S32)members.size());
    if (!members.empty() && members.front() != id)
    {
        const LLInventoryObject* oldest = gInventory.getObject(members.front());
        args["[OLDEST_NAME]"] = oldest ? oldest->getName() : std::string();
        args["[OLDEST_PATH]"] = oldest ? make_inventory_path(oldest->getParentUUID()) : std::string();
        args["[MATCH]"] = getString(mMatchOf[id]);
        lines.push_back(getString("details_compare", args));

        const std::vector<std::string>& differences = mDifferencesOf[id];
        if (differences.empty())
        {
            lines.push_back(getString("details_no_differences"));
        }
        else
        {
            args["[LIST]"] = boost::algorithm::join(differences, ", ");
            lines.push_back(getString("details_differences", args));
        }
    }
    else
    {
        lines.push_back(getString("details_oldest", args));
    }

    mDupDetails->setText(boost::algorithm::join(lines, "\n"));
}

void FSFloaterInventoryOrganizer::selectExtras()
{
    const bool identical_only = mIdenticalOnlyCheck->get();
    mDupList->deselectAllItems(true);
    for (const std::vector<LLUUID>& group : mGroups)
    {
        // Keep the oldest copy; select the rest.
        for (size_t i = 1; i < group.size(); ++i)
        {
            if (!identical_only || mMatchOf[group[i]] == "match_identical")
            {
                mDupList->setSelectedByValue(group[i], true);
            }
        }
    }
    onDupSelectionChanged();
}

void FSFloaterInventoryOrganizer::onDeleteExtras()
{
    selectExtras();
    confirmAndDelete(mDupList);
}

// --------------------------------------------------------------------------
// Demos
// --------------------------------------------------------------------------

void FSFloaterInventoryOrganizer::findDemos()
{
    mDemoList->deleteAllItems();

    const LLUUID root_id = gInventory.getRootFolderID();
    if (root_id.isNull())
    {
        mDemoStatus->setText(getString("inventory_not_ready"));
        onDemoSelectionChanged();
        return;
    }

    LLInventoryModelBackgroundFetch& fetch = LLInventoryModelBackgroundFetch::instance();
    const bool fully_loaded = fetch.isEverythingFetched();
    if (!fully_loaded)
    {
        fetch.start();
    }

    const uuid_vec_t skipped_roots = excludedRoots();
    LLInventoryModel::cat_array_t cats;
    LLInventoryModel::item_array_t items;
    gInventory.collectDescendents(root_id, cats, items, LLInventoryModel::EXCLUDE_TRASH);

    S32 found = 0;
    for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
    {
        if (cat && !LLFolderType::lookupIsProtectedType(cat->getPreferredType())
            && name_has_demo_word(cat->getName()) && !isExcluded(cat->getUUID(), skipped_roots))
        {
            mDemoList->addElement(makeRow(cat->getUUID(), normalized_name(cat->getName())));
            ++found;
        }
    }
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        if (item && !item->getIsLinkType()
            && name_has_demo_word(item->getName()) && !isExcluded(item->getUUID(), skipped_roots))
        {
            mDemoList->addElement(makeRow(item->getUUID(), normalized_name(item->getName())));
            ++found;
        }
    }
    mDemoList->sortByColumn("name", true);

    LLStringUtil::format_map_t args;
    args["[COUNT]"] = llformat("%d", found);
    std::string status = getString(found ? "demo_status_found" : "demo_status_none", args);
    if (!fully_loaded)
    {
        status += " " + getString("still_loading");
    }
    if (!mLastDeleteStatus.empty())
    {
        status = mLastDeleteStatus + " " + status;
    }
    mDemoStatus->setText(status);
    onDemoSelectionChanged();
}

void FSFloaterInventoryOrganizer::onDemoSelectionChanged()
{
    const S32 selected = mDemoList->getNumSelected();
    mDemoShowBtn->setEnabled(selected == 1);
    mDemoDeleteBtn->setEnabled(selected > 0);
}

// --------------------------------------------------------------------------
// Shared
// --------------------------------------------------------------------------

void FSFloaterInventoryOrganizer::showSelected(LLScrollListCtrl* list)
{
    const LLUUID id = list->getSelectedValue().asUUID();
    if (id.notNull())
    {
        LLInventoryPanel::openInventoryPanelAndSetSelection(true, id, true);
    }
}

void FSFloaterInventoryOrganizer::confirmAndDelete(LLScrollListCtrl* list)
{
    uuid_vec_t ids;
    for (LLScrollListItem* row : list->getAllSelected())
    {
        ids.push_back(row->getValue().asUUID());
    }
    if (ids.empty())
    {
        return;
    }

    LLSD args;
    args["COUNT"] = (S32)ids.size();
    LLHandle<LLFloater> handle = getHandle();
    LLNotificationsUtil::add("FSInventoryOrganizerConfirmDelete", args, LLSD(),
        [handle, ids](const LLSD& notification, const LLSD& response)
        {
            if (LLNotificationsUtil::getSelectedOption(notification, response) != 0)
            {
                return;
            }
            if (FSFloaterInventoryOrganizer* self = static_cast<FSFloaterInventoryOrganizer*>(handle.get()))
            {
                self->deleteEntries(ids);
            }
            else
            {
                // The window was closed while the question was open: delete anyway.
                S32 deleted = 0;
                S32 skipped = 0;
                delete_permanently(ids, deleted, skipped);
            }
        });
}

namespace
{
    // Deletes the entries permanently (not to the Trash). Worn items and folders that hold
    // anything worn, protected or locked are skipped. Returns the IDs actually removed.
    std::set<LLUUID> delete_permanently(const uuid_vec_t& ids, S32& deleted, S32& skipped)
    {
        // Folders that can go, with everything in them.
        std::set<LLUUID> removable_folders;
        for (const LLUUID& id : ids)
        {
            if (gInventory.getCategory(id) && get_is_category_and_children_removable(&gInventory, id, true))
            {
                removable_folders.insert(id);
            }
        }

        std::set<LLUUID> removed;
        deleted = 0;
        skipped = 0;
        for (const LLUUID& id : ids)
        {
            if (has_ancestor_in(id, removable_folders))
            {
                ++deleted; // goes with its folder
                continue;
            }
            if (gInventory.getCategory(id))
            {
                if (removable_folders.count(id))
                {
                    // Removes the folder and everything inside it, without the Trash.
                    remove_inventory_category(id, nullptr);
                    removed.insert(id);
                    ++deleted;
                }
                else
                {
                    ++skipped;
                }
            }
            else if (gInventory.getItem(id))
            {
                if (get_is_item_removable(&gInventory, id, true))
                {
                    remove_inventory_item(id, nullptr, true);
                    removed.insert(id);
                    ++deleted;
                }
                else
                {
                    ++skipped;
                }
            }
        }
        return removed;
    }
}

void FSFloaterInventoryOrganizer::deleteEntries(const uuid_vec_t& ids)
{
    S32 deleted = 0;
    S32 skipped = 0;
    const std::set<LLUUID> removed = delete_permanently(ids, deleted, skipped);
    mPendingDelete.insert(removed.begin(), removed.end());

    LLStringUtil::format_map_t args;
    args["[DELETED]"] = llformat("%d", deleted);
    args["[SKIPPED]"] = llformat("%d", skipped);
    mLastDeleteStatus = getString(skipped > 0 ? "deleted_some_skipped" : "deleted", args);
    findDuplicates();
    findDemos();
    mLastDeleteStatus.clear();
}
