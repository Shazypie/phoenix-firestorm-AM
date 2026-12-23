/**
 * @file fsmcptoolssocial.cpp
 * @brief MCP tools for chat, people, money and giving.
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

#include "fsnearbychathub.h"
#include "llagent.h"
#include "llavataractions.h"
#include "llavatarname.h"
#include "llavatarnamecache.h"
#include "llavatarpropertiesprocessor.h"
#include "llcachename.h"
#include "llcallingcard.h"
#include "llcorehttputil.h"
#include "llgiveinventory.h"
#include "llimview.h"
#include "llinventorymodel.h"
#include "llnotifications.h"
#include "llnotificationsutil.h"
#include "llsdutil.h"
#include "llstatusbar.h"
#include "lltransactiontypes.h"
#include "lluri.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewermessage.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "message.h"
#include "rlvactions.h"
#include "roles_constants.h"

using namespace FSMCPTools;

namespace
{
    constexpr size_t MAX_CHAT_BYTES = 1023;
    constexpr size_t MAX_OFFER_BYTES = 500;
    constexpr size_t MAX_LURE_BYTES = 120; // a teleport offer holds 254 bytes, with the place's SLURL
    constexpr F32 NAME_TIMEOUT = 10.f;

    void require_name(const LLUUID& agent_id)
    {
        if (!RlvActions::canShowName(RlvActions::SNC_DEFAULT, agent_id))
        {
            fail("RLV restrictions hide names.");
        }
    }

    // Empty when Second Life doesn't answer.
    std::string avatar_name(const LLUUID& id)
    {
        AnswerPtr answer = std::make_shared<Answer>();
        LLAvatarNameCache::get(id, [answer](const LLUUID&, const LLAvatarName& name) { answer->set(name.getCompleteName()); });
        waitUntil(NAME_TIMEOUT, [answer] { return answer->ready; });
        return answer->value.asString();
    }

    LLSD events_of(const LLSD& args, const std::string& kind, const LLUUID& session = LLUUID::null)
    {
        return getEvents(args["since"].asInteger(), limit(args, 50, 500), [&](const LLSD& event)
        {
            return event["kind"].asString() == kind && (session.isNull() || event["session_id"].asUUID() == session);
        });
    }

    // ---- Chat ----

    std::string chat_text(const LLSD& args)
    {
        const std::string text = args["text"].asString();
        if (text.empty())
        {
            fail("The text is empty.");
        }
        return text;
    }

    LLSD send_nearby_chat(const LLSD& args)
    {
        const std::string text = chat_text(args);
        if (text.size() > MAX_CHAT_BYTES)
        {
            fail("Nearby chat allows 1023 bytes at a time.");
        }
        const S32 channel = args["channel"].asInteger();
        if (channel != 0 && !RlvActions::canSendChannel(channel))
        {
            fail("RLV restrictions stop you from using this channel.");
        }
        const std::string volume = args["volume"].asString();
        const EChatType type = volume == "whisper" ? CHAT_TYPE_WHISPER : volume == "shout" ? CHAT_TYPE_SHOUT : CHAT_TYPE_NORMAL;
        const LLWString wide = utf8str_to_wstring(text);
        FSNearbyChat::sendChatFromViewer(wide, wide, type, gSavedSettings.getBOOL("PlayChatAnim"), channel);
        return LLSD();
    }

    LLSD read_ims(const LLSD& args)
    {
        if (!args.has("agent_id"))
        {
            return events_of(args, "im");
        }
        const LLUUID session_id = LLIMMgr::computeSessionID(IM_NOTHING_SPECIAL, args["agent_id"].asUUID());
        const LLIMModel::LLIMSession* session = LLIMModel::getInstance()->findIMSession(session_id);
        if (!session || args.has("since"))
        {
            return events_of(args, "im", session_id);
        }
        // An open conversation also holds saved history. The newest message is first.
        LLSD messages = LLSD::emptyArray();
        const S32 most = limit(args, 50, 500);
        for (const LLSD& message : session->mMsgs)
        {
            if ((S32)messages.size() >= most)
            {
                break;
            }
            messages.insert(0, llsd::map("from", message["from"], "from_id", message["from_id"], "time", message["time"], "text", message["message"]));
        }
        return llsd::map("with", session->mName, "messages", messages);
    }

    LLSD send_im(const LLSD& args)
    {
        const std::string text = chat_text(args);
        const LLUUID id = args["agent_id"].asUUID();
        if (id.isNull() || id == gAgentID)
        {
            fail("Give another avatar's UUID.");
        }
        if (!RlvActions::canStartIM(id) || !RlvActions::canSendIM(id))
        {
            fail("RLV restrictions stop you from sending this IM.");
        }
        const std::string name = avatar_name(id);
        if (name.empty())
        {
            fail("There is no avatar with this UUID, or its name did not load.");
        }
        const LLUUID session = gIMMgr->addSession(name, IM_NOTHING_SPECIAL, id);
        if (session.isNull())
        {
            fail("Firestorm could not open this conversation.");
        }
        LLIMModel::sendMessage(text, session, id, IM_NOTHING_SPECIAL);
        return llsd::map("sent_to", name);
    }

    void require_group(const LLUUID& id)
    {
        if (!gAgent.isInGroup(id))
        {
            fail("You are not in that group.");
        }
    }

    LLSD send_group_message(const LLSD& args)
    {
        const std::string text = chat_text(args);
        const LLUUID id = args["group_id"].asUUID();
        require_group(id);
        LLGroupData group;
        gAgent.getGroupData(id, group);
        if (!gAgent.hasPowerInGroup(id, GP_SESSION_JOIN) || !RlvActions::canStartIM(id) || !RlvActions::canSendIM(id))
        {
            fail("You may not chat in this group.");
        }
        const LLUUID session_id = gIMMgr->addSession(group.mName, IM_SESSION_GROUP_START, id);
        auto session = [&session_id] { return LLIMModel::getInstance()->findIMSession(session_id); };
        if (!waitUntil(30.f, [&session] { return session() && session()->mSessionInitialized; }))
        {
            fail("The group chat did not open.");
        }
        LLIMModel::sendMessage(text, session_id, id, session()->mType);
        return llsd::map("sent_to", group.mName);
    }

    // ---- People ----

    LLSD list_friends(const LLSD& args)
    {
        LLAvatarTracker::buddy_map_t buddies;
        LLAvatarTracker::instance().copyBuddyList(buddies);
        const bool online_only = args["online_only"].asBoolean();
        std::map<LLUUID, bool> wanted;
        for (const auto& [id, relationship] : buddies)
        {
            if (relationship && (!online_only || relationship->isOnline()))
            {
                wanted[id] = relationship->isOnline();
                LLAvatarName name;
                LLAvatarNameCache::get(id, &name); // asks for names that are missing
            }
        }
        waitUntil(NAME_TIMEOUT, [&wanted]
        {
            LLAvatarName name;
            return std::all_of(wanted.begin(), wanted.end(), [&name](const auto& each) { return LLAvatarNameCache::get(each.first, &name); });
        });
        LLSD friends = LLSD::emptyArray();
        for (const auto& [id, online] : wanted)
        {
            LLAvatarName name;
            friends.append(llsd::map("agent_id", id, "name", LLAvatarNameCache::get(id, &name) ? name.getCompleteName() : std::string(), "online", online));
        }
        return llsd::map("friends", friends);
    }

    class ProfileObserver : public LLAvatarPropertiesObserver
    {
    public:
        explicit ProfileObserver(const LLUUID& id) : mID(id)
        {
            LLAvatarPropertiesProcessor::getInstance()->addObserver(mID, this);
            LLAvatarPropertiesProcessor::getInstance()->sendAvatarPropertiesRequest(mID);
        }
        ~ProfileObserver()
        {
            LLAvatarPropertiesProcessor::getInstance()->removeObserver(mID, this);
        }
        void processProperties(void* data, EAvatarProcessorType type) override
        {
            LLAvatarData profile;
            if (type == APT_PROPERTIES)
            {
                profile = *static_cast<LLAvatarData*>(data);
            }
            else if (type == APT_PROPERTIES_LEGACY)
            {
                profile = LLAvatarData(*static_cast<LLAvatarLegacyData*>(data));
            }
            if (profile.avatar_id != mID)
            {
                return;
            }
            mProfile = llsd::map("about", profile.about_text, "first_life", profile.fl_about_text, "web_page", profile.profile_url,
                "partner_id", profile.partner_id, "online", (profile.flags & AVATAR_ONLINE) != 0);
            if (!profile.hide_age)
            {
                mProfile["born"] = profile.born_on.asString();
            }
            mProfile["groups"] = LLSD::emptyArray();
            for (const auto& group : profile.group_list)
            {
                mProfile["groups"].append(llsd::map("group_id", group.group_id, "name", group.group_name));
            }
        }
        LLSD mProfile;

    private:
        LLUUID mID;
    };

    LLSD get_profile(const LLSD& args)
    {
        const LLUUID id = args["agent_id"].asUUID();
        require_name(id);
        ProfileObserver observer(id);
        if (!waitUntil(20.f, [&observer] { return observer.mProfile.isDefined(); }))
        {
            fail("Second Life did not send this profile.");
        }
        LLSD result = observer.mProfile;
        result["agent_id"] = id;
        result["name"] = avatar_name(id);
        return result;
    }

    // Another avatar and the message to send along, checked. Returns the avatar's name.
    std::string invitee(const LLSD& args, LLUUID& id, std::string& message, size_t most = MAX_OFFER_BYTES)
    {
        id = args["agent_id"].asUUID();
        if (id.isNull() || id == gAgentID)
        {
            fail("Give another avatar's UUID.");
        }
        message = args["message"].asString();
        if (message.size() > most)
        {
            fail(llformat("The message can hold %d bytes.", (S32)most));
        }
        const std::string name = avatar_name(id);
        if (name.empty())
        {
            fail("There is no avatar with this UUID, or its name did not load.");
        }
        return name;
    }

    LLSD add_friend(const LLSD& args)
    {
        LLUUID id;
        std::string message;
        require_name(args["agent_id"].asUUID());
        const std::string name = invitee(args, id, message);
        if (LLAvatarTracker::instance().isBuddy(id))
        {
            fail(name + " is already your friend.");
        }
        // The same as LLAvatarActions::requestFriendship, after its dialog.
        send_improved_im(id, name, message.empty() ? "Would you be my friend?" : message, IM_ONLINE, IM_FRIENDSHIP_OFFERED,
                         gInventory.findCategoryUUIDForType(LLFolderType::FT_CALLINGCARD));
        LLNotificationsUtil::add("FriendshipOffered", llsd::map("TO_NAME", name), llsd::map("from_id", id));
        return llsd::map("sent_to", name, "note", "They become your friend when they accept.");
    }

    LLSD offer_teleport(const LLSD& args)
    {
        LLUUID id;
        std::string message;
        const std::string name = invitee(args, id, message, MAX_LURE_BYTES);
        region();
        if (!LLAvatarActions::canOfferTeleport(id))
        {
            fail("You can't offer this avatar a teleport. They may be offline, or RLV restrictions hide your location.");
        }
        const bool show_name = RlvActions::canShowName(RlvActions::SNC_TELEPORTOFFER, id);
        LLSD payload = llsd::map("rlv_shownames", !show_name); // as handle_lure() sets it: true hides the name
        payload["ids"].append(id);
        send_lures(llsd::map("payload", payload), llsd::map("message", message));
        return llsd::map("sent_to", show_name ? name : std::string(), "note", "They come to where you are now if they accept.");
    }

    LLSD request_teleport(const LLSD& args)
    {
        LLUUID id;
        std::string message;
        const std::string name = invitee(args, id, message);
        if (gSavedPerAccountSettings.getBOOL("FSRejectTeleportOffersMode"))
        {
            fail("Firestorm is set to reject teleport offers, so their answer would not reach you.");
        }
        if (!LLAvatarActions::canRequestTeleport(id))
        {
            fail("This friend is offline.");
        }
        // Answers the viewer's own prompt with its first button.
        LLNotificationForm form;
        form.addElement("button", "Yes");
        LLAvatarActions::teleport_request_callback(llsd::map("form", form.asLLSD(), "substitutions", llsd::map("uuid", id)),
                                                   llsd::map("Yes", true, "message", message));
        return llsd::map("sent_to", RlvActions::canShowName(RlvActions::SNC_TELEPORTREQUEST, id) ? name : std::string(),
                         "note", "If they agree, Firestorm shows the user a teleport offer to accept.");
    }

    LLSD find_avatar(const LLSD& args)
    {
        if (args.has("agent_id"))
        {
            const LLUUID id = args["agent_id"].asUUID();
            require_name(id);
            return llsd::map("agent_id", id, "name", avatar_name(id));
        }
        std::string text = args["name"].asString();
        if (text.size() < 3)
        {
            fail("Give agent_id, or at least three letters of a name.");
        }
        std::string url = region()->getCapability("AvatarPickerSearch");
        if (url.empty())
        {
            fail("This region can't search for avatars.");
        }
        LLStringUtil::replaceChar(text, '.', ' ');
        url += (url.back() == '/' ? "" : "/") + std::string("?page_size=20&names=") + LLURI::escape(text);
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("FSMCPFindAvatar", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        const LLSD answer = adapter->getAndSuspend(std::make_shared<LLCore::HttpRequest>(), url);
        LLSD avatars = LLSD::emptyArray();
        for (const LLSD& agent : llsd::inArray(answer["agents"]))
        {
            avatars.append(llsd::map("agent_id", agent["id"], "username", agent["username"], "display_name", agent["display_name"]));
        }
        return llsd::map("avatars", avatars);
    }

    LLSD find_group(const LLSD& args)
    {
        if (args.has("group_id"))
        {
            AnswerPtr answer = std::make_shared<Answer>();
            gCacheName->getGroup(args["group_id"].asUUID(), [answer](const LLUUID&, const std::string& name, bool) { answer->set(name); });
            return llsd::map("group_id", args["group_id"], "name", waitFor(answer, NAME_TIMEOUT, "Finding the group"));
        }
        std::string wanted = args["name"].asString();
        LLStringUtil::toLower(wanted);
        LLSD groups = LLSD::emptyArray();
        for (const LLGroupData& group : gAgent.mGroups)
        {
            std::string name = group.mName;
            LLStringUtil::toLower(name);
            if (name.find(wanted) != std::string::npos)
            {
                groups.append(llsd::map("group_id", group.mID, "name", group.mName));
            }
        }
        return llsd::map("groups", groups);
    }

    // ---- Money ----

    S32 balance()
    {
        return gStatusBar ? gStatusBar->getBalance() : 0;
    }

    LLSD money_left()
    {
        const S32 most = gSavedSettings.getS32("FSMCPDailyLimit");
        return llsd::map("balance", balance(), "daily_limit", most, "spent_today", spentToday(), "left_today", llmax(0, most - spentToday()),
            "asks_above", gSavedSettings.getS32("FSMCPAskAbove"));
    }

    // Counts the amount, sends, then waits to see the balance go down.
    LLSD pay(S32 amount, const std::string& to, const std::function<void()>& send)
    {
        const S32 before = balance();
        if (amount > before)
        {
            fail(llformat("You have L$%d, which is not enough.", before));
        }
        spend(amount);
        send();
        const bool seen = amount == 0 || waitUntil(15.f, [before] { return balance() < before; });
        LLSD result = money_left();
        result["amount"] = amount;
        result["to"] = to;
        result["confirmed"] = seen;
        if (!seen)
        {
            result["note"] = "Your balance has not changed yet. Don't pay again before checking with get_balance.";
        }
        return result;
    }

    S32 positive_amount(const LLSD& args)
    {
        const S32 amount = args["amount"].asInteger();
        if (amount < 1)
        {
            fail("The amount must be at least L$1.");
        }
        return amount;
    }

    LLSD pay_avatar(const LLSD& args)
    {
        const S32 amount = positive_amount(args);
        const LLUUID id = args["agent_id"].asUUID();
        if (id == gAgentID || !RlvActions::canPayAvatar(id))
        {
            fail(id == gAgentID ? "That is you." : "RLV restrictions stop you from paying.");
        }
        const std::string name = avatar_name(id);
        if (name.empty())
        {
            fail("There is no avatar with this UUID, or its name did not load.");
        }
        const std::string message = args["message"].asString();
        return pay(amount, name, [&] { give_money(id, region(), amount, false, TRANS_GIFT, message); });
    }

    LLSD pay_object(const LLSD& args)
    {
        const S32 amount = positive_amount(args);
        LLViewerObject* root = rootObject(args);
        const LLUUID id = root->getID();
        if (!root->flagTakesMoney())
        {
            fail("This object doesn't take payments.");
        }
        if (!RlvActions::canPayObject(id))
        {
            fail("RLV restrictions stop you from paying this object.");
        }
        const std::string name = propertiesOf(root).name;
        return pay(amount, name, [&] { give_money(id, objectById(id)->getRegion(), amount, false, TRANS_PAY_OBJECT, name); });
    }

    LLSD buy_object(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID id = root->getID();
        if (!RlvActions::canBuyObject(id))
        {
            fail("RLV restrictions stop you from buying this object.");
        }
        const Properties p = propertiesOf(root);
        if (!p.sale.isForSale())
        {
            fail("This object is not for sale.");
        }
        const S32 price = p.sale.getSalePrice();
        if (price > args["cost"].asInteger())
        {
            fail(llformat("The price is L$%d, which is more than you were told.", price));
        }
        const LLUUID folder = inventoryFolder(args, "folder_id", LLAssetType::AT_OBJECT);
        LLSD result = pay(price, p.name, [&]
        {
            sendObjects("ObjectBuy", { objectById(id) }, true,
                [&p, price](LLViewerObject* o)
                {
                    gMessageSystem->addU32Fast(_PREHASH_ObjectLocalID, o->getLocalID());
                    gMessageSystem->addU8Fast(_PREHASH_SaleType, p.sale.getSaleType());
                    gMessageSystem->addS32Fast(_PREHASH_SalePrice, price);
                },
                [&folder] { gMessageSystem->addUUIDFast(_PREHASH_CategoryID, folder); });
        });
        result["folder_id"] = folder;
        return result;
    }

    LLUUID receiver(const LLSD& args)
    {
        const LLUUID id = args["agent_id"].asUUID();
        if (id == gAgentID || avatar_name(id).empty())
        {
            fail("Give another avatar's UUID.");
        }
        if (!RlvActions::canGiveInventory(id))
        {
            fail("RLV restrictions stop you from giving items.");
        }
        return id;
    }

    LLSD given(bool ok, const std::string& name, bool leaves)
    {
        if (!ok)
        {
            fail(name + " can't be given. You may not have permission to transfer it.");
        }
        return llsd::map("offered", name, "note", leaves ? "Something here can't be copied, so Firestorm asks the user once more before it leaves their inventory."
                                                         : "The other person can accept or decline it.");
    }
}

void FSMCPTools::registerSocialTools(Registry& tools)
{
    tools["read_nearby_chat"] = [](const LLSD& args) { return events_of(args, "chat"); };
    tools["send_nearby_chat"] = send_nearby_chat;
    tools["read_ims"] = read_ims;
    tools["send_im"] = send_im;
    tools["read_group_chat"] = [](const LLSD& args)
    {
        require_group(args["group_id"].asUUID());
        return events_of(args, "group_chat", args["group_id"].asUUID());
    };
    tools["send_group_message"] = send_group_message;
    tools["list_friends"] = list_friends;
    tools["get_profile"] = get_profile;
    tools["add_friend"] = add_friend;
    tools["offer_teleport"] = offer_teleport;
    tools["request_teleport"] = request_teleport;
    tools["find_avatar"] = find_avatar;
    tools["find_group"] = find_group;

    tools["get_balance"] = [](const LLSD&) { return money_left(); };
    tools["pay_avatar"] = pay_avatar;
    tools["pay_object"] = pay_object;
    tools["buy_object"] = buy_object;
    tools["give_item"] = [](const LLSD& args)
    {
        const LLUUID to = receiver(args);
        const LLViewerInventoryItem* item = inventoryItem(args["item_id"].asUUID());
        const std::string name = item->getName();
        const bool copy = item->getPermissions().allowCopyBy(gAgentID);
        if (!LLGiveInventory::isInventoryGiveAcceptable(item))
        {
            fail(name + " can't be given. You may be wearing it, or it may not be transferable.");
        }
        return given(LLGiveInventory::doGiveInventoryItem(to, item), name, !copy);
    };
    tools["give_folder"] = [](const LLSD& args)
    {
        const LLUUID to = receiver(args);
        const LLUUID id = args["folder_id"].asUUID();
        const LLInventoryCategory* folder = gInventory.getCategory(id);
        if (!folder || !gInventory.isObjectDescendentOf(id, gInventory.getRootFolderID()) || id == gInventory.getRootFolderID())
        {
            fail("Give a folder from your own inventory.");
        }
        loadFolder(id);
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        gInventory.collectDescendents(id, folders, items, LLInventoryModel::EXCLUDE_TRASH);
        const bool leaves = std::any_of(items.begin(), items.end(), [](const auto& item) { return !item->getPermissions().allowCopyBy(gAgentID); });
        folder = gInventory.getCategory(id);
        return given(LLGiveInventory::doGiveInventoryCategory(to, folder), folder->getName(), leaves);
    };
}
