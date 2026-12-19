/**
 * @file fsmcptoolsscripts.cpp
 * @brief MCP tools for scripts, notecards and the contents of objects.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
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
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "fsmcptools.h"

#include "llagent.h"
#include "lldir.h"
#include "lldiriterator.h"
#include "llinventorymodel.h"
#include "llsdutil.h"
#include "llselectmgr.h"
#include "lltooldraganddrop.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "message.h"
#include "rlvhandler.h"
#include "rlvlocks.h"

#include <boost/regex.hpp>

#include <algorithm>

using namespace FSMCPTools;

namespace
{
    constexpr F32 CONTENTS_TIMEOUT = 20.f;

    LLUUID object_arg(const LLSD& args)
    {
        return args.has("object_id") ? args["object_id"].asUUID() : LLUUID::null;
    }

    std::string backups()
    {
        return gDirUtilp->getExpandedFilename(LL_PATH_PER_SL_ACCOUNT, "mcp_backups");
    }

    LLSD read_text(const LLSD& args, LLAssetType::EType type)
    {
        const LLPointer<LLViewerInventoryItem> item = anyItem(args);
        if (item->getType() != type)
        {
            fail(item->getName() + (type == LLAssetType::AT_LSL_TEXT ? " is not a script." : " is not a notecard."));
        }
        LLSD result = itemToSD(item);
        result["text"] = readText(object_arg(args), item);
        return result;
    }

    LLSD replace_text(const LLSD& args, LLAssetType::EType type, const std::string& text)
    {
        if (anyItem(args)->getType() != type)
        {
            fail(type == LLAssetType::AT_LSL_TEXT ? "That item is not a script." : "That item is not a notecard.");
        }
        return saveText(object_arg(args), args["item_id"].asUUID(), text);
    }

    LLSD edit_text(const LLSD& args, LLAssetType::EType type)
    {
        std::string text = readText(object_arg(args), anyItem(args));
        S32 number = 0;
        for (const LLSD& edit : llsd::inArray(args["edits"]))
        {
            ++number;
            const std::string find = edit["find"].asString();
            if (find.empty() || !edit.has("replace"))
            {
                fail(llformat("Edit %d needs \"find\" and \"replace\".", number));
            }
            const size_t at = text.find(find);
            if (at == std::string::npos)
            {
                fail(llformat("Edit %d: that text was not found. Nothing was changed.", number));
            }
            if (text.find(find, at + 1) != std::string::npos)
            {
                fail(llformat("Edit %d: that text occurs more than once. Include more of the text around it. Nothing was changed.", number));
            }
            text.replace(at, find.size(), edit["replace"].asString());
        }
        if (number == 0)
        {
            fail("Give at least one edit.");
        }
        return replace_text(args, type, text);
    }

    LLSD create(const LLSD& args, LLAssetType::EType type)
    {
        return createText(object_arg(args), inventoryFolder(args, "folder_id", type), type, args["name"].asString(),
                          args["text"].asString(), args["lua"].asBoolean(), !args.has("running") || args["running"].asBoolean());
    }

    // Calls found(item, line number, line) for each line; stops when it returns false.
    LLSD search_lines(const LLSD& args, const std::function<bool(const TextItem&, S32, const std::string&)>& found)
    {
        LLSD skipped = LLSD::emptyArray();
        for (const TextItem& entry : textItems(args))
        {
            std::string text;
            try
            {
                text = readText(object_arg(args), entry.item);
            }
            catch (const Error& e)
            {
                skipped.append(e.what());
                continue;
            }
            std::istringstream lines(text);
            std::string line;
            for (S32 number = 1; std::getline(lines, line); ++number)
            {
                if (!found(entry, number, line))
                {
                    return skipped;
                }
            }
        }
        return skipped;
    }

    LLSD search_in_scripts(const LLSD& args)
    {
        const S32 most = limit(args, 100, 500);
        std::string wanted = args["text"].asString();
        if (wanted.empty())
        {
            fail("Give the text to look for.");
        }
        LLStringUtil::toLower(wanted);
        LLSD matches = LLSD::emptyArray();
        const LLSD skipped = search_lines(args, [&](const TextItem& entry, S32 number, const std::string& line)
        {
            std::string lower = line;
            LLStringUtil::toLower(lower);
            if (lower.find(wanted) != std::string::npos)
            {
                matches.append(llsd::map("item_id", entry.item->getUUID(), "path", entry.path, "line", number, "text", line));
            }
            return (S32)matches.size() < most;
        });
        return llsd::map("matches", matches, "could_not_read", skipped);
    }

    LLSD find_uuids_in_scripts(const LLSD& args)
    {
        const S32 most = limit(args, 200, 1000);
        static const boost::regex pattern("[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}");
        LLSD matches = LLSD::emptyArray();
        const LLSD skipped = search_lines(args, [&](const TextItem& entry, S32 number, const std::string& line)
        {
            for (boost::sregex_iterator it(line.begin(), line.end(), pattern), end; it != end; ++it)
            {
                matches.append(llsd::map("uuid", it->str(), "item_id", entry.item->getUUID(), "path", entry.path, "line", number, "text", line));
            }
            return (S32)matches.size() < most;
        });
        return llsd::map("uuids", matches, "could_not_read", skipped);
    }

    LLSD restore_previous_version(const LLSD& args)
    {
        const std::string id = args["item_id"].asUUID().asString();
        if (!args.has("backup"))
        {
            LLSD list = LLSD::emptyArray();
            LLDirIterator files(backups(), id + "_*");
            std::string file;
            while (files.next(file))
            {
                list.append(file);
            }
            return llsd::map("backups", list);
        }
        const std::string backup = args["backup"].asString();
        // Only this item's own backups, by name.
        static const boost::regex name("[0-9a-f-]{36}_[0-9]{8}-[0-9]{6}\\.(lsl|txt)");
        if (!boost::regex_match(backup, name) || backup.compare(0, id.size(), id) != 0)
        {
            fail("That is not a backup of this item. Leave out backup to list them.");
        }
        return saveText(object_arg(args), args["item_id"].asUUID(), readFile(gDirUtilp->add(backups(), backup), 1024 * 1024));
    }

    void send_script_message(const LLSD& args, bool reset)
    {
        const LLUUID object_id = args["object_id"].asUUID();
        const LLPointer<LLViewerInventoryItem> item = contentItem(object_id, args["item_id"].asUUID());
        if (item->getType() != LLAssetType::AT_LSL_TEXT)
        {
            fail(item->getName() + " is not a script.");
        }
        LLViewerObject* object = objectById(object_id);
        requireModify(object);
        if (rlv_handler_t::isEnabled() && gRlvAttachmentLocks.isLockedAttachment(object->getRootEdit()))
        {
            fail("RLV has locked this attachment.");
        }
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(reset ? _PREHASH_ScriptReset : _PREHASH_SetScriptRunning);
        msg->nextBlockFast(_PREHASH_AgentData);
        msg->addUUIDFast(_PREHASH_AgentID, gAgentID);
        msg->addUUIDFast(_PREHASH_SessionID, gAgentSessionID);
        msg->nextBlockFast(_PREHASH_Script);
        msg->addUUIDFast(_PREHASH_ObjectID, object_id);
        msg->addUUIDFast(_PREHASH_ItemID, item->getUUID());
        if (!reset)
        {
            msg->addBOOLFast(_PREHASH_Running, args["running"].asBoolean());
        }
        msg->sendReliable(object->getRegion()->getHost());
    }

    LLSD errors_since(S32 since, const LLUUID& object_id, S32 most)
    {
        std::set<LLUUID> parts;
        if (object_id.notNull())
        {
            for (LLViewerObject* part : linkset(objectById(object_id)->getRootEdit()))
            {
                parts.insert(part->getID());
            }
        }
        return getEvents(since, most, [&parts](const LLSD& event)
        {
            return event["kind"].asString() == "script_error" && (parts.empty() || parts.count(event["from_id"].asUUID()));
        });
    }

    LLSD run_script(const LLSD& args)
    {
        const S32 before = getEvents(0, 1, [](const LLSD&) { return false; })["latest"].asInteger();
        const LLUUID object_id = args["object_id"].asUUID();
        const LLUUID item_id = args["item_id"].asUUID();
        LLSD result = saveText(object_id, item_id, readText(object_id, contentItem(object_id, item_id)));
        if (!result["compiled"].asBoolean())
        {
            return result;
        }
        LLSD start = args;
        start["running"] = true;
        send_script_message(start, false);
        waitUntil(5.f, [] { return false; }); // time for early errors
        result["runtime_errors"] = errors_since(before, object_id, 50)["events"];
        return result;
    }

    // ---- Contents ----

    LLSD list_object_contents(const LLSD& args)
    {
        const LLUUID id = part(args)->getID();
        LLSD items = LLSD::emptyArray();
        for (const LLPointer<LLViewerInventoryItem>& item : objectContents(id))
        {
            items.append(itemToSD(item));
        }
        return llsd::map("object_id", id, "items", items);
    }

    // Waits for the region to confirm a change by sending the contents again.
    bool contents_become(const LLUUID& object_id, const std::function<bool(const std::vector<LLPointer<LLViewerInventoryItem>>&)>& test)
    {
        LLTimer timer;
        while (timer.getElapsedTimeF32() < CONTENTS_TIMEOUT)
        {
            waitUntil(1.f, [] { return false; });
            if (test(objectContents(object_id)))
            {
                return true;
            }
        }
        return false;
    }

    LLSD add_to_object(const LLSD& args)
    {
        const LLUUID object_id = part(args)->getID();
        requireModify(objectById(object_id));
        const size_t before = objectContents(object_id).size();
        const uuid_vec_t items = ids(args["item_ids"]);

        // Check everything first, so nothing is half done.
        for (const LLUUID& id : items)
        {
            LLViewerInventoryItem* item = inventoryItem(id);
            if (!LLToolDragAndDrop::isInventoryDropAcceptable(objectById(object_id), item))
            {
                fail(item->getName() + " can't be put in this object.");
            }
        }
        LLSD moved = LLSD::emptyArray();
        for (const LLUUID& id : items)
        {
            LLViewerInventoryItem* item = inventoryItem(id);
            if (!item->getPermissions().allowCopyBy(gAgentID))
            {
                moved.append(item->getName());
            }
            if (item->getType() == LLAssetType::AT_LSL_TEXT)
            {
                LLToolDragAndDrop::dropScript(objectById(object_id), item, !args.has("running") || args["running"].asBoolean(),
                                              LLToolDragAndDrop::SOURCE_AGENT, gAgentID);
            }
            else
            {
                LLToolDragAndDrop::dropInventory(objectById(object_id), item, LLToolDragAndDrop::SOURCE_AGENT, gAgentID);
            }
        }
        const bool confirmed = contents_become(object_id, [&](const auto& contents) { return contents.size() >= before + items.size(); });
        LLSD result = list_object_contents(llsd::map("object_id", object_id));
        result["confirmed"] = confirmed;
        result["moved_out_of_inventory"] = moved;
        return result;
    }

    LLSD copy_from_object(const LLSD& args)
    {
        const LLUUID object_id = args["object_id"].asUUID();
        const LLUUID folder = inventoryFolder(args, "folder_id", LLAssetType::AT_NONE);
        const auto contents = objectContents(object_id);
        const uuid_vec_t wanted = ids(args["item_ids"]);
        for (const LLUUID& id : wanted)
        {
            const auto found = std::find_if(contents.begin(), contents.end(), [&id](const auto& item) { return item->getUUID() == id; });
            if (found == contents.end())
            {
                fail("There is no item " + id.asString() + " in that object.");
            }
            const LLPermissions& perm = (*found)->getPermissions();
            if (!perm.allowCopyBy(gAgentID) || !perm.allowTransferTo(gAgentID))
            {
                fail((*found)->getName() + " can't be copied, so taking it would remove it from the object.");
            }
        }
        for (const LLUUID& id : wanted)
        {
            objectById(object_id)->moveInventory(folder, id);
        }
        return llsd::map("ok", true, "folder_id", folder);
    }

    LLSD update_content_item(const LLSD& args, const std::function<void(LLViewerInventoryItem*)>& change)
    {
        const LLUUID object_id = args["object_id"].asUUID();
        const LLUUID item_id = args["item_id"].asUUID();
        LLPointer<LLViewerInventoryItem> item = contentItem(object_id, item_id);
        LLViewerObject* object = objectById(object_id);
        requireModify(object);
        if (!gAgent.allowOperation(PERM_MODIFY, item->getPermissions(), GP_OBJECT_MANIPULATE))
        {
            fail("You don't have permission to modify " + item->getName() + ".");
        }
        change(item);
        object->updateInventory(item, TASK_INVENTORY_ITEM_KEY, false);

        LLPointer<LLViewerInventoryItem> now;
        const bool confirmed = contents_become(object_id, [&](const auto& contents)
        {
            for (const auto& entry : contents)
            {
                if (entry->getUUID() == item_id)
                {
                    now = entry;
                    return entry->getName() == item->getName() && entry->getDescription() == item->getDescription()
                        && entry->getPermissions().getMaskNextOwner() == item->getPermissions().getMaskNextOwner();
                }
            }
            return false;
        });
        if (!confirmed)
        {
            fail("The region did not confirm the change. Check with list_object_contents.");
        }
        return itemToSD(now);
    }

    LLSD remove_object_item(const LLSD& args)
    {
        const LLUUID object_id = args["object_id"].asUUID();
        const uuid_vec_t wanted = ids(args["item_ids"]);
        const auto contents = objectContents(object_id);
        for (const LLUUID& id : wanted)
        {
            if (std::none_of(contents.begin(), contents.end(), [&id](const auto& item) { return item->getUUID() == id; }))
            {
                fail("There is no item " + id.asString() + " in that object. Nothing was removed.");
            }
        }
        LLViewerObject* object = objectById(object_id);
        requireModify(object);
        for (const LLUUID& id : wanted)
        {
            object->removeInventory(id);
        }
        return list_object_contents(llsd::map("object_id", object_id));
    }
}

void FSMCPTools::registerScriptTools(Registry& tools)
{
    tools["read_script"] = [](const LLSD& args) { return read_text(args, LLAssetType::AT_LSL_TEXT); };
    tools["read_notecard"] = [](const LLSD& args) { return read_text(args, LLAssetType::AT_NOTECARD); };
    tools["create_script"] = [](const LLSD& args) { return create(args, LLAssetType::AT_LSL_TEXT); };
    tools["create_notecard"] = [](const LLSD& args) { return create(args, LLAssetType::AT_NOTECARD); };
    tools["edit_script"] = [](const LLSD& args) { return edit_text(args, LLAssetType::AT_LSL_TEXT); };
    tools["edit_notecard"] = [](const LLSD& args) { return edit_text(args, LLAssetType::AT_NOTECARD); };
    tools["replace_script"] = [](const LLSD& args) { return replace_text(args, LLAssetType::AT_LSL_TEXT, args["text"].asString()); };
    tools["replace_notecard"] = [](const LLSD& args) { return replace_text(args, LLAssetType::AT_NOTECARD, args["text"].asString()); };
    tools["search_in_scripts"] = search_in_scripts;
    tools["find_uuids_in_scripts"] = find_uuids_in_scripts;
    tools["compile_script"] = [](const LLSD& args)
    {
        return replace_text(args, LLAssetType::AT_LSL_TEXT, readText(object_arg(args), anyItem(args)));
    };
    tools["set_script_running"] = [](const LLSD& args) { send_script_message(args, false); return LLSD(); };
    tools["reset_script"] = [](const LLSD& args) { send_script_message(args, true); return LLSD(); };
    tools["get_script_errors"] = [](const LLSD& args) { return errors_since(0, object_arg(args), limit(args, 50, 500)); };
    tools["restore_previous_version"] = restore_previous_version;
    tools["run_script"] = run_script;

    tools["list_object_contents"] = list_object_contents;
    tools["add_to_object"] = add_to_object;
    tools["copy_from_object"] = copy_from_object;
    tools["rename_object_item"] = [](const LLSD& args)
    {
        std::string name = args["name"].asString();
        LLInventoryObject::correctInventoryName(name);
        if (name.empty())
        {
            fail("Give it a name.");
        }
        return update_content_item(args, [name](LLViewerInventoryItem* item) { item->rename(name); });
    };
    tools["set_object_item_description"] = [](const LLSD& args)
    {
        return update_content_item(args, [&args](LLViewerInventoryItem* item) { item->setDescription(args["description"].asString()); });
    };
    tools["set_object_item_permissions"] = [](const LLSD& args)
    {
        return update_content_item(args, [&args](LLViewerInventoryItem* item)
        {
            LLPermissions perm = item->getPermissions();
            applyPermissionArgs(perm, args);
            item->setPermissions(perm);
            item->setFlags(item->getFlags() | LLInventoryItemFlags::II_FLAGS_PERM_OVERWRITE_MASK);
        });
    };
    tools["remove_object_item"] = remove_object_item;
}
