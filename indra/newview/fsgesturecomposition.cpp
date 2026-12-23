/**
 * @file fsgesturecomposition.cpp
 * @brief Writes what a gesture is made of into a "<gesture name> - composition file" notecard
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

#include "fsgesturecomposition.h"

#include "fsbulkupload.h"
#include "llagent.h"
#include "llanimationstates.h"
#include "llassetstorage.h"
#include "llcoros.h"
#include "lldatapacker.h"
#include "lldbstrings.h"
#include "lleventcoro.h"
#include "llfilesystem.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llkeyboard.h"
#include "llmultigesture.h"
#include "llnotificationsutil.h"
#include "llpermissions.h"
#include "llviewerinventory.h"

#include <memory>
#include <set>

namespace
{
    constexpr F32 FOLDER_TIMEOUT = 20.f;    // seconds to wait for folder contents to load
    constexpr F32 ASSET_TIMEOUT = 60.f;     // seconds to wait for a gesture to download
    constexpr F32 NOTECARD_TIMEOUT = 60.f;  // seconds to wait for a notecard to be saved
    constexpr F32 POLL_INTERVAL = 0.25f;

    const std::string NAME_SUFFIX = " - composition file";

    // Shared with callbacks, which may still arrive after the coroutine stopped waiting.
    struct GestureDownload
    {
        bool           done = false;
        bool           ok = false;
        LLMultiGesture gesture;
    };

    struct NotecardSave
    {
        bool done = false;
        bool ok = false;
    };

    template <typename Done>
    bool wait_until(F32 timeout, Done done)
    {
        for (F32 waited = 0.f; waited < timeout && !done(); waited += POLL_INTERVAL)
        {
            llcoro::suspendUntilTimeout(POLL_INTERVAL);
        }
        return done();
    }

    bool is_gesture(const LLViewerInventoryItem* item)
    {
        return item && !item->getIsLinkType() && item->getType() == LLAssetType::AT_GESTURE;
    }

    uuid_vec_t gestures_in_folder(const LLUUID& folder_id)
    {
        uuid_vec_t gestures;
        LLInventoryModel::cat_array_t* cats = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        gInventory.getDirectDescendentsOf(folder_id, cats, items);
        if (items)
        {
            for (const LLPointer<LLViewerInventoryItem>& item : *items)
            {
                if (is_gesture(item.get()))
                {
                    gestures.push_back(item->getUUID());
                }
            }
        }
        return gestures;
    }

    bool folder_loaded(const LLUUID& folder_id)
    {
        const LLViewerInventoryCategory* folder = gInventory.getCategory(folder_id);
        return !folder || folder->getVersion() != LLViewerInventoryCategory::VERSION_UNKNOWN;
    }

    bool is_builtin_animation(const LLUUID& anim_id)
    {
        for (S32 i = 0; i < gUserAnimStatesCount; ++i)
        {
            if (gUserAnimStates[i].mID == anim_id)
            {
                return true;
            }
        }
        return false;
    }

    std::string asset_text(const std::string& name, const LLUUID& asset_id, bool show_id)
    {
        if (asset_id.isNull())
        {
            return "None";
        }
        return name + " :: " + (show_id ? asset_id.asString() : std::string("(UUID hidden: gesture is not full permission)"));
    }

    std::string wait_text(const LLGestureStepWait* wait)
    {
        std::vector<std::string> parts;
        if (wait->mFlags & WAIT_FLAG_TIME)
        {
            parts.push_back(llformat("%.1f s", (F64)wait->mWaitSeconds));
        }
        if (wait->mFlags & WAIT_FLAG_ALL_ANIM)
        {
            parts.push_back("until animations are done");
        }
        if (wait->mFlags & WAIT_FLAG_KEY_RELEASE)
        {
            parts.push_back("until key is released");
        }
        std::string text;
        for (const std::string& part : parts)
        {
            text += (text.empty() ? "" : " + ") + part;
        }
        return text.empty() ? "0.0 s" : text;
    }

    std::string composition_text(const LLViewerInventoryItem* item, const LLMultiGesture& gesture)
    {
        // The same rule as for copying asset UUIDs: the agent must own the gesture with
        // copy, modify and transfer. The viewer's own animations are public.
        const LLPermissions& perm = item->getPermissions();
        const bool full_perm = perm.getOwner() == gAgentID
            && (perm.getMaskOwner() & PERM_ITEM_UNRESTRICTED) == PERM_ITEM_UNRESTRICTED;

        auto or_none = [](const std::string& value) { return value.empty() ? std::string("None") : value; };

        std::string shortcut = "None set";
        if (gesture.mKey != KEY_NONE && gesture.mKey != 0)
        {
            shortcut = LLKeyboard::stringFromAccelerator(gesture.mMask, gesture.mKey);
        }

        std::string steps;
        std::string animations;
        S32 number = 0;
        S32 starts = 0;
        S32 stops = 0;
        S32 sounds = 0;
        S32 chats = 0;
        S32 waits = 0;
        for (LLGestureStep* step : gesture.mSteps)
        {
            std::string line;
            switch (step->getType())
            {
                case STEP_ANIMATION:
                {
                    const LLGestureStepAnimation* anim = static_cast<const LLGestureStepAnimation*>(step);
                    const bool stop = (anim->mFlags & ANIM_FLAG_STOP) != 0;
                    const std::string asset = asset_text(anim->mAnimName, anim->mAnimAssetID,
                                                         full_perm || is_builtin_animation(anim->mAnimAssetID));
                    line = (stop ? "Stop Animation" + std::to_string(++stops)
                                 : "Start Animation" + std::to_string(++starts)) + " : " + asset;
                    animations += (stop ? "Stop : " : "Start : ") + asset + "\n";
                    break;
                }
                case STEP_SOUND:
                {
                    const LLGestureStepSound* sound = static_cast<const LLGestureStepSound*>(step);
                    line = "Sound play" + std::to_string(++sounds) + " : "
                        + asset_text(sound->mSoundName, sound->mSoundAssetID, full_perm);
                    break;
                }
                case STEP_CHAT:
                    line = "Chat #" + std::to_string(++chats) + " : "
                        + static_cast<const LLGestureStepChat*>(step)->mChatText;
                    break;
                case STEP_WAIT:
                    line = "Wait #" + std::to_string(++waits) + " :: "
                        + wait_text(static_cast<const LLGestureStepWait*>(step));
                    break;
                default:
                    line = "Unknown step";
                    break;
            }
            steps += std::to_string(++number) + ") " + line + "\n";
        }

        return "Gesture Name: " + item->getName() + "\n"
            "Gesture Description: " + or_none(item->getDescription()) + "\n"
            "Trigger: " + or_none(gesture.mTrigger) + "\n"
            "Replace with: " + or_none(gesture.mReplaceText) + "\n"
            "Shortcut Key: " + shortcut + "\n"
            "\n"
            "Total no. of steps: " + std::to_string(number) + "\n"
            "\n"
            "Steps:\n" + (steps.empty() ? "None\n" : steps) +
            "\n"
            "Animation to play (Start / Stop):\n" + (animations.empty() ? "None\n" : animations);
    }

    std::shared_ptr<GestureDownload> download_gesture(const LLUUID& asset_id)
    {
        auto download = std::make_shared<GestureDownload>();
        if (asset_id.isNull() || !gAssetStorage)
        {
            return download;
        }
        // Asset storage drops a request that looks the same as a pending one, so pass
        // a pointer that is unique to this request. It is never dereferenced.
        gAssetStorage->getAssetData(asset_id, LLAssetType::AT_GESTURE,
            [download](const LLUUID& id, LLAssetType::EType type, void*, S32 status, LLExtStat)
            {
                if (status == 0)
                {
                    LLFileSystem file(id, type, LLFileSystem::READ);
                    const S32 size = file.getSize();
                    if (size > 0)
                    {
                        std::vector<char> buffer(size + 1);
                        file.read((U8*)&buffer[0], size);
                        buffer[size] = '\0';
                        LLDataPackerAsciiBuffer dp(&buffer[0], size + 1);
                        download->ok = download->gesture.deserialize(dp);
                    }
                }
                download->done = true;
            },
            download.get(), true);
        wait_until(ASSET_TIMEOUT, [download]() { return download->done; });
        return download;
    }

    bool export_gesture(const LLUUID& item_id)
    {
        const LLViewerInventoryItem* item = gInventory.getItem(item_id);
        if (!item)
        {
            return false;
        }
        std::shared_ptr<GestureDownload> download = download_gesture(item->getAssetUUID());

        // The item may have been deleted or updated during the download.
        item = gInventory.getItem(item_id);
        if (!item || !download->done || !download->ok)
        {
            LL_WARNS("FSGestureComposition") << "Could not load gesture " << item_id << LL_ENDL;
            return false;
        }

        const std::string name =
            utf8str_truncate(item->getName(), DB_INV_ITEM_NAME_STR_LEN - (S32)NAME_SUFFIX.size()) + NAME_SUFFIX;
        auto save = std::make_shared<NotecardSave>();
        FSBulkUpload::createNotecardFromText(name, composition_text(item, download->gesture), item->getParentUUID(),
            [save](const LLUUID& notecard_id)
            {
                save->ok = notecard_id.notNull();
                save->done = true;
            });
        return wait_until(NOTECARD_TIMEOUT, [save]() { return save->done; }) && save->ok;
    }

    void composition_coro(uuid_vec_t ids)
    {
        uuid_vec_t folders;
        for (const LLUUID& id : ids)
        {
            if (gInventory.getCategory(id))
            {
                folders.push_back(id);
                if (!folder_loaded(id))
                {
                    LLInventoryModelBackgroundFetch::instance().start(id, false);
                }
            }
        }
        wait_until(FOLDER_TIMEOUT, [&folders]()
            {
                for (const LLUUID& id : folders)
                {
                    if (!folder_loaded(id))
                    {
                        return false;
                    }
                }
                return true;
            });

        uuid_vec_t gestures;
        std::set<LLUUID> seen;
        auto add_gesture = [&gestures, &seen](const LLUUID& id)
        {
            if (seen.insert(id).second)
            {
                gestures.push_back(id);
            }
        };
        for (const LLUUID& id : ids)
        {
            if (gInventory.getCategory(id))
            {
                for (const LLUUID& gesture_id : gestures_in_folder(id))
                {
                    add_gesture(gesture_id);
                }
            }
            else
            {
                // A link stands for the gesture it points to.
                const LLUUID& item_id = gInventory.getLinkedItemID(id);
                if (is_gesture(gInventory.getItem(item_id)))
                {
                    add_gesture(item_id);
                }
            }
        }

        if (gestures.empty())
        {
            LLNotificationsUtil::add("FSGestureCompositionNothing");
            return;
        }

        S32 created = 0;
        std::string failed;
        for (const LLUUID& gesture_id : gestures)
        {
            const LLViewerInventoryItem* item = gInventory.getItem(gesture_id);
            const std::string name = item ? item->getName() : gesture_id.asString();
            if (export_gesture(gesture_id))
            {
                ++created;
            }
            else
            {
                failed += "\n" + name;
            }
        }

        LLSD args;
        args["COUNT"] = created;
        args["TOTAL"] = (S32)gestures.size();
        args["FAILED"] = failed;
        LLNotificationsUtil::add(failed.empty() ? "FSGestureCompositionCreated" : "FSGestureCompositionFailed", args);
    }
}

void FSGestureComposition::create(const uuid_vec_t& ids)
{
    if (!ids.empty())
    {
        LLCoros::instance().launch("FSGestureComposition", [ids]() { composition_coro(ids); });
    }
}

bool FSGestureComposition::folderHasGestures(const LLUUID& folder_id)
{
    return !gestures_in_folder(folder_id).empty();
}
