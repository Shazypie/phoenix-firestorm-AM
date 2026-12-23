/**
 * @file fsmcptoolsfeatures.cpp
 * @brief MCP tools for Make Over Studio, Quiet Mute, the AI assistant, UUID notecards and uploads into objects.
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

#include "fsaiassistant.h"
#include "fsavatarmutelist.h"
#include "fsbulkupload.h"
#include "fsinventoryuuidreport.h"
#include "fsmakeoverstudio.h"
#include "llagent.h"
#include "llagentwearables.h"
#include "llappearancemgr.h"
#include "llavatarname.h"
#include "llavatarnamecache.h"
#include "llfile.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llsdutil.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llvoavatarself.h"
#include "rlvactions.h"

#include <algorithm>
#include <set>

using namespace FSMCPTools;

namespace
{
    constexpr F32 NAME_TIMEOUT = 5.f;
    constexpr F32 SAVE_TIMEOUT = 60.f;
    constexpr F32 AI_TIMEOUT = 150.f; // longer than the assistant's own limit, so its error arrives

    // ---- Make Over Studio ----

    const char* role_name(const LLUUID& preset)
    {
        const FSMakeoverStudio& studio = FSMakeoverStudio::instance();
        return studio.getRolePreset(FSMakeoverStudio::ROLE_MY_BODY) == preset ? "my_body"
            : studio.getRolePreset(FSMakeoverStudio::ROLE_OUTFIT_BASE) == preset ? "outfit_base" : "";
    }

    FSMakeoverStudio::ERole role_from(const LLSD& args)
    {
        FSMakeoverStudio::ERole role = FSMakeoverStudio::ROLE_MY_BODY;
        if (!FSMakeoverStudio::roleFromString(args["role"].asString(), role))
        {
            fail("role is my_body or outfit_base.");
        }
        return role;
    }

    void load_studio()
    {
        const LLUUID root = FSMakeoverStudio::instance().findRootFolder();
        if (root.notNull())
        {
            loadFolder(root);
        }
    }

    LLUUID preset_from(const LLSD& args)
    {
        load_studio();
        const LLUUID id = args["folder_id"].asUUID();
        if (!FSMakeoverStudio::instance().isPreset(id))
        {
            fail("This is not a Make Over Studio preset. Use list_makeover_presets.");
        }
        return id;
    }

    LLSD preset_to_sd(const LLUUID& id)
    {
        LLInventoryModel::item_array_t items;
        FSMakeoverStudio::instance().getPresetItems(id, items);
        return llsd::map("folder_id", id, "name", gInventory.getCategory(id)->getName(), "role", role_name(id), "items", (S32)items.size());
    }

    LLSD list_makeover_presets(const LLSD&)
    {
        load_studio();
        LLInventoryModel::cat_array_t presets;
        FSMakeoverStudio::instance().getPresets(presets);
        LLSD list = LLSD::emptyArray();
        for (const LLPointer<LLViewerInventoryCategory>& preset : presets)
        {
            list.append(preset_to_sd(preset->getUUID()));
        }
        return llsd::map("presets", list, "can_reset", FSMakeoverStudio::instance().canReset());
    }

    LLSD get_makeover_preset(const LLSD& args)
    {
        const LLUUID id = preset_from(args);
        LLInventoryModel::item_array_t items;
        FSMakeoverStudio::instance().getPresetItems(id, items);
        LLSD list = LLSD::emptyArray();
        for (const LLPointer<LLViewerInventoryItem>& item : items)
        {
            list.append(itemToSD(item));
        }
        LLSD result = preset_to_sd(id);
        result["items"] = list;
        return result;
    }

    // The same choice as in the studio: the user's own wearables, attachments and gestures.
    uuid_vec_t preset_items(const LLSD& args)
    {
        uuid_vec_t chosen;
        if (!args.has("item_ids"))
        {
            LLInventoryModel::item_array_t worn;
            FSMakeoverStudio::getWornItems(worn);
            for (const LLPointer<LLViewerInventoryItem>& item : worn)
            {
                chosen.push_back(item->getUUID());
            }
        }
        const LLUUID trash = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
        for (const LLUUID& id : ids(args["item_ids"]))
        {
            const LLViewerInventoryItem* item = inventoryItem(id);
            if (!item->isWearableType() && item->getType() != LLAssetType::AT_OBJECT && item->getType() != LLAssetType::AT_GESTURE)
            {
                fail(item->getName() + " can't be worn.");
            }
            if (!gInventory.isObjectDescendentOf(item->getUUID(), gInventory.getRootFolderID())
                || gInventory.isObjectDescendentOf(item->getUUID(), trash))
            {
                fail(item->getName() + " is in the Library or the Trash, so it can't go in a preset.");
            }
            if (std::find(chosen.begin(), chosen.end(), item->getUUID()) == chosen.end())
            {
                chosen.push_back(item->getUUID());
            }
        }
        if (chosen.empty())
        {
            fail("There is nothing to save in this preset.");
        }
        return chosen;
    }

    LLSD save_makeover_preset(const LLSD& args)
    {
        load_studio();
        std::string name = args["name"].asString();
        LLInventoryObject::correctInventoryName(name);
        if (name.empty())
        {
            fail("Give the preset a name.");
        }
        const uuid_vec_t items = preset_items(args);
        LLInventoryModel::cat_array_t presets;
        FSMakeoverStudio::instance().getPresets(presets);
        LLUUID existing;
        for (const LLPointer<LLViewerInventoryCategory>& preset : presets)
        {
            if (preset->getName() == name)
            {
                existing = preset->getUUID();
            }
        }
        if (existing.notNull() && !args["replace"].asBoolean())
        {
            fail("There is a preset called " + name + " already. Choose another name, or give replace: true.");
        }
        AnswerPtr answer = std::make_shared<Answer>();
        FSMakeoverStudio::instance().savePreset(name, items, existing, [answer](const LLUUID& id) { answer->set(id); });
        const LLUUID id = waitFor(answer, SAVE_TIMEOUT, "Saving the preset").asUUID();
        if (id.isNull())
        {
            fail("Second Life would not create the preset.");
        }
        return llsd::map("folder_id", id, "name", name, "items", (S32)items.size());
    }

    LLSD set_makeover_role(const LLSD& args)
    {
        const FSMakeoverStudio::ERole role = role_from(args);
        const LLUUID id = args.has("folder_id") ? preset_from(args) : LLUUID::null;
        FSMakeoverStudio::instance().setRolePreset(role, id);
        return id.notNull() ? preset_to_sd(id) : LLSD();
    }

    // The studio only tells the user in chat why it can't change the outfit, so check first.
    void require_outfit_change()
    {
        if (!isAgentAvatarValid() || gAgentWearables.isCOFChangeInProgress() || LLAppearanceMgr::instance().isOutfitLocked())
        {
            fail("The outfit is still changing. Try again in a few seconds.");
        }
    }

    LLSD outfit_started()
    {
        return llsd::map("started", true, "note", "Clothes take a few seconds to load. Check with get_current_outfit. "
                         "reset_makeover puts back what was worn before.");
    }

    LLSD apply_makeover_preset(const LLSD& args)
    {
        if (args.has("role") == args.has("folder_id"))
        {
            fail("Give either folder_id or role.");
        }
        LLUUID id;
        if (args.has("folder_id"))
        {
            id = preset_from(args);
        }
        else
        {
            const FSMakeoverStudio::ERole role = role_from(args);
            load_studio();
            id = FSMakeoverStudio::instance().getRolePreset(role);
            if (id.isNull())
            {
                fail("No preset has this role. Use set_makeover_role.");
            }
        }
        require_outfit_change();
        FSMakeoverStudio::instance().applyPreset(id);
        return outfit_started();
    }

    LLSD reset_makeover(const LLSD&)
    {
        load_studio();
        if (!FSMakeoverStudio::instance().canReset())
        {
            fail("There is no earlier outfit to go back to.");
        }
        require_outfit_change();
        FSMakeoverStudio::instance().resetOutfit();
        return llsd::map("started", true, "note", "Clothes take a few seconds to load. Check with get_current_outfit.");
    }

    LLSD delete_makeover_preset(const LLSD& args)
    {
        FSMakeoverStudio::instance().deletePreset(preset_from(args));
        return llsd::map("note", "The preset is in the Trash. The items it links to are untouched.");
    }

    // ---- Quiet Mute ----

    LLSD list_quiet_mutes(const LLSD&)
    {
        const std::set<LLUUID> muted = FSAvatarMuteList::instance().getMuted();
        auto name_of = [](const LLUUID& id, std::string& name)
        {
            LLAvatarName found;
            const bool known = LLAvatarNameCache::get(id, &found); // asks for names that are not known yet
            name = known ? found.getCompleteName() : std::string();
            return known;
        };
        waitUntil(NAME_TIMEOUT, [&muted, &name_of]
        {
            bool all = true;
            for (const LLUUID& id : muted)
            {
                std::string name;
                all = name_of(id, name) && all;
            }
            return all;
        });
        LLSD list = LLSD::emptyArray();
        for (const LLUUID& id : muted)
        {
            std::string name;
            if (RlvActions::canShowName(RlvActions::SNC_DEFAULT, id))
            {
                name_of(id, name);
            }
            list.append(llsd::map("agent_id", id, "name", name));
        }
        return llsd::map("quiet_mutes", list);
    }

    LLSD set_quiet_mute(const LLSD& args)
    {
        const LLUUID id = args["agent_id"].asUUID();
        if (!FSAvatarMuteList::canMute(id))
        {
            fail("Give another avatar's UUID.");
        }
        FSAvatarMuteList::instance().setMuted(id, args["muted"].asBoolean());
        return llsd::map("agent_id", id, "muted", FSAvatarMuteList::instance().isMuted(id));
    }

    // ---- AI assistant ----

    LLSD get_ai_assistant(const LLSD&)
    {
        const std::string provider = FSAIAssistant::getProvider();
        return llsd::map("provider", provider, "model", FSAIAssistant::getModel(provider), "ready", FSAIAssistant::isConfigured(),
            "suggestions", FSAIAssistant::suggestionsEnabled(), "style", gSavedSettings.getString("FSAISuggestionStyle"),
            "uses_conversation", gSavedSettings.getBOOL("FSAIUseConversationContext"),
            "remembers_conversations", gSavedSettings.getBOOL("FSAIRememberConversations"));
    }

    void require_ai(bool suggestions)
    {
        if (!FSAIAssistant::isConfigured())
        {
            fail("The user has to set an API key and model in Preferences > Chat > AI Assistant first.");
        }
        if (suggestions && !FSAIAssistant::suggestionsEnabled())
        {
            fail("AI suggestions are turned off in Preferences > Chat > AI Assistant.");
        }
    }

    // The names the chat windows use for their conversations.
    std::string conversation(const LLSD& args, const std::string& neither)
    {
        if (args.has("agent_id") && args.has("group_id"))
        {
            fail("Give agent_id or group_id, not both.");
        }
        return args.has("agent_id") ? "im_" + args["agent_id"].asUUID().asString()
            : args.has("group_id") ? "group_" + args["group_id"].asUUID().asString() : neither;
    }

    LLSD ai_answer(const AnswerPtr& answer)
    {
        const LLSD result = waitFor(answer, AI_TIMEOUT, "The AI provider");
        if (result.has("failed"))
        {
            fail("The AI provider answered: " + result["failed"].asString());
        }
        return result;
    }

    FSAIAssistant::suggestions_cb_t on_suggestions(const AnswerPtr& answer)
    {
        return [answer](const std::vector<std::string>& suggestions)
        {
            LLSD list = LLSD::emptyArray();
            for (const std::string& suggestion : suggestions)
            {
                list.append(suggestion);
            }
            answer->set(llsd::map("suggestions", list));
        };
    }

    FSAIAssistant::error_cb_t on_error(const AnswerPtr& answer)
    {
        return [answer](const std::string& error) { answer->set(llsd::map("failed", error)); };
    }

    void require_text(const LLSD& args)
    {
        if (args["text"].asString().empty())
        {
            fail("Give some text.");
        }
    }

    LLSD suggest_rewrites(const LLSD& args)
    {
        require_text(args);
        require_ai(true);
        AnswerPtr answer = std::make_shared<Answer>();
        FSAIAssistant::instance().requestSuggestions(args["text"].asString(),
            args.has("style") ? args["style"].asString() : gSavedSettings.getString("FSAISuggestionStyle"),
            conversation(args, std::string()), on_suggestions(answer), on_error(answer));
        return ai_answer(answer);
    }

    LLSD suggest_replies(const LLSD& args)
    {
        require_ai(true);
        AnswerPtr answer = std::make_shared<Answer>();
        FSAIAssistant::instance().requestReplies(conversation(args, "nearby"), on_suggestions(answer), on_error(answer));
        return ai_answer(answer);
    }

    LLSD translate_text(const LLSD& args)
    {
        require_text(args);
        require_ai(false);
        const std::string language = args["language"].asString();
        // This goes into the prompt, so take nothing but a language code.
        if (language.size() != 2 || !LLStringOps::isAlpha(language[0]) || !LLStringOps::isAlpha(language[1]))
        {
            fail("language is a two-letter code, such as en or de.");
        }
        AnswerPtr answer = std::make_shared<Answer>();
        FSAIAssistant::instance().translate(args["text"].asString(), language,
            [answer](const std::string& text, const std::string& from) { answer->set(llsd::map("text", text, "from", from)); },
            [answer](S32, const std::string& error) { answer->set(llsd::map("failed", error)); });
        return ai_answer(answer);
    }

    // ---- UUID notecard and uploads into objects ----

    LLSD create_uuid_notecard(const LLSD& args)
    {
        const uuid_vec_t list = ids(args["item_ids"]);
        if (list.empty())
        {
            fail("Give at least one item or folder.");
        }
        for (const LLUUID& id : list)
        {
            if (!gInventory.getObject(id))
            {
                fail("There is no inventory item or folder " + id.asString() + ".");
            }
        }
        FSInventoryUUIDReport::create(list);
        return llsd::map("started", true, "note", "Firestorm saves a notecard called UUID Fetch Report in the Notecards folder, "
                         "and tells the user when it is done. It only lists full permission items.");
    }

    LLSD upload_files_to_object(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        std::vector<std::string> files;
        for (const LLSD& path : llsd::inArray(args["paths"]))
        {
            const std::string file = allowedPath(path.asString());
            if (!LLFile::isfile(file))
            {
                fail("There is no file " + file + ".");
            }
            if (!FSBulkUpload::isObjectUploadFile(file))
            {
                fail(file + " can't be uploaded into an object. Nothing was uploaded.");
            }
            files.push_back(file);
        }
        if (files.empty())
        {
            fail("Give at least one file.");
        }
        LLSD features;
        if (object->getRegion()->simulatorFeaturesReceived())
        {
            object->getRegion()->getSimulatorFeatures(features);
        }
        FSBulkUpload::uploadFilesToObject(object->getID(), files, features["LuaScriptsEnabled"].asBoolean(),
            [&args](S32 cost)
            {
                if (!args.has("cost") || cost > args["cost"].asInteger() || cost > gSavedSettings.getS32("FSMCPAskAbove")
                    || cost > gSavedSettings.getS32("FSMCPDailyLimit") - spentToday())
                {
                    return false; // Firestorm asks the user instead
                }
                spend(cost);
                return true;
            });
        return llsd::map("started", true, "files", (S32)files.size(), "note",
            "Scripts and notecards are free. For anything else Firestorm may show the user the price and ask first. Check with list_object_contents.");
    }
}

void FSMCPTools::registerFeatureTools(Registry& tools)
{
    tools["list_makeover_presets"] = list_makeover_presets;
    tools["get_makeover_preset"] = get_makeover_preset;
    tools["save_makeover_preset"] = save_makeover_preset;
    tools["set_makeover_role"] = set_makeover_role;
    tools["apply_makeover_preset"] = apply_makeover_preset;
    tools["reset_makeover"] = reset_makeover;
    tools["delete_makeover_preset"] = delete_makeover_preset;

    tools["list_quiet_mutes"] = list_quiet_mutes;
    tools["set_quiet_mute"] = set_quiet_mute;

    tools["get_ai_assistant"] = get_ai_assistant;
    tools["suggest_rewrites"] = suggest_rewrites;
    tools["suggest_replies"] = suggest_replies;
    tools["translate_text"] = translate_text;

    tools["create_uuid_notecard"] = create_uuid_notecard;
    tools["upload_files_to_object"] = upload_files_to_object;
}
