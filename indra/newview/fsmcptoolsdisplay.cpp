/**
 * @file fsmcptoolsdisplay.cpp
 * @brief MCP tools that show things in Firestorm, and events.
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

#include "fsfloaterim.h"
#include "llagent.h"
#include "llavataractions.h"
#include "llavatarnamecache.h"
#include "llcallbacklist.h"
#include "llcallingcard.h"
#include "lldir.h"
#include "lleventtimer.h"
#include "llfloaterreg.h"
#include "llfloaterscriptdebug.h"
#include "llfloatertools.h"
#include "llfloaterworldmap.h"
#include "llgroupactions.h"
#include "llimview.h"
#include "llinventorybridge.h"
#include "llinventorymodel.h"
#include "llinventorypanel.h"
#include "llnotificationsutil.h"
#include "llpreviewnotecard.h"
#include "llpreviewscript.h"
#include "llscripteditor.h"
#include "llsdutil.h"
#include "llselectmgr.h"
#include "lltoolcomp.h"
#include "lltoolface.h"
#include "lltoolmgr.h"
#include "llviewerinventory.h"
#include "llviewermenu.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llviewerwindow.h"
#include "llworld.h"
#include "rlvactions.h"
#include "rlvhandler.h"
#include "rlvlocks.h"

#include <algorithm>
#include <set>

using namespace FSMCPTools;

namespace
{
    constexpr F32 OPEN_TIMEOUT = 20.f;
    constexpr F32 WATCH_PERIOD = 5.f;
    constexpr F32 NEARBY_METERS = 100.f;

    std::map<std::string, LLHandle<LLFloater>> sWindows;

    // ---- Windows ----

    void require_unlocked(const LLUUID& object_id)
    {
        if (rlv_handler_t::isEnabled() && gRlvAttachmentLocks.isLockedAttachment(objectById(object_id)->getRootEdit()))
        {
            fail("This attachment is locked by RLV, so its contents can't be opened.");
        }
    }

    LLSD content_key(const LLUUID& object_id, const LLUUID& item_id)
    {
        return llsd::map("taskid", object_id, "itemid", item_id);
    }

    void go_to_line(const std::function<LLScriptEditor*()>& editor, S32 line)
    {
        const bool loaded = waitUntil(OPEN_TIMEOUT, [&editor]
        {
            LLScriptEditor* now = editor();
            return !now || (now->getEnabled() && now->getLength() > 0);
        });
        if (LLScriptEditor* now = editor(); now && loaded)
        {
            now->setCursor(llclamp(line - 1, 0, llmax(now->getLineCount() - 1, 0)), 0);
            now->setFocus(true);
        }
    }

    LLSD open_script(const LLSD& args)
    {
        const LLUUID item_id = args["item_id"].asUUID();
        const LLUUID object_id = args["object_id"].asUUID();
        if (anyItem(args)->getType() != LLAssetType::AT_LSL_TEXT)
        {
            fail("This item is not a script.");
        }
        std::string window;
        if (object_id.isNull())
        {
            LLFloaterReg::showInstance("preview_script", LLSD(item_id), TAKE_FOCUS_YES);
            window = windowOpened("preview_script", LLSD(item_id));
            if (args.has("line"))
            {
                go_to_line([item_id]
                {
                    LLPreviewLSL* script = LLFloaterReg::findTypedInstance<LLPreviewLSL>("preview_script", LLSD(item_id));
                    return script ? script->getEditor() : nullptr;
                }, args["line"].asInteger());
            }
        }
        else
        {
            require_unlocked(object_id);
            requireModify(objectById(object_id));
            const LLSD key = content_key(object_id, item_id);
            if (LLLiveLSLEditor* editor = LLFloaterReg::showTypedInstance<LLLiveLSLEditor>("preview_scriptedit", key, TAKE_FOCUS_YES))
            {
                editor->setObjectID(object_id);
            }
            window = windowOpened("preview_scriptedit", key);
            if (args.has("line"))
            {
                go_to_line([key]
                {
                    LLLiveLSLEditor* script = LLFloaterReg::findTypedInstance<LLLiveLSLEditor>("preview_scriptedit", key);
                    return script ? script->getEditor() : nullptr;
                }, args["line"].asInteger());
            }
        }
        return llsd::map("window", window);
    }

    LLSD open_notecard(const LLSD& args)
    {
        const LLUUID item_id = args["item_id"].asUUID();
        const LLUUID object_id = args["object_id"].asUUID();
        const LLPointer<LLViewerInventoryItem> item = anyItem(args);
        if (item->getType() != LLAssetType::AT_NOTECARD)
        {
            fail("This item is not a notecard.");
        }
        if (object_id.isNull())
        {
            LLFloaterReg::showInstance("preview_notecard", LLSD(item_id), TAKE_FOCUS_YES);
            return llsd::map("window", windowOpened("preview_notecard", LLSD(item_id)));
        }
        require_unlocked(object_id);
        if (!gAgent.allowOperation(PERM_COPY, item->getPermissions(), GP_OBJECT_MANIPULATE))
        {
            requireModify(objectById(object_id));
        }
        const LLSD key = content_key(object_id, item_id);
        if (LLPreviewNotecard* notecard = LLFloaterReg::showTypedInstance<LLPreviewNotecard>("preview_notecard", key, TAKE_FOCUS_YES))
        {
            notecard->setObjectID(object_id);
        }
        return llsd::map("window", windowOpened("preview_notecard", key));
    }

    LLSD open_item(const LLSD& args)
    {
        const LLUUID id = args["item_id"].asUUID();
        // Opening other kinds would do something: wear it, rez it or call someone.
        static const std::set<LLAssetType::EType> viewable = { LLAssetType::AT_TEXTURE, LLAssetType::AT_SOUND, LLAssetType::AT_NOTECARD,
            LLAssetType::AT_LSL_TEXT, LLAssetType::AT_ANIMATION, LLAssetType::AT_GESTURE, LLAssetType::AT_SETTINGS, LLAssetType::AT_MATERIAL };
        const LLViewerInventoryItem* item = inventoryItem(id);
        if (!viewable.count(item->getType()))
        {
            fail("This kind of item has no window of its own. show_in_inventory shows where it is.");
        }
        LLInvFVBridgeAction::doAction(item->getUUID(), &gInventory);
        return LLSD();
    }

    LLSD close_window(const LLSD& args)
    {
        const auto found = sWindows.find(args["window"].asString());
        LLFloater* window = found == sWindows.end() ? nullptr : found->second.get();
        if (!window)
        {
            fail("No open window has this name. Only windows an agent opened can be closed.");
        }
        sWindows.erase(found);
        window->closeFloater(); // asks the user first when there are unsaved changes
        return LLSD();
    }

    // ---- Build window ----

    LLSD open_build_window(LLViewerObject* object, const std::string& tab)
    {
        static const std::map<std::string, LLFloaterTools::EInfoPanel> tabs = { { "general", LLFloaterTools::PANEL_GENERAL },
            { "object", LLFloaterTools::PANEL_OBJECT }, { "features", LLFloaterTools::PANEL_FEATURES }, { "texture", LLFloaterTools::PANEL_FACE },
            { "content", LLFloaterTools::PANEL_CONTENTS } };
        if (!RlvActions::canBuild())
        {
            fail("RLV restrictions stop you from using the Build window.");
        }
        if (object)
        {
            LLSelectMgr::getInstance()->deselectAll();
            object->isRootEdit() ? LLSelectMgr::getInstance()->selectObjectAndFamily(object) : LLSelectMgr::getInstance()->selectObjectOnly(object);
        }
        LLFloaterReg::showInstance("build");
        LLToolMgr::getInstance()->setCurrentToolset(gBasicToolset);
        LLToolMgr::getInstance()->getCurrentToolset()->selectTool(LLToolCompTranslate::getInstance());
        const auto panel = tabs.find(tab);
        if (gFloaterTools && panel != tabs.end())
        {
            gFloaterTools->showPanel(panel->second);
        }
        return llsd::map("window", windowOpened("build"));
    }

    // ---- Beacons ----

    struct Beacon
    {
        LLUUID id;
        F64 until;
    };
    std::vector<Beacon> sBeacons;

    // Beacons last for one frame, so they are added again every frame.
    void draw_beacons(void*)
    {
        const F64 now = LLTimer::getTotalSeconds();
        sBeacons.erase(std::remove_if(sBeacons.begin(), sBeacons.end(), [now](const Beacon& beacon) { return beacon.until < now; }), sBeacons.end());
        if (sBeacons.empty())
        {
            gIdleCallbacks.deleteFunction(draw_beacons, nullptr);
            return;
        }
        for (const Beacon& beacon : sBeacons)
        {
            if (LLViewerObject* object = gObjectList.findObject(beacon.id))
            {
                gObjectList.addDebugBeacon(object->getPositionAgent(), "", LLColor4(1.f, 0.6f, 0.f, 0.7f), LLColor4::white, 4);
            }
        }
    }

    LLSD highlight_object(const LLSD& args)
    {
        const LLUUID id = part(args)->getID();
        const S32 seconds = args.has("seconds") ? llclamp((S32)args["seconds"].asInteger(), 1, 300) : 20;
        if (sBeacons.empty())
        {
            gIdleCallbacks.addFunction(draw_beacons, nullptr);
        }
        sBeacons.push_back({ id, LLTimer::getTotalSeconds() + seconds });
        return llsd::map("seconds", seconds);
    }

    LLSD highlight_face(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        const S32 face = args["face"].asInteger();
        if (face < 0 || face >= object->getNumTEs())
        {
            fail(llformat("There is no face %d. This part has %d faces.", face, (S32)object->getNumTEs()));
        }
        open_build_window(nullptr, "texture");
        LLToolMgr::getInstance()->getCurrentToolset()->selectTool(LLToolFace::getInstance());
        LLSelectMgr::getInstance()->deselectAll();
        LLSelectMgr::getInstance()->selectObjectOnly(object, face);
        return llsd::map("window", "build");
    }

    // ---- Other ----

    LLSD show_on_map(const LLSD& args)
    {
        if (!RlvActions::canShowLocation())
        {
            fail("RLV restrictions stop you from using the map.");
        }
        const std::string name = args["region"].asString();
        findRegion(name); // fails with a clear message when there is none
        const LLVector3 position = args.has("position") ? vec3(args["position"]) : LLVector3(128.f, 128.f, 0.f);
        LLFloaterReg::showInstance("world_map", "center");
        LLFloaterWorldMap* map = LLFloaterWorldMap::getInstance();
        if (!map)
        {
            fail("The map could not be opened.");
        }
        map->trackURL(name, (S32)position.mV[VX], (S32)position.mV[VY], (S32)position.mV[VZ]);
        return llsd::map("window", windowOpened("world_map"));
    }

    LLSD save_snapshot(const LLSD& args)
    {
        const std::string path = allowedPath(args["path"].asString());
        std::string extension = gDirUtilp->getExtension(path);
        LLStringUtil::toLower(extension);
        if (extension != "png" && extension != "jpg" && extension != "jpeg")
        {
            fail("The file name must end in .png or .jpg.");
        }
        if (gDirUtilp->fileExists(path))
        {
            fail(path + " exists already. Choose another name.");
        }
        const S32 width = args.has("width") ? llclamp((S32)args["width"].asInteger(), 64, 8192) : gViewerWindow->getWindowWidthRaw();
        const S32 height = args.has("height") ? llclamp((S32)args["height"].asInteger(), 64, 8192) : gViewerWindow->getWindowHeightRaw();
        const bool show_ui = args["show_ui"].asBoolean();
        if (!gViewerWindow->saveSnapshot(path, width, height, show_ui, show_ui, false, show_ui, LLSnapshotModel::SNAPSHOT_TYPE_COLOR,
                extension == "png" ? LLSnapshotModel::SNAPSHOT_FORMAT_PNG : LLSnapshotModel::SNAPSHOT_FORMAT_JPEG))
        {
            fail("Firestorm could not save the picture.");
        }
        return llsd::map("path", path, "width", width, "height", height);
    }

    // ---- Friends and arrivals ----

    class PeopleWatch : public LLEventTimer
    {
    public:
        PeopleWatch() : LLEventTimer(WATCH_PERIOD) {}

        bool tick() override
        {
            const LLViewerRegion* region = gAgent.getRegion();
            if (!region)
            {
                return false;
            }
            watchFriends();
            watchNearby(region->getRegionID());
            return false;
        }

    private:
        static void report(const std::string& kind, const LLUUID& id, const std::string& what)
        {
            LLAvatarNameCache::get(id, [kind, what](const LLUUID& id, const LLAvatarName& name)
            {
                if (RlvActions::canShowName(RlvActions::SNC_DEFAULT, id))
                {
                    addEvent(kind, llsd::map("agent_id", id, "name", name.getCompleteName(), "what", what));
                }
            });
        }

        void watchFriends()
        {
            LLAvatarTracker::buddy_map_t buddies;
            LLAvatarTracker::instance().copyBuddyList(buddies);
            std::set<LLUUID> online;
            for (const auto& [id, relationship] : buddies)
            {
                if (relationship && relationship->isOnline())
                {
                    online.insert(id);
                }
            }
            if (mFriendsKnown)
            {
                tell("friend", online, mOnline, "online", "offline");
            }
            mFriendsKnown = !buddies.empty();
            mOnline = online;
        }

        void watchNearby(const LLUUID& region_id)
        {
            std::set<LLUUID> near;
            if (RlvActions::canShowNearbyAgents())
            {
                uuid_vec_t found;
                LLWorld::getInstance()->getAvatars(&found, nullptr, gAgent.getPositionGlobal(), NEARBY_METERS);
                near.insert(found.begin(), found.end());
                near.erase(gAgentID);
            }
            if (region_id == mRegion)
            {
                tell("nearby", near, mNear, "arrived", "left");
            }
            mRegion = region_id; // after a teleport, everyone around is new, so nothing is told
            mNear = near;
        }

        static void tell(const std::string& kind, const std::set<LLUUID>& now, const std::set<LLUUID>& before, const std::string& added, const std::string& removed)
        {
            for (const LLUUID& id : now)
            {
                if (!before.count(id))
                {
                    report(kind, id, added);
                }
            }
            for (const LLUUID& id : before)
            {
                if (!now.count(id))
                {
                    report(kind, id, removed);
                }
            }
        }

        std::set<LLUUID> mOnline, mNear;
        bool mFriendsKnown = false;
        LLUUID mRegion;
    };

    std::unique_ptr<PeopleWatch> sWatch;
}

void FSMCPTools::watchPeople(bool on)
{
    if (!on)
    {
        sWatch.reset();
    }
    else if (!sWatch)
    {
        sWatch = std::make_unique<PeopleWatch>();
    }
}

std::string FSMCPTools::windowOpened(const std::string& name, const LLSD& key)
{
    LLFloater* window = LLFloaterReg::findInstance(name, key);
    if (!window)
    {
        fail("Firestorm did not open the window.");
    }
    std::string known = name;
    for (S32 copy = 2; sWindows.count(known) && sWindows[known].get() && sWindows[known].get() != window; ++copy)
    {
        known = llformat("%s %d", name.c_str(), copy);
    }
    sWindows[known] = window->getHandle();
    return known;
}

void FSMCPTools::registerDisplayTools(Registry& tools)
{
    tools["open_script"] = open_script;
    tools["open_notecard"] = open_notecard;
    tools["show_script_errors"] = [](const LLSD&)
    {
        LLFloaterScriptDebug::show(LLUUID::null);
        return LLSD();
    };
    tools["open_inventory"] = [](const LLSD&)
    {
        LLFloaterReg::showInstance("inventory");
        return llsd::map("window", windowOpened("inventory"));
    };
    tools["show_in_inventory"] = [](const LLSD& args)
    {
        const LLUUID id = args["item_id"].asUUID();
        if (!gInventory.getObject(id))
        {
            fail("There is no inventory item or folder with this UUID.");
        }
        LLInventoryPanel::openInventoryPanelAndSetSelection(true, id, true, true, true);
        return LLSD();
    };
    tools["open_item"] = open_item;
    tools["open_object_contents"] = [](const LLSD& args) { return open_build_window(part(args), "content"); };
    tools["open_build_window"] = [](const LLSD& args)
    {
        return open_build_window(args.has("object_id") ? part(args) : nullptr, args.has("tab") ? args["tab"].asString() : "general");
    };
    tools["highlight_object"] = highlight_object;
    tools["highlight_face"] = highlight_face;
    tools["look_at_object"] = [](const LLSD& args)
    {
        if (!handle_zoom_to_object(part(args)->getID()))
        {
            fail("The camera can't reach this object.");
        }
        return LLSD();
    };
    tools["open_profile"] = [](const LLSD& args)
    {
        if (args.has("agent_id") == args.has("group_id"))
        {
            fail("Give agent_id or group_id, one of them.");
        }
        if (args.has("group_id"))
        {
            LLGroupActions::show(args["group_id"].asUUID());
            return LLSD();
        }
        if (!RlvActions::canShowName(RlvActions::SNC_DEFAULT, args["agent_id"].asUUID()))
        {
            fail("RLV restrictions hide names.");
        }
        LLAvatarActions::showProfile(args["agent_id"].asUUID());
        return LLSD();
    };
    tools["open_conversation"] = [](const LLSD& args)
    {
        if (args.has("agent_id"))
        {
            LLAvatarActions::startIM(args["agent_id"].asUUID());
        }
        else if (args.has("group_id"))
        {
            LLGroupActions::startIM(args["group_id"].asUUID());
        }
        else
        {
            LLFloaterReg::showInstance("fs_nearby_chat");
        }
        return LLSD();
    };
    tools["show_on_map"] = show_on_map;
    tools["show_message"] = [](const LLSD& args)
    {
        // Named, so it can't pass for a message from Firestorm or Second Life.
        LLNotificationsUtil::add("SystemMessageTip", llsd::map("MESSAGE", "Message from an AI agent: " + utf8str_truncate(args["text"].asString(), 500)));
        return LLSD();
    };
    tools["close_window"] = close_window;
    tools["save_snapshot"] = save_snapshot;
    tools["open_snapshot_window"] = [](const LLSD&)
    {
        LLFloaterReg::showInstance("snapshot");
        return llsd::map("window", windowOpened("snapshot"));
    };
    tools["get_events"] = [](const LLSD& args)
    {
        std::set<std::string> kinds;
        for (const LLSD& kind : llsd::inArray(args["kinds"]))
        {
            kinds.insert(kind.asString());
        }
        return getEvents(args["since"].asInteger(), limit(args, 100, 500), [&kinds](const LLSD& event)
        {
            return kinds.empty() || kinds.count(event["kind"].asString());
        });
    };
}
