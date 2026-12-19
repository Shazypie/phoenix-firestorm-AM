/**
 * @file fsinventoryuuidreport.cpp
 * @brief Writes the UUIDs of selected inventory items into a "UUID Fetch Report" notecard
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

#include "fsinventoryuuidreport.h"

#include "fsbulkupload.h"
#include "llagent.h"
#include "llavatarname.h"
#include "llavatarnamecache.h"
#include "llcoros.h"
#include "lleventcoro.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llinventorytype.h"
#include "llnotificationsutil.h"
#include "llpermissions.h"
#include "lltimer.h"
#include "llviewerinventory.h"

#include <algorithm>
#include <map>
#include <set>

namespace
{
    constexpr F32    FETCH_TIMEOUT = 20.f;      // seconds to wait for folder contents to load
    constexpr F32    NAME_TIMEOUT = 10.f;       // seconds to wait for creator names
    constexpr F32    POLL_INTERVAL = 0.25f;
    constexpr size_t MAX_PART_BYTES = 60000;    // notecards hold at most 64 KB of text

    struct ReportRow
    {
        LLUUID      item_id;
        LLUUID      asset_id;
        LLUUID      creator_id;
        std::string name;
        std::string description;
        std::string type;
        std::string folder;
        time_t      created = 0;
    };

    std::string slt_time(time_t time, bool with_seconds)
    {
        std::string text = with_seconds
            ? "[year,datetime,slt]-[mthnum,datetime,slt]-[day,datetime,slt] [hour,datetime,slt]:[min,datetime,slt]:[second,datetime,slt]"
            : "[year,datetime,slt]-[mthnum,datetime,slt]-[day,datetime,slt] [hour,datetime,slt]:[min,datetime,slt]";
        LLSD substitution;
        substitution["datetime"] = (S32)time;
        LLStringUtil::format(text, substitution);
        return text;
    }

    std::string csv_field(const std::string& value)
    {
        std::string quoted = "\"";
        for (char c : value)
        {
            if (c == '"')
            {
                quoted += "\"\"";
            }
            else if (c == '\n' || c == '\r')
            {
                quoted += ' ';
            }
            else
            {
                quoted += c;
            }
        }
        quoted += '"';
        return quoted;
    }

    std::string type_label(const LLInventoryItem* item)
    {
        std::string label = LLInventoryType::lookupHumanReadable(item->getInventoryType());
        if (label.empty())
        {
            const char* asset_label = LLAssetType::lookupHumanReadable(item->getType());
            label = asset_label ? asset_label : "";
        }
        if (!label.empty())
        {
            label[0] = (char)toupper((unsigned char)label[0]);
        }
        return label;
    }

    // UUIDs may only be reported for items the agent owns with copy, modify and transfer:
    // their own creations, or items others gave them as full permission.
    bool is_reportable(const LLViewerInventoryItem* item)
    {
        const LLPermissions& perm = item->getPermissions();
        return perm.getOwner() == gAgentID
            && (perm.getMaskOwner() & PERM_ITEM_UNRESTRICTED) == PERM_ITEM_UNRESTRICTED
            && item->getAssetUUID().notNull();
    }

    bool folder_loaded(const LLUUID& folder_id)
    {
        const LLViewerInventoryCategory* folder = gInventory.getCategory(folder_id);
        if (!folder || folder->getVersion() == LLViewerInventoryCategory::VERSION_UNKNOWN)
        {
            return false;
        }
        LLInventoryModel::cat_array_t cats;
        LLInventoryModel::item_array_t items;
        gInventory.collectDescendents(folder_id, cats, items, LLInventoryModel::EXCLUDE_TRASH);
        for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
        {
            if (cat && cat->getVersion() == LLViewerInventoryCategory::VERSION_UNKNOWN)
            {
                return false;
            }
        }
        return true;
    }

    std::string creator_name(const LLUUID& creator_id)
    {
        LLAvatarName av_name;
        if (creator_id.notNull() && LLAvatarNameCache::get(creator_id, &av_name))
        {
            return av_name.getCompleteName();
        }
        return std::string();
    }

    void report_coro(uuid_vec_t ids)
    {
        // Load the contents of the selected folders first.
        std::vector<LLUUID> folders;
        for (const LLUUID& id : ids)
        {
            if (gInventory.getCategory(id))
            {
                folders.push_back(id);
                if (!folder_loaded(id))
                {
                    LLInventoryModelBackgroundFetch::instance().start(id, true);
                }
            }
        }
        for (F32 waited = 0.f; waited < FETCH_TIMEOUT; waited += POLL_INTERVAL)
        {
            bool all_loaded = true;
            for (const LLUUID& id : folders)
            {
                all_loaded = all_loaded && folder_loaded(id);
            }
            if (all_loaded)
            {
                break;
            }
            llcoro::suspendUntilTimeout(POLL_INTERVAL);
        }

        // Gather the items: selected ones, and everything inside selected folders.
        std::vector<LLViewerInventoryItem*> candidates;
        std::vector<std::string> empty_folders;
        for (const LLUUID& id : ids)
        {
            if (LLViewerInventoryCategory* cat = gInventory.getCategory(id))
            {
                LLInventoryModel::cat_array_t cats;
                LLInventoryModel::item_array_t items;
                gInventory.collectDescendents(id, cats, items, LLInventoryModel::EXCLUDE_TRASH);
                if (items.empty())
                {
                    empty_folders.push_back(cat->getName());
                    continue;
                }
                for (const LLPointer<LLViewerInventoryItem>& item : items)
                {
                    candidates.push_back(item.get());
                }
            }
            else if (LLViewerInventoryItem* item = gInventory.getItem(id))
            {
                candidates.push_back(item);
            }
        }

        std::vector<ReportRow> rows;
        std::set<LLUUID> seen;
        S32 skipped = 0;
        for (LLViewerInventoryItem* item : candidates)
        {
            if (!item)
            {
                continue;
            }
            // A link stands for the item it points to.
            if (item->getIsLinkType())
            {
                item = item->getLinkedItem();
                if (!item)
                {
                    continue;
                }
            }
            if (!seen.insert(item->getUUID()).second)
            {
                continue;
            }
            if (!is_reportable(item))
            {
                ++skipped;
                continue;
            }
            ReportRow row;
            row.item_id = item->getUUID();
            row.asset_id = item->getAssetUUID();
            row.creator_id = item->getCreatorUUID();
            row.name = item->getName();
            row.description = item->getDescription();
            row.type = type_label(item);
            row.folder = make_inventory_path(item->getParentUUID());
            row.created = item->getCreationDate();
            rows.push_back(row);
        }

        LLSD args;
        args["SKIPPED_TEXT"] = skipped > 0
            ? llformat(" Skipped %d items that are not full permission (copy, modify and transfer) for you.", skipped)
            : std::string();
        std::string empty_text;
        if (!empty_folders.empty())
        {
            empty_text = " Left out empty folders: ";
            for (size_t i = 0; i < empty_folders.size(); ++i)
            {
                empty_text += (i ? ", \"" : "\"") + empty_folders[i] + "\"";
            }
            empty_text += ".";
        }
        args["EMPTY_TEXT"] = empty_text;

        if (rows.empty())
        {
            LLNotificationsUtil::add("FSUUIDReportNothing", args);
            return;
        }

        // Wait a little for creator names to arrive; the creator UUID is listed either way.
        std::set<LLUUID> creators;
        for (const ReportRow& row : rows)
        {
            if (row.creator_id.notNull())
            {
                creators.insert(row.creator_id);
            }
        }
        for (F32 waited = 0.f; waited < NAME_TIMEOUT; waited += POLL_INTERVAL)
        {
            bool all_known = true;
            for (const LLUUID& creator_id : creators)
            {
                LLAvatarName av_name;
                // Asks the server for names that are not cached yet.
                all_known = LLAvatarNameCache::get(creator_id, &av_name) && all_known;
            }
            if (all_known)
            {
                break;
            }
            llcoro::suspendUntilTimeout(POLL_INTERVAL);
        }

        std::sort(rows.begin(), rows.end(), [](const ReportRow& a, const ReportRow& b)
            {
                if (a.folder != b.folder)
                {
                    return LLStringUtil::compareDict(a.folder, b.folder) < 0;
                }
                return LLStringUtil::compareDict(a.name, b.name) < 0;
            });

        const time_t now = time_corrected();
        const std::string stamp = slt_time(now, true);
        const std::string base_name = "UUID Fetch Report " + stamp;
        const std::string header =
            "UUID Fetch Report\n"
            "Generated: " + stamp + " SLT\n"
            "Items: " + std::to_string(rows.size()) + " (full permission only)\n"
            "\n"
            "Name,Description,Type,UUID,Created (SLT),Created By,Creator UUID,Item UUID,Folder\n";

        std::vector<std::string> parts;
        std::string current = header;
        for (const ReportRow& row : rows)
        {
            std::string creator = creator_name(row.creator_id);
            std::string line = csv_field(row.name) + ","
                + csv_field(row.description) + ","
                + csv_field(row.type) + ","
                + row.asset_id.asString() + ","
                + csv_field(row.created > 0 ? slt_time(row.created, false) : std::string()) + ","
                + csv_field(creator) + ","
                + row.creator_id.asString() + ","
                + row.item_id.asString() + ","
                + csv_field(row.folder) + "\n";
            if (current.size() + line.size() > MAX_PART_BYTES && current.size() > header.size())
            {
                parts.push_back(current);
                current = header;
            }
            current += line;
        }
        parts.push_back(current);

        for (size_t i = 0; i < parts.size(); ++i)
        {
            const std::string name = parts.size() > 1
                ? llformat("%s (%d of %d)", base_name.c_str(), (S32)i + 1, (S32)parts.size())
                : base_name;
            const bool last = i + 1 == parts.size();
            LLSD done_args = args;
            done_args["NAME"] = name;
            done_args["COUNT"] = (S32)rows.size();
            FSBulkUpload::createNotecardFromText(name, parts[i], LLUUID::null,
                [done_args, last](const LLUUID& item_id)
                {
                    // Failures are reported by the notecard upload itself.
                    if (item_id.notNull() && last)
                    {
                        LLNotificationsUtil::add("FSUUIDReportCreated", done_args);
                    }
                });
        }
    }
}

void FSInventoryUUIDReport::create(const uuid_vec_t& ids)
{
    if (ids.empty())
    {
        return;
    }
    if (gInventory.findCategoryUUIDForType(LLFolderType::FT_NOTECARD).isNull())
    {
        LLSD args;
        args["NAME"] = "UUID Fetch Report";
        args["REASON"] = "your Notecards folder was not found";
        LLNotificationsUtil::add("FSUUIDReportFailed", args);
        return;
    }
    LLCoros::instance().launch("FSInventoryUUIDReport", [ids]() { report_coro(ids); });
}
