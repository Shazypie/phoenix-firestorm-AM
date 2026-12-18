/**
 * @file fsmcptoolsinventory.cpp
 * @brief MCP tools for inventory and finding things by UUID.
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
#include "roles_constants.h"
#include "llavatarname.h"
#include "llavatarnamecache.h"
#include "llcachename.h"
#include "llfoldertype.h"
#include "llinventoryfunctions.h"
#include "llpermissionsflags.h"
#include "llinventorymodel.h"
#include "llsdutil.h"
#include "lltimer.h"
#include "llviewerfoldertype.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"

#include <algorithm>
#include <map>

using namespace FSMCPTools;

namespace
{
    struct Move
    {
        LLUUID id;
        std::string folder; // name, created inside the planned folder if needed
    };
    struct Plan
    {
        LLUUID folder;
        std::vector<Move> moves;
    };
    std::map<LLUUID, Plan> sPlans;

    LLSD folder_to_sd(const LLViewerInventoryCategory* folder)
    {
        return llsd::map("folder_id", folder->getUUID(), "name", folder->getName(), "parent_id", folder->getParentUUID());
    }

    bool in_trash(const LLUUID& id)
    {
        return gInventory.isObjectDescendentOf(id, gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH));
    }

    // The item or folder itself, not what a link points to. Refuses what isn't the user's own.
    LLPointer<LLInventoryObject> own_object(const LLUUID& id)
    {
        LLInventoryObject* object = gInventory.getObject(id);
        if (!object)
        {
            fail("There is no inventory item or folder " + id.asString() + ".");
        }
        if (!gInventory.isObjectDescendentOf(id, gInventory.getRootFolderID()) || id == gInventory.getRootFolderID())
        {
            fail(object->getName() + " is not in My Inventory.");
        }
        return object;
    }

    void check_can_move(const LLUUID& id)
    {
        const LLPointer<LLInventoryObject> object = own_object(id);
        if (const LLViewerInventoryCategory* folder = gInventory.getCategory(id))
        {
            if (LLFolderType::lookupIsProtectedType(folder->getPreferredType()))
            {
                fail(folder->getName() + " is a system folder and can't be moved or changed.");
            }
        }
    }

    void check_folder(const LLUUID& id)
    {
        if (!gInventory.getCategory(id))
        {
            fail("There is no inventory folder " + id.asString() + ".");
        }
        own_object(id == gInventory.getRootFolderID() ? gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH) : id);
    }

    LLUUID make_folder(const LLUUID& parent, const std::string& name)
    {
        std::string clean = name;
        LLInventoryObject::correctInventoryName(clean);
        if (clean.empty())
        {
            fail("Give the folder a name.");
        }
        AnswerPtr answer = std::make_shared<Answer>();
        gInventory.createNewCategory(parent, LLFolderType::FT_NONE, clean, [answer](const LLUUID& id) { answer->set(id); });
        const LLUUID id = waitFor(answer, 30.f, "Creating the folder").asUUID();
        if (id.isNull())
        {
            fail("Second Life would not create the folder " + clean + ".");
        }
        return id;
    }

    void move_to(const uuid_vec_t& list, const LLUUID& folder)
    {
        check_folder(folder);
        for (const LLUUID& id : list)
        {
            check_can_move(id);
            if (id == folder || gInventory.isObjectDescendentOf(folder, id))
            {
                fail("A folder can't be moved into itself.");
            }
        }
        for (const LLUUID& id : list)
        {
            if (LLViewerInventoryItem* item = gInventory.getItem(id))
            {
                gInventory.changeItemParent(item, folder, false);
            }
            else if (LLViewerInventoryCategory* category = gInventory.getCategory(id))
            {
                gInventory.changeCategoryParent(category, folder, false);
            }
        }
        gInventory.notifyObservers();
    }

    LLSD rename_item(const LLSD& args)
    {
        const LLUUID id = args["item_id"].asUUID();
        check_can_move(id);
        std::string name = args["name"].asString();
        LLInventoryObject::correctInventoryName(name);
        if (name.empty())
        {
            fail("Give it a name.");
        }
        if (gInventory.getCategory(id))
        {
            rename_category(&gInventory, id, name);
            return LLSD();
        }
        if (!gAgent.allowOperation(PERM_MODIFY, gInventory.getItem(id)->getPermissions(), GP_OBJECT_MANIPULATE))
        {
            fail("You don't have permission to rename it.");
        }
        AnswerPtr answer = std::make_shared<Answer>();
        update_inventory_item(id, llsd::map("name", name),
            new LLBoostFuncInventoryCallback([answer](const LLUUID& done) { answer->set(done); }));
        waitFor(answer, 30.f, "Renaming");
        return itemToSD(gInventory.getItem(id));
    }

    LLSD copy_items(const LLSD& args)
    {
        const LLUUID folder = args["folder_id"].asUUID();
        check_folder(folder);
        const uuid_vec_t list = ids(args["item_ids"]);
        for (const LLUUID& id : list)
        {
            if (!inventoryItem(id)->getPermissions().allowCopyBy(gAgentID))
            {
                fail(inventoryItem(id)->getName() + " can't be copied.");
            }
        }
        LLSD copies = LLSD::emptyArray();
        for (const LLUUID& id : list)
        {
            AnswerPtr answer = std::make_shared<Answer>();
            LLViewerInventoryItem* item = inventoryItem(id);
            copy_inventory_item(gAgentID, item->getPermissions().getOwner(), item->getUUID(), folder, std::string(),
                new LLBoostFuncInventoryCallback([answer](const LLUUID& copy) { answer->set(copy); }));
            copies.append(waitFor(answer, 30.f, "Copying"));
        }
        return llsd::map("item_ids", copies);
    }

    LLSD create_link(const LLSD& args)
    {
        const LLUUID folder = args["folder_id"].asUUID();
        check_folder(folder);
        for (const LLUUID& id : ids(args["item_ids"]))
        {
            own_object(id);
            link_inventory_object(folder, gInventory.getLinkedItemID(id), LLPointer<LLInventoryCallback>(nullptr));
        }
        return LLSD();
    }

    LLSD set_item_permissions(const LLSD& args)
    {
        LLPointer<LLViewerInventoryItem> item = new LLViewerInventoryItem(inventoryItem(args["item_id"].asUUID()));
        own_object(item->getUUID());
        LLPermissions perm = item->getPermissions();
        applyPermissionArgs(perm, args);
        item->setPermissions(perm);
        if (item->getType() == LLAssetType::AT_OBJECT)
        {
            // The contents take these permissions when the object is next placed in the world.
            item->setFlags(item->getFlags() | LLInventoryItemFlags::II_FLAGS_OBJECT_SLAM_PERM
                | LLInventoryItemFlags::II_FLAGS_OBJECT_PERM_OVERWRITE_NEXT_OWNER
                | LLInventoryItemFlags::II_FLAGS_OBJECT_PERM_OVERWRITE_GROUP
                | LLInventoryItemFlags::II_FLAGS_OBJECT_PERM_OVERWRITE_EVERYONE);
        }
        item->updateServer(false);
        gInventory.updateItem(item);
        gInventory.notifyObservers();
        return itemToSD(item);
    }

    void items_below(const LLSD& args, LLInventoryModel::cat_array_t& folders, LLInventoryModel::item_array_t& items)
    {
        const LLUUID folder = inventoryFolder(args, "folder_id", LLAssetType::AT_NONE);
        loadFolder(folder);
        gInventory.collectDescendents(folder, folders, items, LLInventoryModel::EXCLUDE_TRASH);
    }

    LLSD find_duplicates(const LLSD& args)
    {
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        items_below(args, folders, items);
        std::map<std::string, std::vector<LLUUID>> groups;
        for (const auto& item : items)
        {
            // Objects get a new asset each time they are taken, so only same-asset items match.
            if (!item->getIsLinkType() && item->getAssetUUID().notNull())
            {
                groups[llformat("%d/", (S32)item->getType()) + item->getAssetUUID().asString() + "/" + item->getName()].push_back(item->getUUID());
            }
        }
        const S32 most = limit(args, 100, 500);
        LLSD found = LLSD::emptyArray();
        for (const auto& [key, list] : groups)
        {
            if (list.size() < 2 || (S32)found.size() >= most)
            {
                continue;
            }
            LLSD copies = LLSD::emptyArray();
            for (const LLUUID& id : list)
            {
                copies.append(llsd::map("item_id", id, "path", make_inventory_path(id), "worn", get_is_item_worn(id)));
            }
            found.append(copies);
        }
        return llsd::map("duplicates", found);
    }

    LLSD plan_organization(const LLSD& args)
    {
        const LLUUID folder = args["folder_id"].asUUID();
        check_folder(folder);
        loadFolder(folder);
        LLInventoryModel::cat_array_t* folders = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        gInventory.getDirectDescendentsOf(folder, folders, items);

        Plan plan{ folder, {} };
        LLSD preview = LLSD::emptyArray();
        for (const LLPointer<LLViewerInventoryItem>& item : *items)
        {
            std::string target;
            for (const LLSD& rule : llsd::inArray(args["rules"]))
            {
                if (!rule.has("folder") || !(rule.has("name_contains") || rule.has("type")))
                {
                    fail("Each rule needs a \"folder\" name, and \"name_contains\" or \"type\".");
                }
                std::string name = item->getName(), text = rule["name_contains"].asString();
                LLStringUtil::toLower(name);
                LLStringUtil::toLower(text);
                if ((text.empty() || name.find(text) != std::string::npos)
                    && (!rule.has("type") || rule["type"].asString() == LLAssetType::lookup(item->getType())))
                {
                    target = rule["folder"].asString();
                    break;
                }
            }
            if (target.empty() && !args.has("rules") && !item->getIsLinkType())
            {
                const std::string type = LLAssetType::lookupHumanReadable(item->getType());
                target = type.empty() ? "" : type + "s";
                LLStringUtil::capitalize(target);
            }
            if (!target.empty())
            {
                plan.moves.push_back({ item->getUUID(), target });
                preview.append(llsd::map("item_id", item->getUUID(), "name", item->getName(), "to", target));
            }
        }
        sPlans.clear(); // only the newest plan can be applied
        const LLUUID id = LLUUID::generateNewID();
        sPlans[id] = plan;
        return llsd::map("plan_id", id, "folder_id", folder, "moves", preview);
    }

    LLSD apply_organization(const LLSD& args)
    {
        const auto found = sPlans.find(args["plan_id"].asUUID());
        if (found == sPlans.end())
        {
            fail("That plan is no longer current. Make a new one with plan_organization.");
        }
        const Plan plan = found->second;
        sPlans.erase(found);
        std::map<std::string, uuid_vec_t> targets;
        S32 skipped = 0;
        for (const Move& move : plan.moves)
        {
            // Leave anything the user moved since the preview.
            const LLViewerInventoryItem* item = gInventory.getItem(move.id);
            if (item && item->getParentUUID() == plan.folder)
            {
                targets[move.folder].push_back(move.id);
            }
            else
            {
                ++skipped;
            }
        }
        for (const auto& [name, list] : targets)
        {
            LLInventoryModel::cat_array_t* folders = nullptr;
            LLInventoryModel::item_array_t* items = nullptr;
            gInventory.getDirectDescendentsOf(plan.folder, folders, items);
            LLUUID target;
            if (folders)
            {
                for (const auto& folder : *folders)
                {
                    if (folder->getName() == name)
                    {
                        target = folder->getUUID();
                    }
                }
            }
            move_to(list, target.notNull() ? target : make_folder(plan.folder, name));
        }
        return llsd::map("moved", (S32)plan.moves.size() - skipped, "skipped", skipped);
    }

    LLSD trash_items(const LLSD& args)
    {
        const uuid_vec_t list = ids(args["item_ids"]);
        for (const LLUUID& id : list)
        {
            check_can_move(id);
            const bool removable = gInventory.getCategory(id) ? get_is_category_removable(&gInventory, id)
                                                             : get_is_item_removable(&gInventory, id, true);
            if (!removable)
            {
                fail(gInventory.getObject(id)->getName() + " is worn or protected, so it can't go to Trash. Nothing was moved.");
            }
        }
        move_to(list, gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH));
        return LLSD();
    }

    LLSD restore_from_trash(const LLSD& args)
    {
        for (const LLUUID& id : ids(args["item_ids"]))
        {
            if (!in_trash(id))
            {
                fail(id.asString() + " is not in Trash.");
            }
        }
        for (const LLUUID& id : ids(args["item_ids"]))
        {
            const LLViewerInventoryItem* item = gInventory.getItem(id);
            move_to({ id }, args.has("folder_id") ? args["folder_id"].asUUID()
                : item ? gInventory.findCategoryUUIDForType(LLFolderType::assetTypeToFolderType(item->getType()))
                       : gInventory.getRootFolderID());
        }
        return LLSD();
    }

    LLSD delete_permanently(const LLSD& args)
    {
        const uuid_vec_t list = ids(args["item_ids"]);
        for (const LLUUID& id : list)
        {
            check_can_move(id);
            const bool removable = gInventory.getCategory(id) ? get_is_category_removable(&gInventory, id)
                                                             : get_is_item_removable(&gInventory, id, true);
            if (!removable)
            {
                fail(gInventory.getObject(id)->getName() + " is worn or protected. Nothing was deleted.");
            }
        }
        for (const LLUUID& id : list)
        {
            remove_inventory_object(id, nullptr);
        }
        return LLSD();
    }

    // ---- UUIDs ----

    LLSD get_inventory_uuids(const LLSD& args)
    {
        const LLUUID folder = inventoryFolder(args, "folder_id", LLAssetType::AT_NONE);
        loadFolder(folder);
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        if (args["recursive"].asBoolean())
        {
            gInventory.collectDescendents(folder, folders, items, LLInventoryModel::EXCLUDE_TRASH);
        }
        else
        {
            LLInventoryModel::cat_array_t* f = nullptr;
            LLInventoryModel::item_array_t* i = nullptr;
            gInventory.getDirectDescendentsOf(folder, f, i);
            folders = f ? *f : folders;
            items = i ? *i : items;
        }
        const size_t most = (size_t)limit(args, 500, 5000);
        LLSD list = LLSD::emptyArray();
        for (size_t n = 0; n < items.size() && n < most; ++n)
        {
            LLSD entry = llsd::map("item_id", items[n]->getUUID(), "name", items[n]->getName(), "type", LLAssetType::lookup(items[n]->getType()));
            if (visibleAsset(items[n]).notNull())
            {
                entry["asset_id"] = visibleAsset(items[n]);
            }
            list.append(entry);
        }
        LLSD folder_list = LLSD::emptyArray();
        for (size_t n = 0; n < folders.size() && n < most; ++n)
        {
            folder_list.append(folder_to_sd(folders[n]));
        }
        return llsd::map("folders", folder_list, "items", list, "total_items", (S32)items.size());
    }

    LLSD items_matching(const LLUUID& id, S32 most)
    {
        loadFolder(gInventory.getRootFolderID());
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        gInventory.collectDescendents(gInventory.getRootFolderID(), folders, items, LLInventoryModel::INCLUDE_TRASH);
        LLSD found = LLSD::emptyArray();
        for (const auto& item : items)
        {
            if (item->getUUID() == id || visibleAsset(item) == id)
            {
                LLSD entry = itemToSD(item);
                entry["path"] = make_inventory_path(item->getUUID());
                found.append(entry);
                if ((S32)found.size() >= most)
                {
                    break;
                }
            }
        }
        return found;
    }

    LLSD name_of(const LLUUID& id)
    {
        AnswerPtr answer = std::make_shared<Answer>();
        LLAvatarNameCache::get(id, [answer](const LLUUID&, const LLAvatarName& name)
        {
            answer->set(llsd::map("name", name.getUserName(), "display_name", name.getDisplayName()));
        });
        return waitUntil(5.f, [answer] { return answer->ready; }) ? answer->value : LLSD();
    }

    LLSD group_name_of(const LLUUID& id)
    {
        AnswerPtr answer = std::make_shared<Answer>();
        gCacheName->getGroup(id, [answer](const LLUUID&, const std::string& name, bool) { answer->set(name); });
        return waitUntil(5.f, [answer] { return answer->ready; }) ? answer->value : LLSD();
    }

    LLSD identify_uuid(const LLSD& args)
    {
        const LLUUID id = args["id"].asUUID();
        LLSD found = LLSD::emptyArray();
        if (LLViewerObject* object = gObjectList.findObject(id))
        {
            found.append(object->isAvatar() ? "avatar nearby" : linkNumber(object) > 1 ? "part of a linked object" : "object");
        }
        if (gInventory.getCategory(id))
        {
            found.append("inventory folder: " + gInventory.getCategory(id)->getName());
        }
        const LLSD items = items_matching(id, 5);
        for (const LLSD& item : llsd::inArray(items))
        {
            found.append((item["item_id"].asUUID() == id ? "inventory item: " : "asset of the inventory item: ") + item["name"].asString());
        }
        if (gAgent.isInGroup(id))
        {
            found.append("one of your groups: " + group_name_of(id).asString());
        }
        if (found.size() == 0)
        {
            const LLSD name = name_of(id);
            if (name.isMap() && !name["name"].asString().empty() && name["name"].asString().find("???") == std::string::npos)
            {
                found.append("avatar: " + name["name"].asString());
            }
            else if (const std::string group = group_name_of(id).asString(); !group.empty() && group.find("???") == std::string::npos)
            {
                found.append("group: " + group);
            }
        }
        return llsd::map("id", id, "matches", found, "known", found.size() > 0);
    }

    LLSD get_asset_uuid(const LLSD& args)
    {
        const LLViewerInventoryItem* item = inventoryItem(args["item_id"].asUUID());
        const LLUUID asset = visibleAsset(item);
        if (asset.isNull())
        {
            fail("Firestorm only shows the asset UUID of items you can modify, copy and transfer.");
        }
        return llsd::map("asset_id", asset, "type", LLAssetType::lookup(item->getType()));
    }
}

void FSMCPTools::registerInventoryTools(Registry& tools)
{
    tools["create_folder"] = [](const LLSD& args)
    {
        const LLUUID parent = inventoryFolder(args, "parent_id", LLAssetType::AT_NONE);
        check_folder(parent);
        return llsd::map("folder_id", make_folder(parent, args["name"].asString()));
    };
    tools["rename_item"] = rename_item;
    tools["move_items"] = [](const LLSD& args) { move_to(ids(args["item_ids"]), args["folder_id"].asUUID()); return LLSD(); };
    tools["copy_items"] = copy_items;
    tools["create_link"] = create_link;
    tools["set_item_description"] = [](const LLSD& args)
    {
        const LLUUID id = args["item_id"].asUUID();
        own_object(id);
        AnswerPtr answer = std::make_shared<Answer>();
        update_inventory_item(inventoryItem(id)->getUUID(), llsd::map("desc", args["description"]),
            new LLBoostFuncInventoryCallback([answer](const LLUUID& done) { answer->set(done); }));
        waitFor(answer, 30.f, "Changing the description");
        return itemToSD(inventoryItem(id));
    };
    tools["set_item_permissions"] = set_item_permissions;
    tools["find_duplicates"] = find_duplicates;
    tools["plan_organization"] = plan_organization;
    tools["apply_organization"] = apply_organization;
    tools["trash_items"] = trash_items;
    tools["restore_from_trash"] = restore_from_trash;
    tools["delete_permanently"] = delete_permanently;
    tools["empty_trash"] = [](const LLSD&)
    {
        purge_descendents_of(gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH), nullptr);
        return LLSD();
    };

    tools["get_inventory_uuids"] = get_inventory_uuids;
    tools["find_item_by_uuid"] = [](const LLSD& args) { return llsd::map("items", items_matching(args["id"].asUUID(), 100)); };
    tools["identify_uuid"] = identify_uuid;
    tools["get_asset_uuid"] = get_asset_uuid;
}
