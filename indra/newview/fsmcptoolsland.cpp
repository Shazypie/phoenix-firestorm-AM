/**
 * @file fsmcptoolsland.cpp
 * @brief MCP tools for parcels and regions.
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
#include "llagent.h"
#include "llclipboard.h"
#include "llcorehttputil.h"
#include "llparcel.h"
#include "llparcelselection.h"
#include "llregionflags.h"
#include "llregioninfomodel.h"
#include "llsdutil.h"
#include "llsdutil_math.h"
#include "lltracerecording.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llviewerstats.h"
#include "message.h"
#include "rlvactions.h"
#include "roles_constants.h"

#include <algorithm>

using namespace FSMCPTools;

namespace
{
    constexpr F32 LAND_TIMEOUT = 20.f;
    constexpr F64 LIST_QUIET = 1.5; // seconds without more of an access list, which comes in several messages

    S32 sListParcel = -1;
    U32 sListFlags = 0;
    F64 sListTime = 0.0;

    LLViewerParcelMgr* land()
    {
        return LLViewerParcelMgr::getInstance();
    }

    LLParcel* parcel()
    {
        LLParcel* here = land()->getAgentParcel();
        if (!here || here->getLocalID() < 0)
        {
            fail("The parcel you are on has not loaded yet.");
        }
        return here;
    }

    void require_location()
    {
        if (!RlvActions::canShowLocation())
        {
            fail("RLV restrictions hide your location.");
        }
    }

    void require_power(LLParcel* here, U64 power, const char* what)
    {
        if (!LLViewerParcelMgr::isParcelModifiableByAgent(here, power))
        {
            fail(std::string("You don't have the land rights to change the ") + what + ".");
        }
    }

    const char* rating(U8 access)
    {
        return access >= SIM_ACCESS_ADULT ? "adult" : access >= SIM_ACCESS_MATURE ? "moderate" : "general";
    }

    // Asks the region for its settings, so a change never sends old values back.
    LLRegionInfoModel& region_settings()
    {
        AnswerPtr answer = std::make_shared<Answer>();
        boost::signals2::scoped_connection connection =
            LLRegionInfoModel::instance().setUpdateCallback([answer] { answer->set(true); });
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessage("RequestRegionInfo");
        msg->nextBlock("AgentData");
        msg->addUUID("AgentID", gAgentID);
        msg->addUUID("SessionID", gAgentSessionID);
        gAgent.sendReliableMessage();
        waitFor(answer, LAND_TIMEOUT, "Loading the region's settings");
        return LLRegionInfoModel::instance();
    }

    LLSD get_region_info(const LLSD&)
    {
        require_location();
        const LLRegionInfoModel& info = region_settings();
        const LLViewerRegion* here = region();
        LLTrace::Recording& stats = LLTrace::get_frame_recording().getLastRecording();
        auto flag = [&info](U64 bit) { return (info.mRegionFlags & bit) != 0; };
        LLSD result;
        result["name"] = here->getName();
        result["region_id"] = here->getRegionID();
        result["owner_id"] = here->getOwner();
        result["estate_id"] = (S32)info.mEstateID;
        result["you_can_manage"] = here->canManageEstate();
        result["rating"] = rating(here->getSimAccess());
        result["size"] = here->getWidth();
        result["water_height"] = here->getWaterHeight();
        result["kind"] = here->getLocalizedSimProductName();
        result["settings"] = llsd::map("block_terraform", flag(REGION_FLAGS_BLOCK_TERRAFORM), "block_fly", flag(REGION_FLAGS_BLOCK_FLY),
            "allow_damage", flag(REGION_FLAGS_ALLOW_DAMAGE), "restrict_push", flag(REGION_FLAGS_RESTRICT_PUSHOBJECT),
            "allow_land_resell", !flag(REGION_FLAGS_BLOCK_LAND_RESELL), "allow_parcel_changes", flag(REGION_FLAGS_ALLOW_PARCEL_CHANGES),
            "agent_limit", (S32)info.mAgentLimit, "object_bonus", info.mObjectBonusFactor, "max_objects", (S32)here->getMaxTasks());
        result["performance"] = llsd::map("time_dilation", stats.getLastValue(LLStatViewer::SIM_TIME_DILATION),
            "fps", stats.getLastValue(LLStatViewer::SIM_FPS), "avatars", stats.getLastValue(LLStatViewer::SIM_MAIN_AGENTS),
            "active_scripts", stats.getLastValue(LLStatViewer::SIM_ACTIVE_SCRIPTS),
            "scripts_run_percent", F64(stats.getLastValue(LLStatViewer::SIM_PERCENTAGE_SCRIPTS_RUN).value()),
            "frame_ms", F64(stats.getLastValue(LLStatViewer::SIM_FRAME_TIME).value()),
            "scripts_ms", F64(stats.getLastValue(LLStatViewer::SIM_SCRIPTS_TIME).value()));
        return result;
    }

    LLSD get_parcel_info(const LLSD&)
    {
        require_location();
        const LLParcel* p = parcel();
        static const char* landings[] = { "blocked", "landing_point", "anywhere" };
        LLSD result;
        result["name"] = p->getName();
        result["description"] = p->getDesc();
        result["local_id"] = p->getLocalID();
        result["owner_id"] = p->getOwnerID();
        result["group_id"] = p->getGroupID();
        result["group_owned"] = p->getIsGroupOwned();
        result["area"] = p->getArea();
        const S32 capacity = ll_round(p->getMaxPrimCapacity() * p->getParcelPrimBonus());
        const S32 region_free = p->getSimWideMaxPrimCapacity() - p->getSimWidePrimCount();
        result["land_impact"] = llsd::map("allowed", capacity, "used", p->getPrimCount(), "free", region_free,
            "by_owner", p->getOwnerPrimCount(), "by_group", p->getGroupPrimCount(), "by_others", p->getOtherPrimCount(),
            "note", "Free counts all land of this owner in the region, since it is shared.");
        result["music_url"] = p->getMusicURL();
        result["media_url"] = p->getMediaURL();
        result["landing"] = landings[llclamp((S32)p->getLandingType(), 0, 2)];
        result["landing_position"] = ll_sd_from_vector3(p->getUserLocation());
        result["for_sale"] = p->getForSale();
        if (p->getForSale())
        {
            result["sale_price"] = p->getSalePrice();
        }
        result["auto_return_minutes"] = p->getCleanOtherTime();
        result["rules"] = llsd::map("everyone_build", p->getAllowModify(), "group_build", p->getAllowGroupModify(),
            "everyone_scripts", p->getAllowOtherScripts(), "group_scripts", p->getAllowGroupScripts(),
            "everyone_object_entry", p->getAllowAllObjectEntry(), "group_object_entry", p->getAllowGroupObjectEntry(),
            "everyone_fly", p->getAllowFly(), "everyone_landmark", p->getParcelFlag(PF_ALLOW_LANDMARK), "no_push", p->getRestrictPushObject(),
            "safe", !p->getAllowDamage(), "see_avatars", p->getSeeAVs(), "sound_local", p->getSoundLocal(),
            "show_in_search", p->getParcelFlag(PF_SHOW_DIRECTORY));
        return result;
    }

    LLSD get_land_permissions(const LLSD&)
    {
        const LLParcel* p = parcel();
        const LLViewerRegion* here = region();
        auto power = [p](U64 bit) { return LLViewerParcelMgr::isParcelModifiableByAgent(p, bit); };
        LLSD result;
        result["build_and_rez"] = land()->allowAgentBuild(p);
        result["run_scripts"] = land()->allowAgentScripts(here, p) || p->getOwnerID() == gAgentID
            || (p->getAllowGroupScripts() && p->getGroupID().notNull() && gAgent.getGroupID() == p->getGroupID());
        result["fly"] = land()->allowAgentFly(here, p);
        result["push"] = land()->allowAgentPush(here, p);
        result["damage"] = land()->allowAgentDamage(here, p);
        result["voice"] = land()->allowAgentVoice(here, p);
        result["terraform"] = here->canManageEstate()
            || (!here->getRegionFlag(REGION_FLAGS_BLOCK_TERRAFORM) && (p->allowTerraformBy(gAgentID) || power(GP_LAND_EDIT)));
        result["you_own_it"] = p->getOwnerID() == gAgentID;
        result["you_manage_the_region"] = here->canManageEstate();
        result["active_group_is_the_land_group"] = p->getGroupID().notNull() && gAgent.getGroupID() == p->getGroupID();
        result["you_can_change"] = llsd::map("name_and_description", power(GP_LAND_CHANGE_IDENTITY), "options", power(GP_LAND_OPTIONS),
            "music_and_media", power(GP_LAND_CHANGE_MEDIA), "landing_point", power(GP_LAND_SET_LANDING_POINT),
            "allowed_list", power(GP_LAND_MANAGE_ALLOWED), "ban_list", power(GP_LAND_MANAGE_BANNED),
            "environment", power(GP_LAND_ALLOW_ENVIRONMENT) || p->getRegionAllowEnvironmentOverride());
        return result;
    }

    // Selects the parcel you are on and waits for both complete access lists. Changing a list replaces it as
    // a whole, so a list that has not fully arrived must never be sent back.
    LLParcel* parcel_with_lists(LLParcelSelectionHandle& selection)
    {
        const S32 id = parcel()->getLocalID();
        sListParcel = -1;
        sListFlags = 0;
        selection = land()->selectParcelAt(gAgent.getPositionGlobal());
        const bool loaded = waitUntil(LAND_TIMEOUT, [id]
        {
            return sListParcel == id && (sListFlags & AL_ACCESS) && (sListFlags & AL_BAN) && LLTimer::getTotalSeconds() - sListTime > LIST_QUIET;
        });
        LLParcel* selected = selection->getParcel();
        if (!loaded || !selected || selected->getLocalID() != id)
        {
            fail("The region did not send this parcel's access lists. It sends them only to people who may manage them.");
        }
        return selected;
    }

    LLSD list_to_sd(const LLAccessEntry::map& list)
    {
        LLSD result = LLSD::emptyArray();
        for (const auto& [id, entry] : list)
        {
            LLSD each = llsd::map("agent_id", id);
            if (entry.mTime != 0)
            {
                each["until"] = LLDate((F64)entry.mTime).asString();
            }
            result.append(each);
        }
        return result;
    }

    LLSD access_to_sd(const LLParcel* p)
    {
        return llsd::map("public_access", !p->getParcelFlag(PF_USE_ACCESS_LIST), "group_access", p->getParcelFlag(PF_USE_ACCESS_GROUP),
            "group_id", p->getGroupID(), "sells_passes", p->getParcelFlag(PF_USE_PASS_LIST), "pass_price", p->getPassPrice(),
            "pass_hours", p->getPassHours(), "allowed", list_to_sd(p->mAccessList), "banned", list_to_sd(p->mBanList));
    }

    LLSD set_parcel_access(const LLSD& args)
    {
        LLParcel* here = parcel();
        if (args.has("public_access") || args.has("group_access") || args.has("allow_ids") || args.has("remove_allowed_ids"))
        {
            require_power(here, GP_LAND_MANAGE_ALLOWED, "allowed list");
        }
        if (args.has("ban_ids") || args.has("remove_banned_ids"))
        {
            require_power(here, GP_LAND_MANAGE_BANNED, "ban list");
        }
        for (const LLUUID& id : ids(args["ban_ids"]))
        {
            if (id == gAgentID || id == here->getOwnerID())
            {
                fail("You and the owner can't be banned.");
            }
        }
        LLParcelSelectionHandle selection;
        LLParcel* p = parcel_with_lists(selection);
        U32 changed = 0;
        const S32 until = args["hours"].asInteger() > 0 ? (S32)(time(nullptr) + args["hours"].asInteger() * 3600) : 0;
        // Work on copies first, so a full list changes nothing.
        LLAccessEntry::map allowed = p->mAccessList, banned = p->mBanList;
        auto edit = [&changed, until](LLAccessEntry::map& list, const LLSD& add, const LLSD& remove, U32 flag)
        {
            for (const LLUUID& id : ids(remove))
            {
                list.erase(id);
                changed |= flag;
            }
            for (const LLUUID& id : ids(add))
            {
                LLAccessEntry entry;
                entry.mID = id;
                entry.mTime = until;
                list[id] = entry;
                changed |= flag;
            }
            if (list.size() > (size_t)PARCEL_MAX_ACCESS_LIST)
            {
                fail(llformat("A list can hold %d avatars.", PARCEL_MAX_ACCESS_LIST));
            }
        };
        edit(allowed, args["allow_ids"], args["remove_allowed_ids"], AL_ACCESS);
        edit(banned, args["ban_ids"], args["remove_banned_ids"], AL_BAN);
        p->mAccessList = allowed;
        p->mBanList = banned;
        if (args.has("public_access") || args.has("group_access"))
        {
            const bool open = args.has("public_access") ? args["public_access"].asBoolean() : !p->getParcelFlag(PF_USE_ACCESS_LIST);
            bool group = args.has("group_access") ? args["group_access"].asBoolean() : p->getParcelFlag(PF_USE_ACCESS_GROUP);
            if (!open && !args.has("group_access"))
            {
                group = true; // as the About Land window does, so closing the land can't lock its own group out
            }
            p->setParcelFlag(PF_USE_ACCESS_GROUP, group && p->getGroupID().notNull());
            p->setParcelFlag(PF_USE_ACCESS_LIST, !open);
            if (open)
            {
                p->setParcelFlag(PF_USE_PASS_LIST, false);
            }
            p->setParcelFlag(PF_USE_BAN_LIST, true);
            land()->sendParcelPropertiesUpdate(p);
        }
        if (changed)
        {
            land()->sendParcelAccessListUpdate(changed);
        }
        return access_to_sd(p);
    }

    std::string checked_url(const LLSD& value)
    {
        const std::string url = value.asString();
        if (!url.empty() && url.compare(0, 7, "http://") != 0 && url.compare(0, 8, "https://") != 0)
        {
            fail("Addresses must start with http:// or https://.");
        }
        return url;
    }

    LLSD set_parcel_settings(const LLSD& args)
    {
        LLParcel* p = parcel();
        static const std::pair<const char*, U32> flags[] = {
            { "everyone_build", PF_CREATE_OBJECTS }, { "group_build", PF_CREATE_GROUP_OBJECTS }, { "everyone_scripts", PF_ALLOW_OTHER_SCRIPTS },
            { "group_scripts", PF_ALLOW_GROUP_SCRIPTS }, { "everyone_object_entry", PF_ALLOW_ALL_OBJECT_ENTRY },
            { "group_object_entry", PF_ALLOW_GROUP_OBJECT_ENTRY }, { "everyone_fly", PF_ALLOW_FLY }, { "everyone_landmark", PF_ALLOW_LANDMARK },
            { "no_push", PF_RESTRICT_PUSHOBJECT }, { "sound_local", PF_SOUND_LOCAL } };
        // Check every right before changing anything.
        if (args.has("name") || args.has("description"))
        {
            require_power(p, GP_LAND_CHANGE_IDENTITY, "name and description");
        }
        if (args.has("music_url") || args.has("media_url") || args.has("sound_local"))
        {
            require_power(p, GP_LAND_CHANGE_MEDIA, "music and media");
        }
        if (args.has("landing") || args.has("landing_position"))
        {
            require_power(p, GP_LAND_SET_LANDING_POINT, "landing point");
        }
        if (args.has("show_in_search"))
        {
            require_power(p, GP_LAND_FIND_PLACES, "search listing");
        }
        const bool options = args.has("safe") || args.has("see_avatars")
            || std::any_of(std::begin(flags), std::end(flags), [&args](const auto& f) { return f.second != PF_SOUND_LOCAL && args.has(f.first); });
        if (options)
        {
            require_power(p, GP_LAND_OPTIONS, "options");
        }
        const std::string music = checked_url(args["music_url"]), media = checked_url(args["media_url"]);
        const std::string landing = args["landing"].asString();
        if (landing == "landing_point" && !args.has("landing_position") && p->getUserLocation().isExactlyZero())
        {
            fail("Give landing_position too.");
        }
        if (args.has("landing_position") && !land()->inAgentParcel(region()->getPosGlobalFromRegion(vec3(args["landing_position"]))))
        {
            fail("The landing position must be on this parcel.");
        }

        if (args.has("name"))        { p->setName(args["name"].asString()); }
        if (args.has("description")) { p->setDesc(args["description"].asString()); }
        if (args.has("music_url"))   { p->setMusicURL(music); }
        if (args.has("media_url"))   { p->setMediaURL(media); }
        for (const auto& [key, bit] : flags)
        {
            if (args.has(key))
            {
                p->setParcelFlag(bit, args[key].asBoolean());
            }
        }
        if (args.has("safe"))             { p->setParcelFlag(PF_ALLOW_DAMAGE, !args["safe"].asBoolean()); }
        if (args.has("see_avatars"))      { p->setSeeAVs(args["see_avatars"].asBoolean()); }
        if (args.has("show_in_search"))   { p->setParcelFlag(PF_SHOW_DIRECTORY, args["show_in_search"].asBoolean()); }
        if (args.has("landing_position")) { p->setUserLocation(vec3(args["landing_position"])); }
        if (args.has("landing"))
        {
            p->setLandingType(landing == "anywhere" ? LLParcel::L_DIRECT : landing == "blocked" ? LLParcel::L_NONE : LLParcel::L_LANDING_POINT);
        }
        land()->sendParcelPropertiesUpdate(p);
        waitUntil(3.f, [] { return false; });
        return get_parcel_info(LLSD());
    }

    LLSD set_region_settings(const LLSD& args)
    {
        const std::string url = region()->getCapability("DispatchRegionInfo");
        if (!region()->canManageEstate() || url.empty())
        {
            fail("You are not an owner or manager of this region.");
        }
        const LLRegionInfoModel& info = region_settings();
        auto flag = [&info](U64 bit) { return (info.mRegionFlags & bit) != 0; };
        auto choose = [&args](const char* key, bool now) { return args.has(key) ? args[key].asBoolean() : now; };
        const S32 most = info.mHardAgentLimit > 0 ? info.mHardAgentLimit : 100;
        if (args.has("agent_limit") && (args["agent_limit"].asInteger() < 1 || args["agent_limit"].asInteger() > most))
        {
            fail(llformat("agent_limit must be from 1 to %d.", most));
        }
        if (args.has("object_bonus") && (args["object_bonus"].asReal() < 1.0 || args["object_bonus"].asReal() > 10.0))
        {
            fail("object_bonus must be from 1 to 10.");
        }
        U8 access = info.mSimAccess;
        if (args.has("rating"))
        {
            const std::string wanted = args["rating"].asString();
            access = wanted == "adult" ? SIM_ACCESS_ADULT : wanted == "moderate" ? SIM_ACCESS_MATURE : SIM_ACCESS_PG;
        }
        LLSD body;
        body["block_terraform"] = choose("block_terraform", flag(REGION_FLAGS_BLOCK_TERRAFORM));
        body["block_fly"] = choose("block_fly", flag(REGION_FLAGS_BLOCK_FLY));
        body["block_fly_over"] = flag(REGION_FLAGS_BLOCK_FLYOVER);
        body["allow_damage"] = choose("allow_damage", flag(REGION_FLAGS_ALLOW_DAMAGE));
        body["allow_land_resell"] = choose("allow_land_resell", !flag(REGION_FLAGS_BLOCK_LAND_RESELL));
        body["agent_limit"] = args.has("agent_limit") ? args["agent_limit"].asReal() : (F64)info.mAgentLimit;
        body["prim_bonus"] = args.has("object_bonus") ? args["object_bonus"].asReal() : (F64)info.mObjectBonusFactor;
        body["sim_access"] = (S32)access;
        body["restrict_pushobject"] = choose("restrict_push", flag(REGION_FLAGS_RESTRICT_PUSHOBJECT));
        body["allow_parcel_changes"] = choose("allow_parcel_changes", flag(REGION_FLAGS_ALLOW_PARCEL_CHANGES));
        body["block_parcel_search"] = flag(REGION_FLAGS_BLOCK_PARCEL_SEARCH);
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("FSMCPRegion", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        const LLSD answer = adapter->postAndSuspend(std::make_shared<LLCore::HttpRequest>(), url, body);
        if (!LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(answer[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]))
        {
            fail("The region refused the change.");
        }
        waitUntil(2.f, [] { return false; });
        return get_region_info(LLSD());
    }

    LLSD get_location_uuids(const LLSD&)
    {
        require_location();
        const LLParcel* p = parcel();
        LLSD result = llsd::map("region_id", region()->getRegionID(), "region_owner_id", region()->getOwner(), "parcel_owner_id", p->getOwnerID(),
                                "parcel_group_id", p->getGroupID());
        const std::string url = region()->getCapability("RemoteParcelRequest");
        if (!url.empty())
        {
            const LLSD body = llsd::map("location", ll_sd_from_vector3(gAgent.getPositionAgent()), "region_id", region()->getRegionID());
            auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("FSMCPParcelID", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            const LLSD answer = adapter->postAndSuspend(std::make_shared<LLCore::HttpRequest>(), url, body);
            result["parcel_id"] = answer["parcel_id"];
        }
        return result;
    }

    // Selects the whole parcel you are on, as its windows need.
    LLParcelSelectionHandle select_parcel()
    {
        const S32 id = parcel()->getLocalID();
        LLParcelSelectionHandle selection = land()->selectParcelAt(gAgent.getPositionGlobal());
        waitUntil(2.f, [] { return false; });
        if (!selection->getParcel() || selection->getParcel()->getLocalID() != id || !selection->getWholeParcelSelected())
        {
            fail("The parcel did not load. Try again.");
        }
        return selection;
    }

    LLSD abandon_land(const LLSD& args)
    {
        const LLParcel* p = parcel();
        if (p->getName() != args["parcel_name"].asString())
        {
            fail("You are on a parcel named \"" + p->getName() + "\", which is not the name you gave.");
        }
        if (!LLViewerParcelMgr::isParcelOwnedByAgent(p, GP_LAND_RELEASE))
        {
            fail("You don't have the right to give up this land.");
        }
        LLParcelSelectionHandle selection = select_parcel();
        land()->startReleaseLand();
        return llsd::map("waiting_for_user", true, "note", "Firestorm now asks the user to confirm in its own window. Nothing has been given up yet.");
    }
}

void FSMCPTools::onParcelAccessList(S32 parcel_id, U32 flags)
{
    if (parcel_id != sListParcel)
    {
        sListParcel = parcel_id;
        sListFlags = 0;
    }
    sListFlags |= flags;
    sListTime = LLTimer::getTotalSeconds();
}

void FSMCPTools::registerLandTools(Registry& tools)
{
    tools["get_region_info"] = get_region_info;
    tools["get_parcel_info"] = get_parcel_info;
    tools["get_land_permissions"] = get_land_permissions;
    tools["get_parcel_access"] = [](const LLSD&)
    {
        LLParcelSelectionHandle selection;
        return access_to_sd(parcel_with_lists(selection));
    };
    tools["set_parcel_settings"] = set_parcel_settings;
    tools["set_parcel_access"] = set_parcel_access;
    tools["set_region_settings"] = set_region_settings;
    tools["get_location_uuids"] = get_location_uuids;
    tools["buy_land"] = [](const LLSD&)
    {
        LLParcelSelectionHandle selection = select_parcel();
        land()->startBuyLand();
        return llsd::map("waiting_for_user", true, "note", "The buy land window is open. Only the user can complete the purchase.");
    };
    tools["abandon_land"] = abandon_land;
    tools["copy_uuid"] = [](const LLSD& args)
    {
        const LLWString text = utf8str_to_wstring(args["id"].asString());
        LLClipboard::instance().copyToClipboard(text, 0, (S32)text.size());
        return LLSD();
    };
}
