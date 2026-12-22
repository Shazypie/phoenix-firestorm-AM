/**
 * @file fsmcptoolsavatar.cpp
 * @brief MCP tools for moving, outfits and attachments.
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

#include "indra_constants.h"
#include "llregionhandle.h"
#include "llagent.h"
#include "llagentcamera.h"
#include "llagentwearables.h"
#include "llappearancemgr.h"
#include "llattachmentsmgr.h"
#include "llcorehttputil.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "lllandmark.h"
#include "lllandmarkactions.h"
#include "lllandmarklist.h"
#include "lllslconstants.h"
#include "llnotifications.h"
#include "llsdutil.h"
#include "llsdutil_math.h"
#include "llselectmgr.h"
#include "llteleporthistory.h"
#include "llteleporthistorystorage.h"
#include "lltoolgrab.h"
#include "llviewerinventory.h"
#include "llviewerjointattachment.h"
#include "llviewermenu.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llviewerwindow.h"
#include "llvoavatarself.h"
#include "llvovolume.h"
#include "llworldmapmessage.h"
#include "message.h"
#include "rlvactions.h"
#include "rlvlocks.h"

#include <algorithm>
#include <set>

using namespace FSMCPTools;

namespace
{
    constexpr F32 TELEPORT_TIMEOUT = 90.f;
    constexpr F32 ATTACH_TIMEOUT = 30.f;
    constexpr F32 OUTFIT_SETTLE = 5.f;

    void require_avatar()
    {
        if (!isAgentAvatarValid())
        {
            fail("Your avatar has not loaded yet.");
        }
    }

    bool contains(std::string text, std::string part)
    {
        LLStringUtil::toLower(text);
        LLStringUtil::toLower(part);
        return text.find(part) != std::string::npos;
    }

    // ---- Teleports ----

    // Starts a teleport, then waits for it to end.
    LLSD teleport_with(const std::function<void()>& start)
    {
        if (!RlvActions::canTeleportToLocation())
        {
            fail("RLV restrictions stop you from teleporting.");
        }
        if (gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
        {
            fail("Another teleport is still running.");
        }
        const LLVector3d before = gAgent.getPositionGlobal();
        start();
        waitUntil(5.f, [] { return gAgent.getTeleportState() != LLAgent::TELEPORT_NONE; });
        const bool ended = waitUntil(TELEPORT_TIMEOUT, [] { return gAgent.getTeleportState() == LLAgent::TELEPORT_NONE && gAgent.getRegion(); });
        if (!ended)
        {
            fail("The teleport is taking too long. Check get_position in a moment.");
        }
        waitUntil(2.f, [] { return false; });
        const bool moved = (gAgent.getPositionGlobal() - before).length() > 1.0;
        return llsd::map("moved", moved, "region", region()->getName(), "position", ll_sd_from_vector3(gAgent.getPositionAgent()),
                         "note", moved ? "" : "You did not move. The teleport may have been refused; Firestorm shows the reason.");
    }

    LLUUID landmark_asset(const LLUUID& item_id)
    {
        const LLViewerInventoryItem* item = inventoryItem(item_id);
        if (item->getType() != LLAssetType::AT_LANDMARK)
        {
            fail(item->getName() + " is not a landmark.");
        }
        return item->getAssetUUID();
    }

    LLSD teleport(const LLSD& args)
    {
        if (args.has("landmark_id"))
        {
            const LLUUID asset = landmark_asset(args["landmark_id"].asUUID());
            return teleport_with([&asset] { gAgent.teleportViaLandmark(asset); });
        }
        if (!args.has("region") && !args.has("position"))
        {
            fail("Give region, position or landmark_id.");
        }
        const LLVector3 local = args.has("position") ? vec3(args["position"]) : LLVector3(128.f, 128.f, 30.f);
        const LLVector3d corner = args.has("region") ? findRegion(args["region"].asString()) : region()->getOriginGlobal();
        const LLVector3d place = corner + LLVector3d(local);
        return teleport_with([&place] { gAgent.teleportViaLocation(place); });
    }

    void require_location()
    {
        if (!RlvActions::canShowLocation())
        {
            fail("RLV restrictions hide your location.");
        }
    }

    // Newest first. index counts from 0 for the newest place.
    LLSD teleport_history(const LLSD& args)
    {
        require_location();
        const auto& items = LLTeleportHistoryStorage::getInstance()->getItems();
        const S32 most = limit(args, 50, 500);
        LLSD places = LLSD::emptyArray();
        for (S32 i = 0; i < (S32)items.size() && (S32)places.size() < most; ++i)
        {
            const LLTeleportHistoryPersistentItem& item = items[items.size() - 1 - i];
            if (args.has("text") && !contains(item.mTitle, args["text"].asString()))
            {
                continue;
            }
            places.append(llsd::map("index", i, "place", item.mTitle, "when", item.mDate.asString()));
        }
        return llsd::map("places", places, "total", (S32)items.size());
    }

    LLSD teleport_back(const LLSD& args)
    {
        require_location();
        if (!args.has("index"))
        {
            LLTeleportHistory* history = LLTeleportHistory::getInstance();
            if (history->getCurrentItemIndex() < 1)
            {
                fail("There is no earlier place in this session. Use list_teleport_history and give an index.");
            }
            return teleport_with([history] { history->goBack(); });
        }
        LLTeleportHistoryStorage* storage = LLTeleportHistoryStorage::getInstance();
        const S32 index = args["index"].asInteger();
        const S32 count = (S32)storage->getItems().size();
        if (index < 0 || index >= count)
        {
            fail(llformat("The history has %d places, so index goes from 0 to %d.", count, count - 1));
        }
        return teleport_with([storage, index, count] { storage->goToItem(count - 1 - index); });
    }

    LLSD list_landmarks(const LLSD& args)
    {
        loadFolder(gInventory.findCategoryUUIDForType(LLFolderType::FT_LANDMARK));
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        LLIsType is_landmark(LLAssetType::AT_LANDMARK);
        gInventory.collectDescendentsIf(gInventory.getRootFolderID(), folders, items, LLInventoryModel::EXCLUDE_TRASH, is_landmark);
        const S32 most = limit(args, 100, 1000);
        LLSD found = LLSD::emptyArray();
        S32 matches = 0;
        for (const auto& item : items)
        {
            if ((!args.has("text") || contains(item->getName(), args["text"].asString())) && ++matches <= most)
            {
                found.append(llsd::map("item_id", item->getUUID(), "name", item->getName(), "description", item->getDescription(),
                                       "folder_id", item->getParentUUID()));
            }
        }
        return llsd::map("landmarks", found, "matches", matches);
    }

    LLSD create_landmark(const LLSD& args)
    {
        require_location();
        std::string name = args["name"].asString();
        if (name.empty())
        {
            name = llformat("%s (%d, %d, %d)", region()->getName().c_str(), ll_round(gAgent.getPositionAgent().mV[VX]),
                            ll_round(gAgent.getPositionAgent().mV[VY]), ll_round(gAgent.getPositionAgent().mV[VZ]));
        }
        const LLUUID folder = inventoryFolder(args, "folder_id", LLAssetType::AT_LANDMARK);
        LLInventoryModel::cat_array_t* folders = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        auto find_new = [&](const std::set<LLUUID>& before)
        {
            gInventory.getDirectDescendentsOf(folder, folders, items);
            for (S32 i = 0; items && i < (S32)items->size(); ++i)
            {
                if ((*items)[i]->getType() == LLAssetType::AT_LANDMARK && !before.count((*items)[i]->getUUID()))
                {
                    return (*items)[i]->getUUID();
                }
            }
            return LLUUID();
        };
        loadFolder(folder);
        std::set<LLUUID> before;
        gInventory.getDirectDescendentsOf(folder, folders, items);
        for (S32 i = 0; items && i < (S32)items->size(); ++i)
        {
            before.insert((*items)[i]->getUUID());
        }
        LLLandmarkActions::createLandmarkHere(name, std::string(), folder);
        LLUUID id;
        if (!waitUntil(20.f, [&] { id = find_new(before); return id.notNull(); }))
        {
            fail("No landmark appeared. This place may not allow landmarks.");
        }
        return llsd::map("item_id", id, "name", name);
    }

    // ---- Moving ----

    LLSD walk_to(const LLSD& args)
    {
        require_avatar();
        if (gAgentAvatarp->isSitting())
        {
            fail("You are sitting. Use stand first.");
        }
        const LLVector3 target = vec3(args["position"]);
        const LLVector3d place = region()->getPosGlobalFromRegion(target);
        if ((place - gAgent.getPositionGlobal()).length() > 200.0)
        {
            fail("That is more than 200 metres away. Use teleport.");
        }
        const F32 stop = args.has("stop_distance") ? llclamp((F32)args["stop_distance"].asReal(), 0.5f, 20.f) : 1.f;
        gAgent.startAutoPilotGlobal(place, "MCP", nullptr, nullptr, nullptr, stop, 0.03f, false);
        waitUntil(60.f, [] { return !gAgent.getAutoPilot(); });
        const bool arrived = !gAgent.getAutoPilot();
        gAgent.stopAutoPilot();
        const LLVector3 now = gAgent.getPositionAgent();
        return llsd::map("position", ll_sd_from_vector3(now), "distance_left", (now - target).length(), "gave_up", !arrived);
    }

    LLSD sit(const LLSD& args)
    {
        require_avatar();
        if (args["ground"].asBoolean())
        {
            if (!RlvActions::canGroundSit())
            {
                fail("RLV restrictions stop you from sitting on the ground.");
            }
            gAgent.sitDown();
        }
        else
        {
            if (!args.has("object_id"))
            {
                fail("Give object_id, or ground: true.");
            }
            LLViewerObject* object = objectById(args["object_id"].asUUID());
            if (!RlvActions::canSit(object) || (gAgentAvatarp->isSitting() && !RlvActions::canStand()))
            {
                fail("RLV restrictions stop you from sitting there.");
            }
            handle_object_sit(object, LLVector3::zero);
        }
        const bool sitting = waitUntil(10.f, [] { return isAgentAvatarValid() && gAgentAvatarp->isSitting(); });
        if (!sitting)
        {
            fail("You are not sitting. It may be too far away, or have no room.");
        }
        return LLSD();
    }

    LLSD stand(const LLSD&)
    {
        require_avatar();
        if (!RlvActions::canStand())
        {
            fail("RLV restrictions stop you from standing up.");
        }
        gAgent.standUp();
        if (!waitUntil(10.f, [] { return isAgentAvatarValid() && !gAgentAvatarp->isSitting(); }))
        {
            fail("You are still sitting.");
        }
        return LLSD();
    }

    // ---- Script dialogs ----

    constexpr size_t MAX_DIALOG_TEXT = 254;

    bool is_script_dialog(const LLNotificationPtr& notification)
    {
        return notification && notification->isActive()
            && (notification->getName() == "ScriptDialog" || notification->getName() == "ScriptDialogGroup");
    }

    // The buttons the script made, without Firestorm's own Block and Ignore. A text box has one with a special name.
    LLSD dialog_buttons(const LLNotificationPtr& notification)
    {
        LLSD buttons = LLSD::emptyArray();
        const LLNotificationFormPtr form = notification->getForm();
        for (S32 i = 0; form && i < form->getNumElements(); ++i)
        {
            const LLSD element = form->getElement(i);
            if (element["type"].asString() == "button" && element["index"].asInteger() >= 0)
            {
                buttons.append(element["name"]);
            }
        }
        return buttons;
    }

    bool has_button(const LLSD& buttons, const std::string& name)
    {
        return std::any_of(buttons.beginArray(), buttons.endArray(), [&name](const LLSD& button) { return button.asString() == name; });
    }

    LLSD list_script_dialogs(const LLSD&)
    {
        std::vector<LLNotificationPtr> open;
        LLNotifications::instance().getChannel("Visible")->forEachNotification([&open](LLNotificationPtr notification)
        {
            if (is_script_dialog(notification))
            {
                open.push_back(notification);
            }
        });
        std::sort(open.begin(), open.end(), [](const auto& a, const auto& b) { return b->getDate() < a->getDate(); });
        LLSD dialogs = LLSD::emptyArray();
        for (const LLNotificationPtr& notification : open)
        {
            const LLSD& payload = notification->getPayload();
            const LLSD& texts = notification->getSubstitutions();
            LLSD dialog = llsd::map("dialog_id", notification->getID(), "object_id", payload["object_id"], "object_name", payload["object_name"],
                "owner", texts.has("NAME") ? texts["NAME"] : texts["GROUPNAME"], "yours", payload["own_object"],
                "text", texts["MESSAGE"], "opened", notification->getDate());
            const LLSD buttons = dialog_buttons(notification);
            if (has_button(buttons, TEXTBOX_MAGIC_TOKEN))
            {
                dialog["text_box"] = true;
            }
            else
            {
                dialog["buttons"] = buttons;
            }
            dialogs.append(dialog);
        }
        return llsd::map("dialogs", dialogs);
    }

    // Answers as a click in the dialog would, so the viewer's own checks still run and the window closes.
    LLSD answer_script_dialog(const LLSD& args)
    {
        const LLNotificationPtr notification = LLNotifications::instance().find(args["dialog_id"].asUUID());
        if (!is_script_dialog(notification))
        {
            fail("This dialog is not open any more. Use list_script_dialogs.");
        }
        const bool ignore = args["ignore"].asBoolean();
        if ((ignore ? 1 : 0) + (args.has("button") ? 1 : 0) + (args.has("text") ? 1 : 0) != 1)
        {
            fail("Give one of button, text or ignore: true.");
        }
        LLSD response = notification->getResponseTemplate();
        if (!ignore)
        {
            if (notification->getPayload()["chat_channel"].asInteger() == 0 && RlvActions::hasBehaviour(RLV_BHVR_SENDCHAT))
            {
                fail("RLV restrictions stop you from answering this dialog.");
            }
            const LLSD buttons = dialog_buttons(notification);
            const bool text_box = has_button(buttons, TEXTBOX_MAGIC_TOKEN);
            if (text_box != args.has("text"))
            {
                fail(text_box ? "This dialog has a text box. Give text." : "This dialog has buttons. Give button.");
            }
            if (text_box)
            {
                const std::string text = args["text"].asString();
                if (text.size() > MAX_DIALOG_TEXT)
                {
                    fail("A text box takes at most 254 bytes.");
                }
                // true stands for a text box that was sent empty
                response[TEXTBOX_MAGIC_TOKEN] = text.empty() ? LLSD(true) : LLSD(text);
            }
            else
            {
                const std::string button = args["button"].asString();
                // A script can name its button like one of Firestorm's own, which would then be pressed instead.
                if (!has_button(buttons, button) || button == "Client_Side_Mute" || button == "Client_Side_Ignore")
                {
                    fail("This dialog has no button \"" + button + "\". Use the exact text from list_script_dialogs.");
                }
                response[button] = true;
            }
        }
        notification->respond(response);
        return llsd::map("object_name", notification->getPayload()["object_name"], "note",
            ignore ? "Closed without an answer." : "Sent. If the object opens another dialog, list_script_dialogs shows it.");
    }

    LLSD touch(const LLUUID& root_id, const LLSD& args)
    {
        LLSD which = llsd::map("object_id", root_id);
        if (args.has("link"))
        {
            which["link"] = args["link"];
        }
        LLViewerObject* object = part(which);
        if (!RlvActions::canTouch(object))
        {
            fail("RLV restrictions stop you from touching this object.");
        }
        LLPickInfo pick;
        pick.mObjectID = object->getID();
        pick.mObjectFace = args.has("face") ? args["face"].asInteger() : 0;
        if (pick.mObjectFace < 0 || pick.mObjectFace >= object->getNumTEs())
        {
            fail(llformat("There is no face %d.", pick.mObjectFace));
        }
        // Scripts that ask where they were touched see the middle of the face.
        pick.mIntersection = object->getPositionRegion();
        pick.mUVCoords.set(0.5f, 0.5f);
        pick.mSTCoords.set(0.5f, 0.5f);
        pick.mNormal = LLVector3::z_axis;
        pick.mBinormal = LLVector3::x_axis;
        const LLUUID id = object->getID();
        send_ObjectGrab_message(object, pick, LLVector3::zero);
        waitUntil(0.2f, [] { return false; });
        send_ObjectDeGrab_message(objectById(id), pick);
        return LLSD();
    }

    LLUUID animation_asset(const LLUUID& item_id)
    {
        const LLViewerInventoryItem* item = inventoryItem(item_id);
        if (item->getType() != LLAssetType::AT_ANIMATION)
        {
            fail(item->getName() + " is not an animation.");
        }
        return item->getAssetUUID();
    }

    LLSD set_camera(const LLSD& args)
    {
        if (args["reset"].asBoolean())
        {
            gAgentCamera.resetView();
            return LLSD();
        }
        LLVector3d target;
        LLUUID focus_id;
        if (args.has("object_id"))
        {
            LLViewerObject* object = objectById(args["object_id"].asUUID());
            target = object->getPositionGlobal();
            focus_id = object->getID();
        }
        else if (args.has("target"))
        {
            target = region()->getPosGlobalFromRegion(vec3(args["target"]));
        }
        else
        {
            fail("Give object_id, target or reset.");
        }
        LLVector3d position = args.has("position") ? region()->getPosGlobalFromRegion(vec3(args["position"])) : target + LLVector3d(-3.0, 0.0, 1.5);
        if ((position - target).length() < 0.1)
        {
            fail("The camera can't be at the place it looks at.");
        }
        gAgentCamera.setFocusOnAvatar(false, false);
        gAgentCamera.setCameraPosAndFocusGlobal(position, target, focus_id);
        return LLSD();
    }

    // ---- Outfits ----

    LLSD list_outfits(const LLSD&)
    {
        const LLUUID root = gInventory.findCategoryUUIDForType(LLFolderType::FT_MY_OUTFITS);
        loadFolder(root);
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        LLIsFolderType is_outfit(LLFolderType::FT_OUTFIT);
        gInventory.collectDescendentsIf(root, folders, items, LLInventoryModel::EXCLUDE_TRASH, is_outfit);
        const LLUUID worn = LLAppearanceMgr::getInstance()->getBaseOutfitUUID();
        LLSD outfits = LLSD::emptyArray();
        for (const auto& folder : folders)
        {
            outfits.append(llsd::map("folder_id", folder->getUUID(), "name", folder->getName(), "wearing", folder->getUUID() == worn));
        }
        return llsd::map("outfits", outfits);
    }

    LLSD attachment_to_sd(LLViewerObject* object)
    {
        LLSD entry = llsd::map("object_id", object->getID(), "item_id", object->getAttachmentItemID(),
            "position", ll_sd_from_vector3(object->getPositionEdit()), "rotation", ll_sd_from_vector3(toDegrees(object->getRotationEdit())),
            "hud", object->isHUDAttachment(), "parts", (S32)linkset(object).size());
        if (const LLViewerInventoryItem* item = gInventory.getItem(object->getAttachmentItemID()))
        {
            entry["name"] = item->getName();
        }
        return entry;
    }

    std::vector<LLViewerObject*> worn_objects()
    {
        require_avatar();
        std::vector<LLViewerObject*> found;
        for (const auto& [number, point] : gAgentAvatarp->mAttachmentPoints)
        {
            for (const auto& object : point->mAttachedObjects)
            {
                if (object)
                {
                    found.push_back(object);
                }
            }
        }
        return found;
    }

    LLSD get_current_outfit(const LLSD&)
    {
        require_avatar();
        LLAppearanceMgr* mgr = LLAppearanceMgr::getInstance();
        LLInventoryModel::cat_array_t* folders = nullptr;
        LLInventoryModel::item_array_t* links = nullptr;
        gInventory.getDirectDescendentsOf(mgr->getCOF(), folders, links);
        LLSD clothing = LLSD::emptyArray(), attachments = LLSD::emptyArray();
        for (S32 i = 0; links && i < (S32)links->size(); ++i)
        {
            const LLViewerInventoryItem* item = (*links)[i]->getLinkedItem();
            if (item && item->isWearableType())
            {
                clothing.append(llsd::map("item_id", item->getUUID(), "name", item->getName(),
                    "kind", LLWearableType::getInstance()->getTypeName(item->getWearableType()), "layer", (*links)[i]->getActualDescription()));
            }
        }
        for (const auto& [number, point] : gAgentAvatarp->mAttachmentPoints)
        {
            for (const auto& object : point->mAttachedObjects)
            {
                if (object)
                {
                    LLSD entry = attachment_to_sd(object);
                    entry["point"] = point->getName();
                    attachments.append(entry);
                }
            }
        }
        std::string name;
        mgr->getBaseOutfitName(name);
        return llsd::map("outfit", name, "outfit_id", mgr->getBaseOutfitUUID(), "changed_since_saved", mgr->isOutfitDirty(),
                         "clothing", clothing, "attachments", attachments);
    }

    LLUUID outfit_folder(const LLSD& args)
    {
        const LLUUID id = args["folder_id"].asUUID();
        if (!gInventory.getCategory(id))
        {
            fail("There is no inventory folder " + id.asString() + ".");
        }
        loadFolder(id);
        return id;
    }

    LLSD changing_outfit()
    {
        waitUntil(OUTFIT_SETTLE, [] { return false; });
        return llsd::map("started", true, "note", "Clothes take a few seconds to load. Check with get_current_outfit.");
    }

    LLSD change_items(const LLSD& args, bool replace)
    {
        uuid_vec_t wanted;
        for (const LLUUID& id : ids(args["item_ids"]))
        {
            const LLViewerInventoryItem* item = inventoryItem(id);
            if (!item->isWearableType() && item->getType() != LLAssetType::AT_OBJECT && item->getType() != LLAssetType::AT_GESTURE)
            {
                fail(item->getName() + " can't be worn.");
            }
            wanted.push_back(item->getUUID());
        }
        if (!replace && !LLAppearanceMgr::getInstance()->canAddWearables(wanted, false))
        {
            fail("You can't wear that many layers, or one of these can only be replaced, such as a body shape. Use wear_items.");
        }
        LLAppearanceMgr::getInstance()->wearItemsOnAvatar(wanted, true, replace);
        return changing_outfit();
    }

    LLSD save_outfit(const LLSD& args)
    {
        LLAppearanceMgr* mgr = LLAppearanceMgr::getInstance();
        if (mgr->isOutfitLocked())
        {
            fail("The outfit is being saved already.");
        }
        if (args.has("name"))
        {
            mgr->makeNewOutfitLinks(args["name"].asString(), false);
        }
        else if (mgr->getBaseOutfitUUID().isNull())
        {
            fail("You are not wearing a saved outfit. Give a name to save a new one.");
        }
        else
        {
            mgr->updateBaseOutfit();
        }
        waitUntil(30.f, [mgr] { return !mgr->isOutfitLocked(); });
        return LLSD();
    }

    LLSD set_clothing_order(const LLSD& args)
    {
        LLViewerInventoryItem* item = inventoryItem(args["item_id"].asUUID());
        const auto links = LLAppearanceMgr::getInstance()->findCOFItemLinks(item->getUUID());
        if (links.empty() || !item->isWearableType())
        {
            fail(item->getName() + " is not clothing you are wearing.");
        }
        if (!LLAppearanceMgr::getInstance()->moveWearable(links.front(), args["direction"].asString() == "down"))
        {
            fail(item->getName() + " can't move further that way.");
        }
        return LLSD();
    }

    // ---- Attachments ----

    S32 point_number(const std::string& wanted, bool hud_only = false)
    {
        require_avatar();
        std::string name = wanted, names;
        LLStringUtil::toLower(name);
        if (name.compare(0, 4, "hud ") == 0)
        {
            name.erase(0, 4);
            hud_only = true;
        }
        for (const auto& [number, point] : gAgentAvatarp->mAttachmentPoints)
        {
            std::string known = point->getName();
            LLStringUtil::toLower(known);
            if (hud_only && !point->getIsHUDAttachment())
            {
                continue;
            }
            if (known == name)
            {
                return number;
            }
            names += (names.empty() ? "" : ", ") + point->getName();
        }
        fail("There is no attachment point " + wanted + ". Choose from: " + names + ".");
    }

    LLViewerObject* worn(const LLUUID& item_id)
    {
        require_avatar();
        LLViewerObject* object = gAgentAvatarp->getWornAttachment(gInventory.getLinkedItemID(item_id));
        if (!object)
        {
            fail("You are not wearing item " + item_id.asString() + ".");
        }
        return object;
    }

    void require_detach(LLViewerObject* object)
    {
        if (gRlvAttachmentLocks.isLockedAttachment(object))
        {
            fail("RLV restrictions lock this attachment.");
        }
    }

    LLSD attach(const LLUUID& given, S32 point, bool replace)
    {
        const LLViewerInventoryItem* item = inventoryItem(given);
        const LLUUID id = item->getUUID();
        const std::string name = item->getName();
        if (item->getType() != LLAssetType::AT_OBJECT)
        {
            fail(name + " is not an object.");
        }
        if (gAgentAvatarp->isWearingAttachment(id))
        {
            fail("You are already wearing " + name + ". Use change_attachment_point.");
        }
        if (!gInventory.isObjectDescendentOf(id, gInventory.getRootFolderID()))
        {
            fail(name + " is in the Library. Copy it to your inventory first.");
        }
        const ERlvWearMask allowed = gRlvAttachmentLocks.canAttach(gAgentAvatarp->mAttachmentPoints[point]);
        if (!(allowed & (replace ? RLV_WEAR_REPLACE : RLV_WEAR_ADD)) || !(gRlvAttachmentLocks.canAttach(item) & RLV_WEAR))
        {
            fail("RLV restrictions stop you from attaching something there.");
        }
        LLAttachmentsMgr::getInstance()->addAttachmentRequest(id, (U8)point, !replace);
        if (!waitUntil(ATTACH_TIMEOUT, [&id] { return isAgentAvatarValid() && gAgentAvatarp->isWearingAttachment(id); }))
        {
            fail(name + " did not attach. You may be wearing the most attachments allowed.");
        }
        LLSD result = attachment_to_sd(worn(id));
        result["point"] = gAgentAvatarp->mAttachmentPoints[point]->getName();
        return result;
    }

    LLSD attach_from_world(const LLSD& args)
    {
        require_avatar();
        LLViewerObject* root = rootObject(args);
        if (root->isAttachment())
        {
            fail("This is already worn.");
        }
        if (!root->permYouOwner() || !root->permModify() || root->getPCode() != LL_PCODE_VOLUME || !RlvActions::canEdit(root))
        {
            fail("You can only wear objects that you own and may modify.");
        }
        const S32 point = args.has("point") ? point_number(args["point"].asString()) : 0;
        const bool replace = args["replace"].asBoolean();
        if (point && !(gRlvAttachmentLocks.canAttach(gAgentAvatarp->mAttachmentPoints[point]) & (replace ? RLV_WEAR_REPLACE : RLV_WEAR_ADD)))
        {
            fail("RLV restrictions stop you from attaching something there.");
        }
        std::set<LLUUID> before;
        for (LLViewerObject* object : worn_objects())
        {
            before.insert(object->getAttachmentItemID());
        }
        sendObjects("ObjectAttach", { root }, false,
            [](LLViewerObject* o)
            {
                gMessageSystem->addU32Fast(_PREHASH_ObjectLocalID, o->getLocalID());
                gMessageSystem->addQuatFast(_PREHASH_Rotation, o->getRotation());
            },
            [point, replace] { gMessageSystem->addU8Fast(_PREHASH_AttachmentPoint, (U8)(replace ? point : point | ATTACHMENT_ADD)); });
        LLUUID item_id;
        waitUntil(ATTACH_TIMEOUT, [&before, &item_id]
        {
            if (isAgentAvatarValid())
            {
                for (LLViewerObject* object : worn_objects())
                {
                    if (object->getAttachmentItemID().notNull() && !before.count(object->getAttachmentItemID()))
                    {
                        item_id = object->getAttachmentItemID();
                    }
                }
            }
            return item_id.notNull();
        });
        if (item_id.isNull())
        {
            fail("The object did not attach.");
        }
        return attachment_to_sd(worn(item_id));
    }

    void detach(LLViewerObject* object)
    {
        require_detach(object);
        const LLUUID item_id = object->getAttachmentItemID();
        LLAppearanceMgr::getInstance()->removeItemFromAvatar(item_id);
        if (!waitUntil(ATTACH_TIMEOUT, [&item_id]
            { return isAgentAvatarValid() && !gAgentAvatarp->isWearingAttachment(item_id) && gInventory.getItem(item_id); }))
        {
            fail("The attachment is still on.");
        }
    }

    LLSD change_attachment_point(const LLSD& args)
    {
        const S32 point = point_number(args["point"].asString());
        LLViewerObject* object = worn(args["item_id"].asUUID());
        const LLUUID id = object->getAttachmentItemID();
        detach(object);
        waitUntil(2.f, [] { return false; }); // the region needs a moment before it accepts the same item again
        return attach(id, point, false);
    }

    LLSD move_attachment(const LLUUID& item_id, LLSD args)
    {
        args["object_id"] = worn(item_id)->getID();
        args.erase("item_id");
        return transformObject(args);
    }

    // How far an attachment reaches from its root, along its attachment point's axes.
    std::pair<LLVector3, LLVector3> reach_of(LLViewerObject* root)
    {
        LLVector3 low(F32_MAX, F32_MAX, F32_MAX), high(-F32_MAX, -F32_MAX, -F32_MAX);
        const LLQuaternion turn = root->getRotationEdit();
        for (LLViewerObject* object : linkset(root))
        {
            const bool is_root = object == root;
            const LLVector3 center = is_root ? LLVector3::zero : object->getPositionEdit() * turn;
            const LLQuaternion rotation = is_root ? turn : object->getRotationEdit() * turn;
            const LLVector3 half = object->getScale() * 0.5f;
            for (S32 corner = 0; corner < 8; ++corner)
            {
                const LLVector3 point = center + LLVector3(corner & 1 ? half.mV[VX] : -half.mV[VX], corner & 2 ? half.mV[VY] : -half.mV[VY],
                                                           corner & 4 ? half.mV[VZ] : -half.mV[VZ]) * rotation;
                update_min_max(low, high, point);
            }
        }
        return { low, high };
    }

    LLSD align_hud(const LLSD& args)
    {
        const uuid_vec_t list = ids(args["item_ids"]);
        const std::string direction = args["direction"].asString();
        const F32 gap = args.has("gap") ? (F32)args["gap"].asReal() : 0.005f;
        // On a HUD, y grows to the left and z grows upwards.
        const S32 axis = direction == "up" || direction == "down" ? VZ : VY;
        const F32 sign = direction == "up" || direction == "left" ? 1.f : -1.f;
        S32 point = 0;
        for (const LLUUID& id : list)
        {
            LLViewerObject* object = worn(id);
            const S32 here = ATTACHMENT_ID_FROM_STATE(object->getAttachmentState());
            if (!object->isHUDAttachment() || (point && here != point))
            {
                fail("These must all be HUDs on the same HUD point.");
            }
            point = here;
            if (!object->permMove())
            {
                fail("One of these HUDs can't be moved.");
            }
        }
        LLVector3 edge;
        for (size_t i = 0; i < list.size(); ++i)
        {
            LLViewerObject* object = worn(list[i]);
            const auto [low, high] = reach_of(object);
            LLVector3 position = object->getPositionEdit();
            if (i > 0)
            {
                const LLVector3 first = edge;
                position = first;
                position.mV[axis] = edge.mV[axis] + sign * gap - (sign > 0.f ? low.mV[axis] : high.mV[axis]);
                transformObject(llsd::map("object_id", object->getID(), "position", ll_sd_from_vector3(position)));
            }
            edge = position;
            edge.mV[axis] = position.mV[axis] + (sign > 0.f ? high.mV[axis] : low.mV[axis]);
        }
        return LLSD();
    }

    LLSD copy_attachment_position(const LLSD& args)
    {
        LLViewerObject* from = worn(args["item_id"].asUUID());
        return move_attachment(args["target_item_id"].asUUID(), llsd::map("position", ll_sd_from_vector3(from->getPositionEdit()),
                                                                          "rotation", ll_sd_from_vector3(toDegrees(from->getRotationEdit()))));
    }

    LLSD drop_attachment(const LLSD& args)
    {
        LLViewerObject* object = worn(args["item_id"].asUUID());
        require_detach(object);
        if (object->isHUDAttachment())
        {
            fail("HUDs can't be dropped.");
        }
        if (!RlvActions::canRez())
        {
            fail("RLV restrictions stop you from dropping objects.");
        }
        const LLUUID item_id = object->getAttachmentItemID();
        sendObjects("ObjectDrop", { object }, false,
                    [](LLViewerObject* o) { gMessageSystem->addU32Fast(_PREHASH_ObjectLocalID, o->getLocalID()); });
        if (!waitUntil(ATTACH_TIMEOUT, [&item_id] { return isAgentAvatarValid() && !gAgentAvatarp->isWearingAttachment(item_id); }))
        {
            fail("You are still wearing it. You may not be allowed to build here.");
        }
        return LLSD();
    }

    LLSD get_attachment_usage(const LLSD&)
    {
        require_avatar();
        std::map<LLUUID, LLSD> resources;
        LLSD limits;
        const std::string url = region()->getCapability("AttachmentResources");
        if (!url.empty())
        {
            auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("FSMCPAttachments", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            const LLSD answer = adapter->getAndSuspend(std::make_shared<LLCore::HttpRequest>(), url);
            for (const LLSD& point : llsd::inArray(answer["attachments"]))
            {
                for (const LLSD& object : llsd::inArray(point["objects"]))
                {
                    resources[object["id"].asUUID()] = object["resources"];
                }
            }
            limits = answer["summary"];
        }
        LLSD list = LLSD::emptyArray();
        for (LLViewerObject* object : worn_objects())
        {
            LLSD entry = attachment_to_sd(object);
            U32 cost = 0;
            LLVOVolume::texture_cost_t textures;
            for (LLViewerObject* each : linkset(object))
            {
                if (const LLVOVolume* volume = dynamic_cast<LLVOVolume*>(each))
                {
                    cost += volume->getRenderCost(textures);
                }
            }
            entry["complexity"] = (S32)cost;
            const auto found = resources.find(object->getID());
            if (found != resources.end())
            {
                entry["scripts"] = found->second;
            }
            list.append(entry);
        }
        return llsd::map("attachments", list, "script_totals", limits, "total_complexity", (S32)gAgentAvatarp->getVisualComplexity(),
                         "note", "Complexity here leaves out textures shared between attachments, so it is an estimate.");
    }
}

LLVector3d FSMCPTools::findRegion(const std::string& name)
{
    if (gAgent.getRegion() && LLStringUtil::compareInsensitive(gAgent.getRegion()->getName(), name) == 0)
    {
        return gAgent.getRegion()->getOriginGlobal();
    }
    AnswerPtr answer = std::make_shared<Answer>();
    auto place = std::make_shared<LLVector3d>();
    LLWorldMapMessage::getInstance()->sendNamedRegionRequest(name, [answer, place](U64 handle, const std::string&, const LLUUID&, bool)
    {
        *place = handle ? from_region_handle(handle) : LLVector3d();
        answer->set(handle != 0);
    }, name, false);
    if (!waitFor(answer, 20.f, "Finding the region").asBoolean())
    {
        fail("There is no region called " + name + ".");
    }
    return *place;
}

void FSMCPTools::registerAvatarTools(Registry& tools)
{
    tools["teleport"] = teleport;
    tools["teleport_home"] = [](const LLSD&) { return teleport_with([] { gAgent.teleportHome(); }); };
    tools["list_teleport_history"] = teleport_history;
    tools["search_teleport_history"] = teleport_history;
    tools["teleport_back"] = teleport_back;
    tools["clear_teleport_history"] = [](const LLSD&)
    {
        LLTeleportHistoryStorage* storage = LLTeleportHistoryStorage::getInstance();
        storage->purgeItems();
        storage->save();
        return LLSD();
    };
    tools["list_landmarks"] = list_landmarks;
    tools["create_landmark"] = create_landmark;
    tools["walk_to"] = walk_to;
    tools["stop_moving"] = [](const LLSD&)
    {
        gAgent.stopAutoPilot(true);
        return LLSD();
    };
    tools["sit"] = sit;
    tools["stand"] = stand;
    tools["touch_object"] = [](const LLSD& args) { return touch(args["object_id"].asUUID(), args); };
    tools["list_script_dialogs"] = list_script_dialogs;
    tools["answer_script_dialog"] = answer_script_dialog;
    tools["play_animation"] = [](const LLSD& args)
    {
        gAgent.sendAnimationRequest(animation_asset(args["item_id"].asUUID()), ANIM_REQUEST_START);
        return LLSD();
    };
    tools["stop_animation"] = [](const LLSD& args)
    {
        if (args.has("item_id"))
        {
            gAgent.sendAnimationRequest(animation_asset(args["item_id"].asUUID()), ANIM_REQUEST_STOP);
        }
        else
        {
            gAgent.stopCurrentAnimations();
        }
        return LLSD();
    };
    tools["set_camera"] = set_camera;

    tools["list_outfits"] = list_outfits;
    tools["get_current_outfit"] = get_current_outfit;
    tools["replace_outfit"] = [](const LLSD& args)
    {
        const LLUUID id = outfit_folder(args);
        if (!LLAppearanceMgr::getInstance()->getCanReplaceCOF(id))
        {
            fail("This folder has nothing to wear, or you are wearing it already.");
        }
        LLAppearanceMgr::getInstance()->replaceCurrentOutfit(id);
        return changing_outfit();
    };
    tools["add_outfit"] = [](const LLSD& args)
    {
        const LLUUID id = outfit_folder(args);
        if (!LLAppearanceMgr::getCanAddToCOF(id))
        {
            fail("Nothing in this folder can be added to what you are wearing.");
        }
        LLAppearanceMgr::getInstance()->addCategoryToCurrentOutfit(id);
        return changing_outfit();
    };
    tools["remove_outfit"] = [](const LLSD& args)
    {
        const LLUUID id = outfit_folder(args);
        if (!LLAppearanceMgr::getCanRemoveFromCOF(id))
        {
            fail("You are not wearing anything from this folder that can be taken off.");
        }
        LLAppearanceMgr::getInstance()->takeOffOutfit(id);
        return changing_outfit();
    };
    tools["save_outfit"] = save_outfit;
    tools["add_items"] = [](const LLSD& args) { return change_items(args, false); };
    tools["wear_items"] = [](const LLSD& args) { return change_items(args, true); };
    tools["remove_items"] = [](const LLSD& args)
    {
        uuid_vec_t list;
        for (const LLUUID& id : ids(args["item_ids"]))
        {
            const LLViewerInventoryItem* item = inventoryItem(id);
            if (!get_is_item_worn(item->getUUID()))
            {
                fail("You are not wearing " + item->getName() + ".");
            }
            if (item->getType() == LLAssetType::AT_BODYPART)
            {
                fail(item->getName() + " is a body part. Wear another one instead.");
            }
            list.push_back(item->getUUID());
        }
        LLAppearanceMgr::getInstance()->removeItemsFromAvatar(list);
        return changing_outfit();
    };
    tools["set_clothing_order"] = set_clothing_order;

    tools["list_attachment_points"] = [](const LLSD&)
    {
        require_avatar();
        LLSD points = LLSD::emptyArray();
        for (const auto& [number, point] : gAgentAvatarp->mAttachmentPoints)
        {
            LLSD on = LLSD::emptyArray();
            for (const auto& object : point->mAttachedObjects)
            {
                if (object)
                {
                    on.append(attachment_to_sd(object));
                }
            }
            points.append(llsd::map("number", number, "name", point->getName(), "hud", point->getIsHUDAttachment(), "wearing", on));
        }
        return llsd::map("points", points);
    };
    tools["attach_item"] = [](const LLSD& args)
    {
        return attach(args["item_id"].asUUID(), point_number(args["point"].asString()), args["replace"].asBoolean());
    };
    tools["attach_to_hud"] = [](const LLSD& args)
    {
        std::string name = args["hud"].asString();
        LLStringUtil::replaceChar(name, '_', ' ');
        return attach(args["item_id"].asUUID(), point_number(name, true), args["replace"].asBoolean());
    };
    tools["attach_from_world"] = attach_from_world;
    tools["change_attachment_point"] = change_attachment_point;
    tools["set_attachment_position"] = [](const LLSD& args) { return move_attachment(args["item_id"].asUUID(), args); };
    tools["align_hud"] = align_hud;
    tools["reset_attachment_position"] = [](const LLSD& args)
    {
        return move_attachment(args["item_id"].asUUID(), llsd::map("position", llsd::array(0.0, 0.0, 0.0)));
    };
    tools["copy_attachment_position"] = copy_attachment_position;
    tools["detach_item"] = [](const LLSD& args)
    {
        detach(worn(args["item_id"].asUUID()));
        return LLSD();
    };
    tools["drop_attachment"] = drop_attachment;
    tools["touch_hud"] = [](const LLSD& args) { return touch(worn(args["item_id"].asUUID())->getID(), args); };
    tools["get_attachment_usage"] = get_attachment_usage;
}
