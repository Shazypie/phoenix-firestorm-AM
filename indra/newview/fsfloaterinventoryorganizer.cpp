/**
 * @file fsfloaterinventoryorganizer.cpp
 * @brief Inventory Organizer: finds duplicate, demo and keyword-matching items and folders so they can be deleted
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

#include "llagent.h"
#include "llavatarname.h"
#include "llbutton.h"
#include "llcallbacklist.h"
#include "llcheckboxctrl.h"
#include "llcombobox.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llinventorypanel.h"
#include "llinventorytype.h"
#include "lllineeditor.h"
#include "llnotificationsutil.h"
#include "llregex.h"
#include "llscrolllistctrl.h"
#include "llscrolllistitem.h"
#include "lltextbox.h"
#include "lltexteditor.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"

#include <algorithm>
#include <ctime>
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

    // Set, Name and Type stay first and the hidden sort column last; these can be moved.
    const std::vector<std::string> LOCKED_DUP_COLUMNS = { "group", "name", "type" };
    const std::vector<std::string> MOVABLE_DUP_COLUMNS = { "location", "acquired", "creator", "perms", "contents", "match" };
    const char* const DUP_COLUMN_ORDER_SETTING = "FSInventoryOrganizerDupColumnOrder";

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

    bool is_digit(char c)
    {
        return isdigit((unsigned char)c) != 0;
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

    bool is_no_copy(const LLInventoryItem* item)
    {
        return !(item->getPermissions().getMaskOwner() & PERM_COPY);
    }

    bool is_full_perm(const LLInventoryItem* item)
    {
        return (item->getPermissions().getMaskOwner() & PERM_ITEM_UNRESTRICTED) == PERM_ITEM_UNRESTRICTED;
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

    // True if the entry is of the type chosen in a "Show:" list.
    bool type_matches(const LLUUID& id, const std::string& filter)
    {
        if (filter.empty() || filter == "all")
        {
            return true;
        }
        if (gInventory.getCategory(id))
        {
            return filter == "folder";
        }
        const LLViewerInventoryItem* item = gInventory.getItem(id);
        if (!item)
        {
            return false;
        }
        const bool snapshot = item->getInventoryType() == LLInventoryType::IT_SNAPSHOT;
        switch (item->getType())
        {
            case LLAssetType::AT_ANIMATION:     return filter == "animation";
            case LLAssetType::AT_BODYPART:      return filter == "bodypart";
            case LLAssetType::AT_CALLINGCARD:   return filter == "callingcard";
            case LLAssetType::AT_CLOTHING:      return filter == "clothing";
            case LLAssetType::AT_GESTURE:       return filter == "gesture";
            case LLAssetType::AT_LANDMARK:      return filter == "landmark";
            case LLAssetType::AT_MATERIAL:      return filter == "material";
            case LLAssetType::AT_NOTECARD:      return filter == "notecard";
            case LLAssetType::AT_OBJECT:        return filter == "object";
            case LLAssetType::AT_LSL_TEXT:
            case LLAssetType::AT_LSL_BYTECODE:  return filter == "script";
            case LLAssetType::AT_SOUND:         return filter == "sound";
            case LLAssetType::AT_TEXTURE:       return filter == (snapshot ? "snapshot" : "texture");
            case LLAssetType::AT_SETTINGS:      return filter == "settings";
            default:                            return false;
        }
    }

    // Reads a date written as YYYY-MM-DD, as local time: the start of that day, or its
    // last second when end_of_day is set. Anything else, or a day that does not exist,
    // is refused.
    bool parse_date(const std::string& input, bool end_of_day, time_t& out)
    {
        std::string text = input;
        LLStringUtil::trim(text);
        if (text.size() != 10 || text[4] != '-' || text[7] != '-')
        {
            return false;
        }
        static const size_t DIGIT_POSITIONS[] = { 0, 1, 2, 3, 5, 6, 8, 9 };
        for (size_t i : DIGIT_POSITIONS)
        {
            if (!is_digit(text[i]))
            {
                return false;
            }
        }
        auto number = [&text](size_t start, size_t length)
        {
            S32 value = 0;
            for (size_t i = start; i < start + length; ++i)
            {
                value = value * 10 + (text[i] - '0');
            }
            return value;
        };
        const S32 year = number(0, 4);
        const S32 month = number(5, 2);
        const S32 day = number(8, 2);
        if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31)
        {
            return false;
        }

        std::tm when = {};
        when.tm_year = year - 1900;
        when.tm_mon = month - 1;
        when.tm_mday = day;
        when.tm_hour = end_of_day ? 23 : 0;
        when.tm_min = end_of_day ? 59 : 0;
        when.tm_sec = end_of_day ? 59 : 0;
        when.tm_isdst = -1;
        const time_t result = std::mktime(&when);
        // mktime moves a day that does not exist (such as February 30) into the next month.
        if (result == (time_t)-1 || when.tm_mday != day || when.tm_mon != month - 1)
        {
            return false;
        }
        out = result;
        return true;
    }

    std::set<LLUUID> delete_permanently(const uuid_vec_t& ids, S32& deleted, S32& skipped);

    void add_column(LLSD& row, const std::string& column, const LLSD& value)
    {
        LLSD cell;
        cell["column"] = column;
        cell["value"] = value;
        row["columns"].append(cell);
    }

    void set_column(LLSD& row, const std::string& column, const LLSD& value)
    {
        for (LLSD::array_iterator cell = row["columns"].beginArray(); cell != row["columns"].endArray(); ++cell)
        {
            if ((*cell)["column"].asString() == column)
            {
                (*cell)["value"] = value;
            }
        }
    }

    uuid_vec_t selected_ids(LLScrollListCtrl* list)
    {
        uuid_vec_t ids;
        for (LLScrollListItem* row : list->getAllSelected())
        {
            ids.push_back(row->getValue().asUUID());
        }
        return ids;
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
    mKeepCombo = getChild<LLComboBox>("dup_keep_combo");
    mExcludeNoCopyCheck = getChild<LLCheckBoxCtrl>("dup_exclude_nocopy_check");
    mExcludeFullPermCheck = getChild<LLCheckBoxCtrl>("dup_exclude_fullperm_check");
    mCreatedByMeCheck = getChild<LLCheckBoxCtrl>("dup_created_by_me_check");
    mDupTypeCombo = getChild<LLComboBox>("dup_type_combo");
    mDupKeyword = getChild<LLLineEditor>("dup_keyword");
    mDupDateFrom = getChild<LLLineEditor>("dup_date_from");
    mDupDateTo = getChild<LLLineEditor>("dup_date_to");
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
    getChild<LLButton>("dup_select_none_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&)
        {
            mDupList->deselectAllItems(true);
            onDupSelectionChanged();
        });
    mDupShowBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { showSelected(mDupList); });
    mDupDeleteBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { confirmAndDelete(mDupList); });
    getChild<LLButton>("dup_delete_extras_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onDeleteExtras(); });
    getChild<LLButton>("dup_clear_filters_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { clearDupFilters(); });
    mMatchCombo->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    mSameFolderCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    mKeepCombo->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    mExcludeNoCopyCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    mExcludeFullPermCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });
    mCreatedByMeCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDuplicates(); });

    // Filters only narrow down what was found, so they do not search again.
    mDupTypeCombo->setCommitCallback([this](LLUICtrl*, const LLSD&) { refreshDupList(); });
    mDupKeyword->setKeystrokeCallback([this](LLLineEditor*, void*) { refreshDupList(); }, nullptr);
    mDupKeyword->setCommitCallback([this](LLUICtrl*, const LLSD&) { refreshDupList(); });
    for (LLLineEditor* date : { mDupDateFrom, mDupDateTo })
    {
        // While typing, only refresh once the date is complete (or cleared).
        date->setKeystrokeCallback([this](LLLineEditor* editor, void*)
            {
                const size_t length = editor->getText().size();
                if (length == 0 || length == 10)
                {
                    refreshDupList();
                }
            }, nullptr);
        date->setCommitCallback([this](LLUICtrl*, const LLSD&) { refreshDupList(); });
    }

    // Columns: remember how each one was set up, then put them in the saved order.
    for (const LLScrollListColumn::Params& params : mDupList->getColumnInitParams())
    {
        mDupColumnParams[params.name.getValue()] = params;
    }
    mDupColumnOrder.clear();
    const std::string saved_order = gSavedSettings.getString(DUP_COLUMN_ORDER_SETTING);
    size_t start = 0;
    while (start <= saved_order.size())
    {
        size_t end = saved_order.find(',', start);
        if (end == std::string::npos)
        {
            end = saved_order.size();
        }
        std::string name = saved_order.substr(start, end - start);
        LLStringUtil::trim(name);
        if (std::find(MOVABLE_DUP_COLUMNS.begin(), MOVABLE_DUP_COLUMNS.end(), name) != MOVABLE_DUP_COLUMNS.end()
            && std::find(mDupColumnOrder.begin(), mDupColumnOrder.end(), name) == mDupColumnOrder.end())
        {
            mDupColumnOrder.push_back(name);
        }
        start = end + 1;
    }
    for (const std::string& name : MOVABLE_DUP_COLUMNS)
    {
        if (std::find(mDupColumnOrder.begin(), mDupColumnOrder.end(), name) == mDupColumnOrder.end())
        {
            mDupColumnOrder.push_back(name);
        }
    }
    if (mDupColumnOrder != MOVABLE_DUP_COLUMNS)
    {
        rebuildDupColumns();
    }
    mDupList->setColumnDragCallback([this](const std::string& dragged, const std::string& target)
        {
            onDupColumnDragged(dragged, target);
        });

    // Demos and Keyword tabs
    setupResultList(mDemos, "demo");
    setupResultList(mKeyword, "kw");
    getChild<LLButton>("demo_find_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { findDemos(); });

    mKeywordInput = getChild<LLLineEditor>("kw_input");
    mKeywordInput->setCommitCallback([this](LLUICtrl*, const LLSD&) { findKeyword(); });
    getChild<LLButton>("kw_find_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { findKeyword(); });
    mKeywordRegex = getChild<LLCheckBoxCtrl>("kw_regex_check");
    mKeywordRegex->setCommitCallback([this](LLUICtrl*, const LLSD&)
        {
            // Re-run a search already made, so the list matches the box.
            if (!mKeywordText.empty())
            {
                findKeyword();
            }
        });
    mKeyword.status->setText(getString("kw_status_prompt"));

    onDupSelectionChanged();
    onResultSelectionChanged(mDemos);
    onResultSelectionChanged(mKeyword);
    return true;
}

void FSFloaterInventoryOrganizer::onOpen(const LLSD& key)
{
    findDuplicates();
    findDemos();
    if (!mKeywordText.empty())
    {
        findKeyword();
    }
}

bool FSFloaterInventoryOrganizer::collectInventory(LLInventoryModel::cat_array_t& cats, LLInventoryModel::item_array_t& items, bool& fully_loaded)
{
    fully_loaded = false;
    const LLUUID root_id = gInventory.getRootFolderID();
    if (root_id.isNull())
    {
        return false;
    }

    LLInventoryModelBackgroundFetch& fetch = LLInventoryModelBackgroundFetch::instance();
    fully_loaded = fetch.isEverythingFetched();
    if (!fully_loaded)
    {
        fetch.start();
    }
    gInventory.collectDescendents(root_id, cats, items, LLInventoryModel::EXCLUDE_TRASH);
    return true;
}

std::string FSFloaterInventoryOrganizer::addStatusNotes(const std::string& status, bool fully_loaded) const
{
    std::string text = status;
    if (!fully_loaded)
    {
        text += " " + getString("still_loading");
    }
    if (!mLastDeleteStatus.empty())
    {
        text = mLastDeleteStatus + " " + text;
    }
    return text;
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
            info.newest = std::max(info.newest, created);
            // A link has the permissions of what it points to, which is not inside.
            if (!item->getIsLinkType())
            {
                info.has_no_copy = info.has_no_copy || is_no_copy(item);
                info.has_full_perm = info.has_full_perm || is_full_perm(item);
                if (item->getCreatorUUID() == gAgentID)
                {
                    info.has_own = true;
                }
                else
                {
                    info.has_others = true;
                }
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
            info.newest = std::max(info.newest, child.newest);
            info.has_no_copy = info.has_no_copy || child.has_no_copy;
            info.has_full_perm = info.has_full_perm || child.has_full_perm;
            info.has_own = info.has_own || child.has_own;
            info.has_others = info.has_others || child.has_others;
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

time_t FSFloaterInventoryOrganizer::acquiredDate(const LLUUID& id)
{
    if (const LLViewerInventoryItem* item = gInventory.getItem(id))
    {
        return item->getCreationDate();
    }
    // A folder has no date of its own: use the oldest item inside it.
    return gInventory.getCategory(id) ? getFolderInfo(id).oldest : 0;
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

    // The stored rows, so the name stays when the filters show them again.
    for (std::map<LLUUID, LLSD>* rows : { &mDupRows, &mDemos.rows, &mKeyword.rows })
    {
        for (auto& [entry_id, row] : *rows)
        {
            auto creator = mCreatorOf.find(entry_id);
            if (creator != mCreatorOf.end() && creator->second == id)
            {
                set_column(row, "creator", name);
            }
        }
    }

    // The rows shown now.
    for (LLScrollListCtrl* list : { mDupList, mDemos.list, mKeyword.list })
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

    std::string type, acquired, creator, perms, contents;
    if (item)
    {
        type = type_label(item);
        acquired = formatDate(item->getCreationDate());
        const LLUUID creator_id = item->getCreatorUUID();
        mCreatorOf[id] = creator_id;
        creator = creatorLabel(creator_id);
        perms = perms_short(item->getPermissions().getMaskOwner());
    }
    else
    {
        const FolderInfo& info = getFolderInfo(id);
        type = getString("folder_type");
        acquired = formatDate(info.oldest);
        LLStringUtil::format_map_t args;
        args["[ITEMS]"] = llformat("%d", info.items);
        args["[FOLDERS]"] = llformat("%d", info.folders);
        contents = getString("contents_format", args);
    }

    add_column(row, "name", obj ? obj->getName() : std::string());
    add_column(row, "type", type);
    add_column(row, "location", obj ? make_inventory_path(obj->getParentUUID()) : std::string());
    add_column(row, "acquired", acquired);
    add_column(row, "creator", creator);
    add_column(row, "perms", perms);
    add_column(row, "contents", contents);
    add_column(row, "sort", sort_key);
    return row;
}

// --------------------------------------------------------------------------
// Duplicates
// --------------------------------------------------------------------------

time_t FSFloaterInventoryOrganizer::dupFolderDate(const FolderInfo& info) const
{
    // A folder has no date of its own: use the item inside that fits what is kept.
    return mKeepNewest ? info.newest : info.oldest;
}

void FSFloaterInventoryOrganizer::findDuplicates()
{
    mDupList->deleteAllItems();
    mGroups.clear();
    mGroupOf.clear();
    mMatchOf.clear();
    mDifferencesOf.clear();
    mDupRows.clear();
    mDupExtras = 0;
    mFolderInfo.clear();

    LLInventoryModel::cat_array_t cats;
    LLInventoryModel::item_array_t items;
    if (!collectInventory(cats, items, mDupFullyLoaded))
    {
        mDupStatus->setText(getString("inventory_not_ready"));
        onDupSelectionChanged();
        return;
    }

    const bool match_contents = mMatchCombo->getValue().asString() == "contents";
    const bool same_folder_only = mSameFolderCheck->get();
    const bool exclude_no_copy = mExcludeNoCopyCheck->get();
    const bool exclude_full_perm = mExcludeFullPermCheck->get();
    const bool created_by_me = mCreatedByMeCheck->get();
    mKeepNewest = mKeepCombo->getValue().asString() == "newest";
    const uuid_vec_t skipped_roots = excludedRoots();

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
            // Deleting a folder deletes what is inside it, so a folder holding an excluded
            // item is left out too. Its other items are still compared one by one.
            const FolderInfo& info = getFolderInfo(cat->getUUID());
            if ((exclude_no_copy && info.has_no_copy) || (exclude_full_perm && info.has_full_perm))
            {
                continue;
            }
            // Created by me: only a folder holding your own creations and nothing made by others.
            if (created_by_me && (!info.has_own || info.has_others))
            {
                continue;
            }
            const std::string key = cat->getParentUUID().asString() + "|" + normalized_name(cat->getName());
            neighbours[key].push_back({ cat->getUUID(), dupFolderDate(info), true });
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
            if ((exclude_no_copy && is_no_copy(item)) || (exclude_full_perm && is_full_perm(item)))
            {
                continue;
            }
            if (created_by_me && item->getCreatorUUID() != gAgentID)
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

    // The copy to keep comes first. Without a known date (such as an empty folder) a copy
    // goes last, so it is never kept in place of one that has a date.
    for (std::vector<Candidate>& group : groups)
    {
        std::stable_sort(group.begin(), group.end(),
            [keep_newest = mKeepNewest](const Candidate& a, const Candidate& b)
            {
                if ((a.created > 0) != (b.created > 0))
                {
                    return a.created > 0;
                }
                return keep_newest ? a.created > b.created : a.created < b.created;
            });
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

    // Put the sets in a steady order: by the kept copy's name.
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

    for (const std::vector<Candidate>& candidates : groups)
    {
        const S32 group_index = (S32)mGroups.size();
        std::vector<LLUUID>& group = mGroups.emplace_back();

        const LLUUID kept_id = candidates.front().id;
        const LLViewerInventoryItem* kept_item = gInventory.getItem(kept_id);
        const LLInventoryObject* kept_obj = gInventory.getObject(kept_id);

        for (size_t position = 0; position < candidates.size(); ++position)
        {
            const LLUUID id = candidates[position].id;
            const LLInventoryObject* obj = gInventory.getObject(id);
            if (!obj || !kept_obj)
            {
                continue;
            }
            group.push_back(id);
            mGroupOf[id] = group_index;

            // How this copy compares with the kept one.
            std::string match = mKeepNewest ? "match_kept_newest" : "match_kept_oldest";
            std::vector<std::string> differences;
            if (position > 0)
            {
                const LLViewerInventoryItem* item = gInventory.getItem(id);
                if (item && kept_item)
                {
                    const LLUUID asset = item->getAssetUUID();
                    const LLUUID kept_asset = kept_item->getAssetUUID();
                    if (asset.notNull() && kept_asset.notNull())
                    {
                        match = asset == kept_asset ? "match_identical" : "match_different";
                    }
                    else
                    {
                        match = "match_unknown";
                    }
                    if (item->getInventoryType() != kept_item->getInventoryType())
                    {
                        differences.push_back(getString("diff_type"));
                    }
                    if (item->getDescription() != kept_item->getDescription())
                    {
                        differences.push_back(getString("diff_description"));
                    }
                    if (item->getCreatorUUID() != kept_item->getCreatorUUID())
                    {
                        differences.push_back(getString("diff_creator"));
                    }
                    if (item->getPermissions().getMaskOwner() != kept_item->getPermissions().getMaskOwner())
                    {
                        differences.push_back(getString("diff_permissions"));
                    }
                    if (item->getPermissions().getMaskNextOwner() != kept_item->getPermissions().getMaskNextOwner())
                    {
                        differences.push_back(getString("diff_next_owner"));
                    }
                }
                else
                {
                    const FolderInfo& info = getFolderInfo(id);
                    const FolderInfo& kept_info = getFolderInfo(kept_id);
                    if (info.signature != kept_info.signature)
                    {
                        match = "match_different";
                    }
                    else
                    {
                        match = (info.all_known && kept_info.all_known) ? "match_identical" : "match_same_names";
                    }
                    if (info.items != kept_info.items || info.folders != kept_info.folders)
                    {
                        differences.push_back(getString("diff_contents_count"));
                    }
                }
                if (obj->getName() != kept_obj->getName())
                {
                    differences.push_back(getString("diff_name"));
                }
                if (obj->getParentUUID() != kept_obj->getParentUUID())
                {
                    differences.push_back(getString("diff_folder"));
                }
            }
            mMatchOf[id] = match;
            mDifferencesOf[id] = differences;

            // Sort keys keep each set together with its kept copy first.
            LLSD row = makeRow(id, llformat("%08d-%06d", group_index, (S32)position));
            if (!gInventory.getItem(id))
            {
                set_column(row, "acquired", formatDate(dupFolderDate(getFolderInfo(id))));
            }
            add_column(row, "group", std::to_string(group_index + 1));
            add_column(row, "match", getString(match));
            mDupRows[id] = row;
        }
        mDupExtras += (S32)group.size() - 1;
    }

    mDupList->sortByColumn("sort", true);
    refreshDupList();
}

bool FSFloaterInventoryOrganizer::dupRowPasses(const LLUUID& id, const std::string& type_filter, time_t from, time_t to) const
{
    if (!type_matches(id, type_filter))
    {
        return false;
    }
    if (from > 0 || to > 0)
    {
        time_t date = 0;
        if (const LLViewerInventoryItem* item = gInventory.getItem(id))
        {
            date = item->getCreationDate();
        }
        else
        {
            auto info = mFolderInfo.find(id);
            date = info != mFolderInfo.end() ? dupFolderDate(info->second) : 0;
        }
        // An entry without a known date cannot be shown to be within the range.
        if (date <= 0 || (from > 0 && date < from) || (to > 0 && date > to))
        {
            return false;
        }
    }
    return true;
}

void FSFloaterInventoryOrganizer::refreshDupList()
{
    const uuid_vec_t selected = selected_ids(mDupList);
    mDupList->deleteAllItems();

    const std::string type_filter = mDupTypeCombo->getValue().asString();
    const std::string keyword = normalized_name(mDupKeyword->getText());

    time_t from = 0;
    time_t to = 0;
    bool bad_date = false;
    if (!mDupDateFrom->getText().empty() && !parse_date(mDupDateFrom->getText(), false, from))
    {
        bad_date = true;
    }
    if (!mDupDateTo->getText().empty() && !parse_date(mDupDateTo->getText(), true, to))
    {
        bad_date = true;
    }
    if (bad_date)
    {
        // Ignore both until they read correctly, rather than half-apply them.
        from = 0;
        to = 0;
    }
    const bool filtered = (type_filter != "all" && !type_filter.empty()) || !keyword.empty() || from > 0 || to > 0;

    S32 shown_groups = 0;
    S32 shown_extras = 0;
    for (const std::vector<LLUUID>& group : mGroups)
    {
        if (group.size() < 2)
        {
            continue;
        }

        // The keyword picks whole sets: those with any copy whose name contains it.
        if (!keyword.empty())
        {
            const bool any = std::any_of(group.begin(), group.end(), [&keyword](const LLUUID& id)
                {
                    const LLInventoryObject* obj = gInventory.getObject(id);
                    return obj && normalized_name(obj->getName()).find(keyword) != std::string::npos;
                });
            if (!any)
            {
                continue;
            }
        }

        // The type and dates pick the extra copies; the kept copy is then shown too,
        // for comparison, but a set is left out when none of its extras are shown.
        std::vector<LLUUID> extras;
        for (size_t i = 1; i < group.size(); ++i)
        {
            if (dupRowPasses(group[i], type_filter, from, to))
            {
                extras.push_back(group[i]);
            }
        }
        if (extras.empty())
        {
            continue;
        }

        ++shown_groups;
        shown_extras += (S32)extras.size();
        auto kept = mDupRows.find(group.front());
        if (kept != mDupRows.end())
        {
            mDupList->addElement(kept->second);
        }
        for (const LLUUID& id : extras)
        {
            auto row = mDupRows.find(id);
            if (row != mDupRows.end())
            {
                mDupList->addElement(row->second);
            }
        }
    }
    if (!selected.empty())
    {
        mDupList->selectMultiple(selected);
    }

    LLStringUtil::format_map_t args;
    args["[GROUPS]"] = llformat("%d", (S32)mGroups.size());
    args["[EXTRAS]"] = llformat("%d", mDupExtras);
    args["[SHOWN_GROUPS]"] = llformat("%d", shown_groups);
    args["[SHOWN_EXTRAS]"] = llformat("%d", shown_extras);
    std::string status;
    if (mGroups.empty())
    {
        status = getString("dup_status_none");
    }
    else
    {
        status = getString(filtered ? "dup_status_filtered" : "dup_status_found", args);
    }
    if (bad_date)
    {
        status = getString("bad_date") + " " + status;
    }
    mDupStatus->setText(addStatusNotes(status, mDupFullyLoaded));
    onDupSelectionChanged();
}

void FSFloaterInventoryOrganizer::clearDupFilters()
{
    mDupTypeCombo->setValue("all");
    mDupKeyword->clear();
    mDupDateFrom->clear();
    mDupDateTo->clear();
    refreshDupList();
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
        const std::string acquired = formatDate(item->getCreationDate());
        args["[TYPE]"] = type_label(item);
        args["[CREATED]"] = acquired.empty() ? getString("unknown") : acquired;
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
        const std::string acquired = formatDate(dupFolderDate(info));
        args["[ITEMS]"] = llformat("%d", info.items);
        args["[FOLDERS]"] = llformat("%d", info.folders);
        args["[CREATED]"] = acquired.empty() ? getString("unknown") : acquired;
        args["[CONTENT]"] = getString(info.all_known ? "content_known" : "content_hidden");
        lines.push_back(getString("details_folder_title", args));
        lines.push_back(getString("details_where", args));
        lines.push_back(getString(mKeepNewest ? "details_contents_newest" : "details_contents_oldest", args));
    }

    const std::vector<LLUUID>& members = mGroups[group->second];
    args["[SET]"] = llformat("%d", group->second + 1);
    args["[COPIES]"] = llformat("%d", (S32)members.size());
    if (!members.empty() && members.front() != id)
    {
        const LLInventoryObject* kept = gInventory.getObject(members.front());
        args["[KEPT_NAME]"] = kept ? kept->getName() : std::string();
        args["[KEPT_PATH]"] = kept ? make_inventory_path(kept->getParentUUID()) : std::string();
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
        lines.push_back(getString("details_kept", args));
    }

    mDupDetails->setText(boost::algorithm::join(lines, "\n"));
}

void FSFloaterInventoryOrganizer::selectExtras()
{
    // Only what the filters show now, and never the copy to keep in a set.
    std::set<LLUUID> shown;
    for (LLScrollListItem* row : mDupList->getAllData())
    {
        shown.insert(row->getValue().asUUID());
    }

    const bool identical_only = mIdenticalOnlyCheck->get();
    mDupList->deselectAllItems(true);
    for (const std::vector<LLUUID>& group : mGroups)
    {
        for (size_t i = 1; i < group.size(); ++i)
        {
            if (shown.count(group[i]) && (!identical_only || mMatchOf[group[i]] == "match_identical"))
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

void FSFloaterInventoryOrganizer::onDupColumnDragged(const std::string& dragged, const std::string& target)
{
    auto from = std::find(mDupColumnOrder.begin(), mDupColumnOrder.end(), dragged);
    auto to = std::find(mDupColumnOrder.begin(), mDupColumnOrder.end(), target);
    if (from == mDupColumnOrder.end() || to == mDupColumnOrder.end() || from == to)
    {
        // Set, Name and Type stay where they are, and nothing can be dropped among them.
        return;
    }

    // Dragged right, the column lands after the target; dragged left, before it.
    const size_t target_index = (size_t)std::distance(mDupColumnOrder.begin(), to);
    mDupColumnOrder.erase(from);
    mDupColumnOrder.insert(mDupColumnOrder.begin() + std::min(target_index, mDupColumnOrder.size()), dragged);
    gSavedSettings.setString(DUP_COLUMN_ORDER_SETTING, boost::algorithm::join(mDupColumnOrder, ","));

    // This runs inside the header's mouse handler, and rebuilding deletes that header:
    // do it once the mouse event is over.
    LLHandle<LLFloater> handle = getHandle();
    doOnIdleOneTime([handle]()
        {
            if (FSFloaterInventoryOrganizer* self = static_cast<FSFloaterInventoryOrganizer*>(handle.get()))
            {
                self->rebuildDupColumns();
            }
        });
}

void FSFloaterInventoryOrganizer::rebuildDupColumns()
{
    // Keep the widths the user has set by resizing columns.
    for (auto& [name, params] : mDupColumnParams)
    {
        const LLScrollListColumn* column = mDupList->getColumn(name);
        if (column && !column->mDynamicWidth && column->getWidth() > 0)
        {
            params.width.pixel_width.set(column->getWidth(), true);
        }
    }

    const std::string sort_column = mDupList->getSortColumnName();
    const bool sort_ascending = mDupList->getSortAscending();
    const uuid_vec_t selected = selected_ids(mDupList);

    // Rows hold their cells in column order, so they go and come back after the columns.
    mDupList->deleteAllItems();
    mDupList->clearColumns();
    mDupList->updateLayout();

    std::vector<std::string> order = LOCKED_DUP_COLUMNS;
    order.insert(order.end(), mDupColumnOrder.begin(), mDupColumnOrder.end());
    order.push_back("sort");
    for (const std::string& name : order)
    {
        auto params = mDupColumnParams.find(name);
        if (params != mDupColumnParams.end())
        {
            mDupList->addColumn(params->second);
        }
    }

    mDupList->sortByColumn(sort_column.empty() ? std::string("sort") : sort_column, sort_column.empty() ? true : sort_ascending);
    mDupList->dirtyColumns();
    mDupList->updateColumns(true);

    refreshDupList();
    if (!selected.empty())
    {
        mDupList->selectMultiple(selected);
        onDupSelectionChanged();
    }
}

// --------------------------------------------------------------------------
// Demos and Keyword
// --------------------------------------------------------------------------

void FSFloaterInventoryOrganizer::setupResultList(ResultList& results, const std::string& prefix)
{
    results.list = getChild<LLScrollListCtrl>(prefix + "_list");
    results.type_combo = getChild<LLComboBox>(prefix + "_type_combo");
    results.status = getChild<LLTextBox>(prefix + "_status");
    results.show_btn = getChild<LLButton>(prefix + "_show_btn");
    results.delete_btn = getChild<LLButton>(prefix + "_delete_btn");

    // The lists are members of this floater, so the pointer lives as long as the callbacks.
    ResultList* list = &results;
    results.list->setCommitOnSelectionChange(true);
    results.list->setCommitCallback([this, list](LLUICtrl*, const LLSD&) { onResultSelectionChanged(*list); });
    results.list->setDoubleClickCallback([this, list]() { showSelected(list->list); });
    results.type_combo->setCommitCallback([this, list](LLUICtrl*, const LLSD&) { refreshResultList(*list); });

    getChild<LLButton>(prefix + "_select_all_btn")->setCommitCallback([this, list](LLUICtrl*, const LLSD&)
        {
            list->list->selectAll();
            onResultSelectionChanged(*list);
        });
    getChild<LLButton>(prefix + "_select_none_btn")->setCommitCallback([this, list](LLUICtrl*, const LLSD&)
        {
            list->list->deselectAllItems(true);
            onResultSelectionChanged(*list);
        });
    results.show_btn->setCommitCallback([this, list](LLUICtrl*, const LLSD&) { showSelected(list->list); });
    results.delete_btn->setCommitCallback([this, list](LLUICtrl*, const LLSD&) { confirmAndDelete(list->list); });
    getChild<LLButton>(prefix + "_delete_all_btn")->setCommitCallback([this, list](LLUICtrl*, const LLSD&)
        {
            // Everything shown, so the type filter limits what is deleted.
            list->list->selectAll();
            onResultSelectionChanged(*list);
            confirmAndDelete(list->list);
        });
}

void FSFloaterInventoryOrganizer::refreshResultList(ResultList& results)
{
    const uuid_vec_t selected = selected_ids(results.list);
    results.list->deleteAllItems();

    const std::string type_filter = results.type_combo->getValue().asString();
    S32 shown = 0;
    for (const LLUUID& id : results.ids)
    {
        auto row = results.rows.find(id);
        if (row != results.rows.end() && type_matches(id, type_filter))
        {
            results.list->addElement(row->second);
            ++shown;
        }
    }
    if (!selected.empty())
    {
        results.list->selectMultiple(selected);
    }

    std::string status = results.found_status;
    if (!results.ids.empty() && type_filter != "all" && !type_filter.empty())
    {
        LLStringUtil::format_map_t args;
        args["[SHOWN]"] = llformat("%d", shown);
        args["[COUNT]"] = llformat("%d", (S32)results.ids.size());
        status += " " + getString("list_status_filtered", args);
    }
    results.status->setText(status);
    onResultSelectionChanged(results);
}

void FSFloaterInventoryOrganizer::onResultSelectionChanged(ResultList& results)
{
    const S32 selected = results.list->getNumSelected();
    results.show_btn->setEnabled(selected == 1);
    results.delete_btn->setEnabled(selected > 0);
}

// static
bool FSFloaterInventoryOrganizer::nameHasDemoWord(const std::string& name)
{
    return name_has_demo_word(name);
}

void FSFloaterInventoryOrganizer::findDemos()
{
    mDemos.ids.clear();
    mDemos.rows.clear();

    LLInventoryModel::cat_array_t cats;
    LLInventoryModel::item_array_t items;
    bool fully_loaded = false;
    if (!collectInventory(cats, items, fully_loaded))
    {
        mDemos.found_status = getString("inventory_not_ready");
        refreshResultList(mDemos);
        return;
    }

    const uuid_vec_t skipped_roots = excludedRoots();
    for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
    {
        if (cat && !LLFolderType::lookupIsProtectedType(cat->getPreferredType())
            && name_has_demo_word(cat->getName()) && !isExcluded(cat->getUUID(), skipped_roots))
        {
            mDemos.ids.push_back(cat->getUUID());
            mDemos.rows[cat->getUUID()] = makeRow(cat->getUUID(), normalized_name(cat->getName()));
        }
    }
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        if (item && !item->getIsLinkType()
            && name_has_demo_word(item->getName()) && !isExcluded(item->getUUID(), skipped_roots))
        {
            mDemos.ids.push_back(item->getUUID());
            mDemos.rows[item->getUUID()] = makeRow(item->getUUID(), normalized_name(item->getName()));
        }
    }

    LLStringUtil::format_map_t args;
    args["[COUNT]"] = llformat("%d", (S32)mDemos.ids.size());
    mDemos.found_status = addStatusNotes(getString(mDemos.ids.empty() ? "demo_status_none" : "demo_status_found", args), fully_loaded);
    refreshResultList(mDemos);
}

void FSFloaterInventoryOrganizer::findKeyword()
{
    mKeyword.ids.clear();
    mKeyword.rows.clear();

    std::string typed = mKeywordInput->getText();
    LLStringUtil::trim(typed);
    mKeywordText = typed;
    if (typed.empty())
    {
        mKeyword.found_status = getString("kw_status_prompt");
        refreshResultList(mKeyword);
        return;
    }

    LLInventoryModel::cat_array_t cats;
    LLInventoryModel::item_array_t items;
    bool fully_loaded = false;
    if (!collectInventory(cats, items, fully_loaded))
    {
        mKeyword.found_status = getString("inventory_not_ready");
        refreshResultList(mKeyword);
        return;
    }

    // With Regex ticked the text is a regular expression (Perl syntax, any case) searched
    // for anywhere in the name; otherwise it is plain text the name must contain.
    const bool use_regex = mKeywordRegex && mKeywordRegex->getValue().asBoolean();
    boost::regex pattern;
    if (use_regex)
    {
        try
        {
            pattern = boost::regex(typed, boost::regex::perl | boost::regex::icase);
        }
        catch (const std::exception& e)
        {
            LLStringUtil::format_map_t args;
            args["[ERROR]"] = e.what();
            mKeyword.found_status = getString("kw_status_bad_regex", args);
            refreshResultList(mKeyword);
            return;
        }
    }

    const std::string keyword = normalized_name(typed);
    auto name_matches = [&keyword, &pattern, use_regex](const std::string& name)
    {
        if (use_regex)
        {
            return ll_regex_search(name, pattern);
        }
        std::string lower = name;
        LLStringUtil::toLower(lower);
        return lower.find(keyword) != std::string::npos;
    };

    const uuid_vec_t skipped_roots = excludedRoots();
    for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
    {
        if (cat && !LLFolderType::lookupIsProtectedType(cat->getPreferredType())
            && name_matches(cat->getName()) && !isExcluded(cat->getUUID(), skipped_roots))
        {
            mKeyword.ids.push_back(cat->getUUID());
            mKeyword.rows[cat->getUUID()] = makeRow(cat->getUUID(), normalized_name(cat->getName()));
        }
    }
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        if (item && !item->getIsLinkType()
            && name_matches(item->getName()) && !isExcluded(item->getUUID(), skipped_roots))
        {
            mKeyword.ids.push_back(item->getUUID());
            mKeyword.rows[item->getUUID()] = makeRow(item->getUUID(), normalized_name(item->getName()));
        }
    }

    LLStringUtil::format_map_t args;
    args["[COUNT]"] = llformat("%d", (S32)mKeyword.ids.size());
    args["[KEYWORD]"] = typed;
    mKeyword.found_status = addStatusNotes(getString(mKeyword.ids.empty() ? "kw_status_none" : "kw_status_found", args), fully_loaded);
    refreshResultList(mKeyword);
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
    const uuid_vec_t ids = selected_ids(list);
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
    if (!mKeywordText.empty())
    {
        findKeyword();
    }
    mLastDeleteStatus.clear();
}
