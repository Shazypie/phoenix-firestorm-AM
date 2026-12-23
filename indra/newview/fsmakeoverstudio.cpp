/**
 * @file fsmakeoverstudio.cpp
 * @brief Make Over Studio: body look presets that replace the current outfit,
 *        with MY BODY / OUTFIT BASE quick swaps and a Reset to the look worn before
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

#include "fsmakeoverstudio.h"

#include "fscommon.h"
#include "fslslbridge.h"
#include "llagentwearables.h"
#include "llappearancemgr.h"
#include "llbutton.h"
#include "llcheckboxctrl.h"
#include "llinventoryfunctions.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llinventoryobserver.h"
#include "lllineeditor.h"
#include "llnotificationsutil.h"
#include "llscrolllistctrl.h"
#include "llscrolllistitem.h"
#include "lltextbox.h"
#include "lltrans.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llvoavatarself.h"
#include "llwearabletype.h"

#include <algorithm>
#include <set>

static LLPanelInjector<FSPanelMakeoverStudio> t_makeover_studio("fs_makeover_studio");

namespace
{
    // Folder names are stored in the inventory, so they are not translated.
    const std::string ROOT_FOLDER_NAME = ROOT_MAKEOVER_FOLDER;
    const std::string SNAPSHOT_FOLDER_NAME = "~ Outfit before last swap";

    const char* const SETTING_ROOT = "FSMakeoverStudioFolder";
    const char* const SETTING_SNAPSHOT = "FSMakeoverSnapshotFolder";
    const char* const SETTING_SNAPSHOT_OUTFIT = "FSMakeoverSnapshotOutfit";
    const char* const SETTING_ROLE[FSMakeoverStudio::ROLE_COUNT] = { "FSMakeoverMyBodyPreset", "FSMakeoverOutfitBasePreset" };
    const char* const ROLE_NAME_KEY[FSMakeoverStudio::ROLE_COUNT] = { "FSMakeoverRoleMyBody", "FSMakeoverRoleOutfitBase" };

    LLUUID read_uuid_setting(const char* name)
    {
        if (!gSavedPerAccountSettings.controlExists(name))
        {
            return LLUUID::null;
        }
        return LLUUID(gSavedPerAccountSettings.getString(name));
    }

    void write_uuid_setting(const char* name, const LLUUID& id)
    {
        if (gSavedPerAccountSettings.controlExists(name))
        {
            gSavedPerAccountSettings.setString(name, id.notNull() ? id.asString() : std::string());
        }
    }

    bool is_in_trash(const LLUUID& id)
    {
        const LLUUID trash_id = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
        return trash_id.notNull() && gInventory.isObjectDescendentOf(id, trash_id);
    }

    // A live (not trashed) folder directly inside parent_id.
    bool is_live_child(const LLUUID& cat_id, const LLUUID& parent_id)
    {
        const LLViewerInventoryCategory* cat = cat_id.notNull() ? gInventory.getCategory(cat_id) : nullptr;
        return cat && cat->getParentUUID() == parent_id && !is_in_trash(cat_id);
    }

    LLUUID find_child_by_name(const LLUUID& parent_id, const std::string& name)
    {
        LLInventoryModel::cat_array_t* cats = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        gInventory.getDirectDescendentsOf(parent_id, cats, items);
        if (cats)
        {
            for (const LLPointer<LLViewerInventoryCategory>& cat : *cats)
            {
                if (cat && cat->getName() == name && cat->getPreferredType() == LLFolderType::FT_NONE)
                {
                    return cat->getUUID();
                }
            }
        }
        return LLUUID::null;
    }

    // What a preset can hold: anything that can be worn, plus gestures.
    bool is_wearable_kind(LLAssetType::EType type)
    {
        return type == LLAssetType::AT_BODYPART || type == LLAssetType::AT_CLOTHING
            || type == LLAssetType::AT_OBJECT || type == LLAssetType::AT_GESTURE;
    }

    S32 kind_order(LLAssetType::EType type)
    {
        switch (type)
        {
            case LLAssetType::AT_BODYPART: return 0;
            case LLAssetType::AT_CLOTHING: return 1;
            case LLAssetType::AT_OBJECT:   return 2;
            case LLAssetType::AT_GESTURE:  return 3;
            default:                       return 4;
        }
    }

    void sort_items(LLInventoryModel::item_array_t& items)
    {
        std::stable_sort(items.begin(), items.end(),
            [](const LLPointer<LLViewerInventoryItem>& a, const LLPointer<LLViewerInventoryItem>& b)
            {
                const S32 ka = kind_order(a->getType());
                const S32 kb = kind_order(b->getType());
                if (ka != kb)
                {
                    return ka < kb;
                }
                return LLStringUtil::compareDict(a->getName(), b->getName()) < 0;
            });
    }

    // Resolve the links in a folder to the items they point at, skipping folder links,
    // broken links and the LSL bridge.
    void collect_linked_items(const LLUUID& cat_id, LLInventoryModel::item_array_t& out)
    {
        LLInventoryModel::cat_array_t* cats = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        gInventory.getDirectDescendentsOf(cat_id, cats, items);
        if (!items)
        {
            return;
        }
        std::set<LLUUID> seen;
        const std::string bridge_name = FSLSLBridge::instance().currentFullName();
        for (const LLPointer<LLViewerInventoryItem>& item : *items)
        {
            if (!item || item->getActualType() == LLAssetType::AT_LINK_FOLDER)
            {
                continue;
            }
            LLViewerInventoryItem* target = item->getIsLinkType() ? item->getLinkedItem() : item.get();
            if (!target || !is_wearable_kind(target->getType()) || target->getName() == bridge_name)
            {
                continue;
            }
            if (seen.insert(target->getUUID()).second)
            {
                out.push_back(target);
            }
        }
    }

    std::set<LLUUID> ids_without_body_parts(const LLInventoryModel::item_array_t& items)
    {
        std::set<LLUUID> ids;
        for (const LLPointer<LLViewerInventoryItem>& item : items)
        {
            if (item->getType() != LLAssetType::AT_BODYPART)
            {
                ids.insert(item->getUUID());
            }
        }
        return ids;
    }

    void tell(const std::string& key, const LLStringUtil::format_map_t& args = LLStringUtil::format_map_t())
    {
        FSCommon::report_to_nearby_chat(LLTrans::getString(key, args));
    }
}

// --------------------------------------------------------------------------
// FSMakeoverStudio
// --------------------------------------------------------------------------

FSMakeoverStudio::FSMakeoverStudio()
{
}

// static
bool FSMakeoverStudio::roleFromString(const std::string& name, ERole& role)
{
    if (name == "my_body")
    {
        role = ROLE_MY_BODY;
        return true;
    }
    if (name == "outfit_base")
    {
        role = ROLE_OUTFIT_BASE;
        return true;
    }
    return false;
}

LLUUID FSMakeoverStudio::findRootFolder() const
{
    const LLUUID inv_root = gInventory.getRootFolderID();
    if (inv_root.isNull())
    {
        return LLUUID::null;
    }
    LLUUID root_id = read_uuid_setting(SETTING_ROOT);
    if (is_live_child(root_id, inv_root))
    {
        return root_id;
    }
    root_id = find_child_by_name(inv_root, ROOT_FOLDER_NAME);
    if (root_id.notNull())
    {
        write_uuid_setting(SETTING_ROOT, root_id);
    }
    return root_id;
}

void FSMakeoverStudio::ensureRootFolder(std::function<void(const LLUUID&)> callback)
{
    const LLUUID root_id = findRootFolder();
    if (root_id.notNull())
    {
        callback(root_id);
        return;
    }

    mRootWaiters.push_back(callback);
    if (mCreatingRoot)
    {
        return;
    }
    mCreatingRoot = true;
    gInventory.createNewCategory(gInventory.getRootFolderID(), LLFolderType::FT_NONE, ROOT_FOLDER_NAME,
        [](const LLUUID& new_id)
        {
            FSMakeoverStudio& self = FSMakeoverStudio::instance();
            self.mCreatingRoot = false;
            if (new_id.notNull())
            {
                write_uuid_setting(SETTING_ROOT, new_id);
            }
            else
            {
                tell("FSMakeoverFolderFailed");
            }
            std::vector<std::function<void(const LLUUID&)>> waiters;
            waiters.swap(self.mRootWaiters);
            for (const auto& waiter : waiters)
            {
                waiter(new_id);
            }
            self.notifyChanged();
        });
}

LLUUID FSMakeoverStudio::findSnapshotFolder() const
{
    const LLUUID root_id = findRootFolder();
    if (root_id.isNull())
    {
        return LLUUID::null;
    }
    LLUUID snap_id = read_uuid_setting(SETTING_SNAPSHOT);
    if (is_live_child(snap_id, root_id))
    {
        return snap_id;
    }
    snap_id = find_child_by_name(root_id, SNAPSHOT_FOLDER_NAME);
    if (snap_id.notNull())
    {
        write_uuid_setting(SETTING_SNAPSHOT, snap_id);
    }
    return snap_id;
}

void FSMakeoverStudio::ensureSnapshotFolder(const LLUUID& root_id, std::function<void(const LLUUID&)> callback)
{
    const LLUUID snap_id = findSnapshotFolder();
    if (snap_id.notNull())
    {
        callback(snap_id);
        return;
    }
    gInventory.createNewCategory(root_id, LLFolderType::FT_NONE, SNAPSHOT_FOLDER_NAME,
        [callback](const LLUUID& new_id)
        {
            if (new_id.notNull())
            {
                write_uuid_setting(SETTING_SNAPSHOT, new_id);
            }
            callback(new_id);
        });
}

void FSMakeoverStudio::getPresets(LLInventoryModel::cat_array_t& presets) const
{
    presets.clear();
    const LLUUID root_id = findRootFolder();
    if (root_id.isNull())
    {
        return;
    }
    const LLUUID snap_id = findSnapshotFolder();
    LLInventoryModel::cat_array_t* cats = nullptr;
    LLInventoryModel::item_array_t* items = nullptr;
    gInventory.getDirectDescendentsOf(root_id, cats, items);
    if (!cats)
    {
        return;
    }
    for (const LLPointer<LLViewerInventoryCategory>& cat : *cats)
    {
        if (cat && cat->getUUID() != snap_id)
        {
            presets.push_back(cat);
        }
    }
    std::sort(presets.begin(), presets.end(),
        [](const LLPointer<LLViewerInventoryCategory>& a, const LLPointer<LLViewerInventoryCategory>& b)
        {
            return LLStringUtil::compareDict(a->getName(), b->getName()) < 0;
        });
}

bool FSMakeoverStudio::isPreset(const LLUUID& cat_id) const
{
    const LLUUID root_id = findRootFolder();
    return root_id.notNull() && cat_id != findSnapshotFolder() && is_live_child(cat_id, root_id);
}

LLUUID FSMakeoverStudio::getRolePreset(ERole role) const
{
    if (role < 0 || role >= ROLE_COUNT)
    {
        return LLUUID::null;
    }
    const LLUUID id = read_uuid_setting(SETTING_ROLE[role]);
    return isPreset(id) ? id : LLUUID::null;
}

void FSMakeoverStudio::setRolePreset(ERole role, const LLUUID& cat_id)
{
    if (role < 0 || role >= ROLE_COUNT)
    {
        return;
    }
    // One role per preset: giving this preset a role takes it off the other one.
    if (cat_id.notNull())
    {
        for (S32 other = 0; other < ROLE_COUNT; ++other)
        {
            if (other != role && read_uuid_setting(SETTING_ROLE[other]) == cat_id)
            {
                write_uuid_setting(SETTING_ROLE[other], LLUUID::null);
            }
        }
    }
    write_uuid_setting(SETTING_ROLE[role], cat_id);
    notifyChanged();
}

void FSMakeoverStudio::getPresetItems(const LLUUID& cat_id, LLInventoryModel::item_array_t& items) const
{
    items.clear();
    collect_linked_items(cat_id, items);
    sort_items(items);
}

// static
void FSMakeoverStudio::getWornItems(LLInventoryModel::item_array_t& items)
{
    items.clear();
    collect_linked_items(LLAppearanceMgr::instance().getCOF(), items);
    sort_items(items);
}

void FSMakeoverStudio::savePreset(const std::string& name, const uuid_vec_t& item_ids, const LLUUID& replace_id,
                                  std::function<void(const LLUUID&)> callback)
{
    ensureRootFolder([name, item_ids, replace_id, callback](const LLUUID& root_id)
        {
            if (root_id.isNull())
            {
                callback(LLUUID::null);
                return;
            }
            gInventory.createNewCategory(root_id, LLFolderType::FT_NONE, name,
                [item_ids, replace_id, callback](const LLUUID& new_id)
                {
                    if (new_id.isNull())
                    {
                        callback(LLUUID::null);
                        return;
                    }
                    LLInventoryObject::const_object_list_t links;
                    for (const LLUUID& id : item_ids)
                    {
                        const LLViewerInventoryItem* item = gInventory.getItem(id);
                        if (item)
                        {
                            links.push_back(LLConstPointer<LLInventoryObject>(item));
                        }
                    }
                    // Runs once every link has been made.
                    LLPointer<LLInventoryCallback> done = new LLBoostFuncInventoryCallback(no_op_inventory_func,
                        [new_id, replace_id, callback]()
                        {
                            FSMakeoverStudio& self = FSMakeoverStudio::instance();
                            if (replace_id.notNull())
                            {
                                // The new preset takes over the old one's role, then the old one goes to the Trash.
                                for (S32 role = 0; role < ROLE_COUNT; ++role)
                                {
                                    if (read_uuid_setting(SETTING_ROLE[role]) == replace_id)
                                    {
                                        write_uuid_setting(SETTING_ROLE[role], new_id);
                                    }
                                }
                                if (self.mLastAppliedPreset == replace_id)
                                {
                                    self.mLastAppliedPreset = new_id;
                                }
                                gInventory.removeCategory(replace_id);
                            }
                            self.notifyChanged();
                            callback(new_id);
                        });
                    if (links.empty())
                    {
                        return; // "done" runs as the last reference goes
                    }
                    link_inventory_array(new_id, links, done);
                });
        });
}

void FSMakeoverStudio::deletePreset(const LLUUID& cat_id)
{
    if (!isPreset(cat_id))
    {
        return;
    }
    for (S32 role = 0; role < ROLE_COUNT; ++role)
    {
        if (read_uuid_setting(SETTING_ROLE[role]) == cat_id)
        {
            write_uuid_setting(SETTING_ROLE[role], LLUUID::null);
        }
    }
    if (mLastAppliedPreset == cat_id)
    {
        mLastAppliedPreset.setNull();
    }
    gInventory.removeCategory(cat_id); // to the Trash: it only holds links
    notifyChanged();
}

bool FSMakeoverStudio::canChangeOutfit() const
{
    return isAgentAvatarValid()
        && !gAgentWearables.isCOFChangeInProgress()
        && !LLAppearanceMgr::instance().isOutfitLocked();
}

void FSMakeoverStudio::wearFolder(const LLUUID& cat_id)
{
    LLViewerInventoryCategory* cat = gInventory.getCategory(cat_id);
    if (cat)
    {
        // Not a copy and not appended: the folder's contents replace the current outfit.
        // Missing body parts are kept from the current look by the outfit code.
        LLAppearanceMgr::instance().wearInventoryCategory(cat, false, false);
    }
}

bool FSMakeoverStudio::isWearingOnly(const LLUUID& preset_id) const
{
    if (!isPreset(preset_id))
    {
        return false;
    }
    LLInventoryModel::item_array_t preset_items;
    LLInventoryModel::item_array_t worn_items;
    collect_linked_items(preset_id, preset_items);
    getWornItems(worn_items);
    return ids_without_body_parts(preset_items) == ids_without_body_parts(worn_items);
}

void FSMakeoverStudio::applyPreset(const LLUUID& cat_id)
{
    if (!isPreset(cat_id))
    {
        tell("FSMakeoverPresetMissing");
        return;
    }
    if (!canChangeOutfit())
    {
        tell("FSMakeoverBusy");
        return;
    }

    LLStringUtil::format_map_t args;
    args["[NAME]"] = gInventory.getCategory(cat_id)->getName();

    // Swapping straight from one preset to another keeps the look saved before the
    // first swap, so Reset still goes back to what was worn before the studio.
    if (mLastAppliedPreset.notNull() && isWearingOnly(mLastAppliedPreset))
    {
        mLastAppliedPreset = cat_id;
        wearFolder(cat_id);
        tell("FSMakeoverApplying", args);
        notifyChanged();
        return;
    }

    // A saved outfit worn unchanged is remembered by its folder, so Reset brings back
    // its name as well; anything else is remembered as links in the snapshot folder.
    LLAppearanceMgr& mgr = LLAppearanceMgr::instance();
    const LLUUID base_outfit = mgr.isOutfitDirty() ? LLUUID::null : mgr.getBaseOutfitUUID();
    mLastAppliedPreset = cat_id;
    tell("FSMakeoverApplying", args);

    ensureRootFolder([this, cat_id, base_outfit](const LLUUID& root_id)
        {
            if (root_id.isNull())
            {
                wearFolder(cat_id);
                return;
            }
            ensureSnapshotFolder(root_id, [this, cat_id, base_outfit](const LLUUID& snap_id)
                {
                    if (snap_id.isNull())
                    {
                        wearFolder(cat_id);
                        return;
                    }
                    write_uuid_setting(SETTING_SNAPSHOT_OUTFIT, base_outfit);
                    LLPointer<LLInventoryCallback> then_wear = new LLBoostFuncInventoryCallback(no_op_inventory_func,
                        [this, cat_id]()
                        {
                            wearFolder(cat_id);
                            notifyChanged();
                        });
                    LLAppearanceMgr::instance().slamCategoryLinks(LLAppearanceMgr::instance().getCOF(), snap_id, false, then_wear);
                });
        });
}

void FSMakeoverStudio::applyRole(ERole role)
{
    const LLUUID preset_id = getRolePreset(role);
    if (preset_id.isNull())
    {
        LLStringUtil::format_map_t args;
        args["[ROLE]"] = LLTrans::getString(ROLE_NAME_KEY[role]);
        tell("FSMakeoverNoRole", args);
        return;
    }
    applyPreset(preset_id);
}

bool FSMakeoverStudio::canReset() const
{
    const LLUUID outfit_id = read_uuid_setting(SETTING_SNAPSHOT_OUTFIT);
    if (outfit_id.notNull() && gInventory.getCategory(outfit_id) && !is_in_trash(outfit_id))
    {
        return true;
    }
    const LLUUID snap_id = findSnapshotFolder();
    if (snap_id.isNull())
    {
        return false;
    }
    LLInventoryModel::cat_array_t* cats = nullptr;
    LLInventoryModel::item_array_t* items = nullptr;
    gInventory.getDirectDescendentsOf(snap_id, cats, items);
    return items && !items->empty();
}

void FSMakeoverStudio::resetOutfit()
{
    if (!canReset())
    {
        tell("FSMakeoverNothingToReset");
        return;
    }
    if (!canChangeOutfit())
    {
        tell("FSMakeoverBusy");
        return;
    }

    mLastAppliedPreset.setNull();
    tell("FSMakeoverResetting");

    const LLUUID outfit_id = read_uuid_setting(SETTING_SNAPSHOT_OUTFIT);
    if (outfit_id.notNull() && gInventory.getCategory(outfit_id) && !is_in_trash(outfit_id))
    {
        wearFolder(outfit_id);
    }
    else
    {
        wearFolder(findSnapshotFolder());
    }
    notifyChanged();
}

// --------------------------------------------------------------------------
// FSPanelMakeoverStudio
// --------------------------------------------------------------------------

namespace
{
    // Marks the preset list for a rebuild when anything in the inventory changes;
    // the panel rebuilds it the next time it is drawn.
    class FSMakeoverInventoryObserver : public LLInventoryObserver
    {
    public:
        explicit FSMakeoverInventoryObserver(FSPanelMakeoverStudio* panel) : mPanel(panel) {}
        void changed(U32 mask) override
        {
            if (mask & (ADD | REMOVE | STRUCTURE | LABEL))
            {
                mPanel->setPresetsDirty();
            }
        }
    private:
        FSPanelMakeoverStudio* mPanel;
    };
}

FSPanelMakeoverStudio::FSPanelMakeoverStudio()
    : LLPanelAppearanceTab()
{
}

FSPanelMakeoverStudio::~FSPanelMakeoverStudio()
{
    mChangedConnection.disconnect();
    if (mInventoryObserver)
    {
        if (gInventory.containsObserver(mInventoryObserver))
        {
            gInventory.removeObserver(mInventoryObserver);
        }
        delete mInventoryObserver;
    }
}

bool FSPanelMakeoverStudio::postBuild()
{
    mPresetList = getChild<LLScrollListCtrl>("preset_list");
    mPresetList->setCommitCallback([this](LLUICtrl*, const LLSD&) { onPresetSelected(); });
    mPresetList->setDoubleClickCallback([this]() { onReplaceOutfit(); });

    mMyBodyCheck = getChild<LLCheckBoxCtrl>("my_body_check");
    mMyBodyCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { onRoleCheck(FSMakeoverStudio::ROLE_MY_BODY); });
    mOutfitBaseCheck = getChild<LLCheckBoxCtrl>("outfit_base_check");
    mOutfitBaseCheck->setCommitCallback([this](LLUICtrl*, const LLSD&) { onRoleCheck(FSMakeoverStudio::ROLE_OUTFIT_BASE); });

    getChild<LLButton>("replace_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onReplaceOutfit(); });
    getChild<LLButton>("edit_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onEditPreset(); });
    getChild<LLButton>("delete_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onDeletePreset(); });

    mComposerList = getChild<LLScrollListCtrl>("composer_list");
    mComposerList->setCommitCallback([this](LLUICtrl*, const LLSD&) { updateButtons(); });
    getChild<LLButton>("add_worn_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onAddWorn(); });
    getChild<LLButton>("remove_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onRemoveComposer(); });
    getChild<LLButton>("clear_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onClearComposer(); });

    mPresetName = getChild<LLLineEditor>("preset_name");
    mPresetName->setKeystrokeCallback([this](LLLineEditor*, void*) { updateButtons(); }, nullptr);
    getChild<LLButton>("save_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { onSavePreset(); });

    mStatus = getChild<LLTextBox>("status_text");

    mChangedConnection = FSMakeoverStudio::instance().setChangedCallback([this]() { mPresetsDirty = true; });
    mInventoryObserver = new FSMakeoverInventoryObserver(this);
    gInventory.addObserver(mInventoryObserver);

    updateButtons();
    return true;
}

void FSPanelMakeoverStudio::onOpen(const LLSD& key)
{
    const LLUUID root_id = FSMakeoverStudio::instance().findRootFolder();
    if (root_id.notNull())
    {
        LLInventoryModelBackgroundFetch::instance().start(root_id);
    }
    mPresetsDirty = true;
}

void FSPanelMakeoverStudio::draw()
{
    if (mPresetsDirty && isInVisibleChain())
    {
        refreshPresets();
    }
    LLPanelAppearanceTab::draw();
}

void FSPanelMakeoverStudio::onFilterSubStringChanged(const std::string& new_string, const std::string& old_string)
{
    mPresetsDirty = true;
}

void FSPanelMakeoverStudio::refreshPresets()
{
    mPresetsDirty = false;

    FSMakeoverStudio& studio = FSMakeoverStudio::instance();
    const LLUUID selected = getSelectedPreset();
    const LLUUID my_body = studio.getRolePreset(FSMakeoverStudio::ROLE_MY_BODY);
    const LLUUID outfit_base = studio.getRolePreset(FSMakeoverStudio::ROLE_OUTFIT_BASE);

    std::string filter = getFilterSubString();
    LLStringUtil::toLower(filter);

    LLInventoryModel::cat_array_t presets;
    studio.getPresets(presets);

    const S32 scroll = mPresetList->getScrollPos();
    mPresetList->deleteAllItems();
    for (const LLPointer<LLViewerInventoryCategory>& cat : presets)
    {
        std::string lower = cat->getName();
        LLStringUtil::toLower(lower);
        if (!filter.empty() && lower.find(filter) == std::string::npos)
        {
            continue;
        }

        LLInventoryModel::item_array_t items;
        studio.getPresetItems(cat->getUUID(), items);

        std::string role;
        if (cat->getUUID() == my_body)
        {
            role = getString("role_my_body");
        }
        else if (cat->getUUID() == outfit_base)
        {
            role = getString("role_outfit_base");
        }

        LLSD row;
        row["value"] = cat->getUUID();
        row["columns"][0]["column"] = "name";
        row["columns"][0]["value"] = cat->getName();
        row["columns"][1]["column"] = "role";
        row["columns"][1]["value"] = role;
        row["columns"][2]["column"] = "count";
        row["columns"][2]["value"] = llformat("%d", (S32)items.size());
        mPresetList->addElement(row);
    }
    mPresetList->setScrollPos(scroll);
    if (selected.notNull())
    {
        mPresetList->selectByID(selected);
    }

    if (presets.empty())
    {
        mPresetList->setCommentText(getString("no_presets"));
    }
    onPresetSelected();
}

LLUUID FSPanelMakeoverStudio::getSelectedPreset() const
{
    LLScrollListItem* item = mPresetList ? mPresetList->getFirstSelected() : nullptr;
    return item ? item->getUUID() : LLUUID::null;
}

LLUUID FSPanelMakeoverStudio::findPresetByName(const std::string& name) const
{
    LLInventoryModel::cat_array_t presets;
    FSMakeoverStudio::instance().getPresets(presets);
    for (const LLPointer<LLViewerInventoryCategory>& cat : presets)
    {
        if (cat->getName() == name)
        {
            return cat->getUUID();
        }
    }
    return LLUUID::null;
}

void FSPanelMakeoverStudio::onPresetSelected()
{
    FSMakeoverStudio& studio = FSMakeoverStudio::instance();
    const LLUUID selected = getSelectedPreset();
    mMyBodyCheck->setValue(selected.notNull() && studio.getRolePreset(FSMakeoverStudio::ROLE_MY_BODY) == selected);
    mOutfitBaseCheck->setValue(selected.notNull() && studio.getRolePreset(FSMakeoverStudio::ROLE_OUTFIT_BASE) == selected);
    updateButtons();
}

void FSPanelMakeoverStudio::onRoleCheck(FSMakeoverStudio::ERole role)
{
    const LLUUID selected = getSelectedPreset();
    if (selected.isNull())
    {
        return;
    }
    FSMakeoverStudio& studio = FSMakeoverStudio::instance();
    LLCheckBoxCtrl* check = (role == FSMakeoverStudio::ROLE_MY_BODY) ? mMyBodyCheck : mOutfitBaseCheck;
    if (check->getValue().asBoolean())
    {
        studio.setRolePreset(role, selected);   // also takes it off any other preset, and this preset off the other role
    }
    else if (studio.getRolePreset(role) == selected)
    {
        studio.setRolePreset(role, LLUUID::null);
    }
    refreshPresets();
}

void FSPanelMakeoverStudio::onReplaceOutfit()
{
    const LLUUID selected = getSelectedPreset();
    if (selected.notNull())
    {
        FSMakeoverStudio::instance().applyPreset(selected);
    }
}

void FSPanelMakeoverStudio::onEditPreset()
{
    const LLUUID selected = getSelectedPreset();
    const LLViewerInventoryCategory* cat = selected.notNull() ? gInventory.getCategory(selected) : nullptr;
    if (!cat)
    {
        return;
    }
    LLInventoryModelBackgroundFetch::instance().start(selected);

    mComposerList->deleteAllItems();
    LLInventoryModel::item_array_t items;
    FSMakeoverStudio::instance().getPresetItems(selected, items);
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        addComposerItem(item, true);
    }
    mEditingPreset = selected;
    mPresetName->setText(cat->getName());

    LLStringUtil::format_map_t args;
    args["[NAME]"] = cat->getName();
    mStatus->setText(getString("status_editing", args));
    updateButtons();
}

void FSPanelMakeoverStudio::onDeletePreset()
{
    const LLUUID selected = getSelectedPreset();
    const LLViewerInventoryCategory* cat = selected.notNull() ? gInventory.getCategory(selected) : nullptr;
    if (!cat)
    {
        return;
    }
    LLStringUtil::format_map_t args;
    args["[NAME]"] = cat->getName();
    LLSD notif_args;
    notif_args["MESSAGE"] = getString("confirm_delete", args);
    LLNotificationsUtil::add("GenericAlertYesCancel", notif_args, LLSD(),
        [selected](const LLSD& notification, const LLSD& response)
        {
            if (LLNotificationsUtil::getSelectedOption(notification, response) == 0)
            {
                FSMakeoverStudio::instance().deletePreset(selected);
            }
        });
}

void FSPanelMakeoverStudio::addComposerItem(const LLViewerInventoryItem* item, bool included)
{
    if (!item || !is_wearable_kind(item->getType()))
    {
        return;
    }
    for (LLScrollListItem* row : mComposerList->getAllData())
    {
        if (row->getUUID() == item->getUUID())
        {
            return; // already listed
        }
    }

    std::string kind;
    switch (item->getType())
    {
        case LLAssetType::AT_BODYPART:
        case LLAssetType::AT_CLOTHING:
            kind = LLWearableType::getInstance()->getTypeLabel(item->getWearableType());
            break;
        case LLAssetType::AT_OBJECT:
        {
            std::string point;
            if (isAgentAvatarValid() && gAgentAvatarp->getAttachedPointName(item->getUUID(), point))
            {
                LLStringUtil::format_map_t args;
                args["[POINT]"] = point;
                kind = getString("kind_attachment_on", args);
            }
            else
            {
                kind = getString("kind_attachment");
            }
            break;
        }
        case LLAssetType::AT_GESTURE:
            kind = getString("kind_gesture");
            break;
        default:
            break;
    }

    LLSD row;
    row["value"] = item->getUUID();
    row["columns"][0]["column"] = "include";
    row["columns"][0]["type"] = "checkbox";
    row["columns"][0]["value"] = included;
    row["columns"][1]["column"] = "name";
    row["columns"][1]["value"] = item->getName();
    row["columns"][2]["column"] = "kind";
    row["columns"][2]["value"] = kind;
    mComposerList->addElement(row);
}

void FSPanelMakeoverStudio::addComposerFolder(const LLUUID& cat_id)
{
    LLInventoryModelBackgroundFetch::instance().start(cat_id);
    LLInventoryModel::cat_array_t cats;
    LLInventoryModel::item_array_t items;
    gInventory.collectDescendents(cat_id, cats, items, LLInventoryModel::EXCLUDE_TRASH);

    LLInventoryModel::item_array_t resolved;
    std::set<LLUUID> seen;
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        LLViewerInventoryItem* target = item->getIsLinkType() ? item->getLinkedItem() : item.get();
        if (target && is_wearable_kind(target->getType()) && seen.insert(target->getUUID()).second)
        {
            resolved.push_back(target);
        }
    }
    sort_items(resolved);
    for (const LLPointer<LLViewerInventoryItem>& item : resolved)
    {
        addComposerItem(item, true);
    }
}

void FSPanelMakeoverStudio::onAddWorn()
{
    LLInventoryModel::item_array_t items;
    FSMakeoverStudio::getWornItems(items);
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        addComposerItem(item, true);
    }
    mStatus->setText(getString("status_added_worn"));
    updateButtons();
}

void FSPanelMakeoverStudio::onRemoveComposer()
{
    mComposerList->deleteSelectedItems();
    updateButtons();
}

void FSPanelMakeoverStudio::onClearComposer()
{
    mComposerList->deleteAllItems();
    mEditingPreset.setNull();
    mPresetName->clear();
    mStatus->setText(getString("status_compose_hint"));
    updateButtons();
}

void FSPanelMakeoverStudio::onSavePreset()
{
    std::string name = mPresetName->getText();
    LLStringUtil::trim(name);
    if (name.empty())
    {
        mStatus->setText(getString("status_need_name"));
        return;
    }

    const LLUUID existing = findPresetByName(name);
    if (existing.isNull())
    {
        doSavePreset(name, LLUUID::null);
        return;
    }

    LLStringUtil::format_map_t args;
    args["[NAME]"] = name;
    LLSD notif_args;
    notif_args["MESSAGE"] = getString("confirm_overwrite", args);
    LLNotificationsUtil::add("GenericAlertYesCancel", notif_args, LLSD(),
        [this, name, existing](const LLSD& notification, const LLSD& response)
        {
            if (LLNotificationsUtil::getSelectedOption(notification, response) == 0)
            {
                doSavePreset(name, existing);
            }
        });
}

void FSPanelMakeoverStudio::doSavePreset(const std::string& name, const LLUUID& replace_id)
{
    uuid_vec_t ids;
    for (LLScrollListItem* row : mComposerList->getAllData())
    {
        LLScrollListCell* include = row->getColumn(0);
        if (include && include->getValue().asBoolean())
        {
            ids.push_back(row->getUUID());
        }
    }
    if (ids.empty())
    {
        mStatus->setText(getString("status_nothing_ticked"));
        return;
    }

    mStatus->setText(getString("status_saving"));
    getChild<LLButton>("save_btn")->setEnabled(false);

    LLHandle<LLPanel> handle = getHandle();
    FSMakeoverStudio::instance().savePreset(name, ids, replace_id,
        [handle, name](const LLUUID& new_id)
        {
            FSPanelMakeoverStudio* self = dynamic_cast<FSPanelMakeoverStudio*>(handle.get());
            if (!self)
            {
                return;
            }
            LLStringUtil::format_map_t args;
            args["[NAME]"] = name;
            self->mStatus->setText(self->getString(new_id.notNull() ? "status_saved" : "status_save_failed", args));
            if (new_id.notNull())
            {
                self->mEditingPreset = new_id;
                self->refreshPresets();
                self->mPresetList->selectByID(new_id);
                self->onPresetSelected();
            }
            self->updateButtons();
        });
}

void FSPanelMakeoverStudio::updateButtons()
{
    const bool has_preset = getSelectedPreset().notNull();
    mMyBodyCheck->setEnabled(has_preset);
    mOutfitBaseCheck->setEnabled(has_preset);
    getChild<LLButton>("replace_btn")->setEnabled(has_preset);
    getChild<LLButton>("edit_btn")->setEnabled(has_preset);
    getChild<LLButton>("delete_btn")->setEnabled(has_preset);

    const bool has_items = mComposerList->getItemCount() > 0;
    getChild<LLButton>("remove_btn")->setEnabled(mComposerList->getFirstSelected() != nullptr);
    getChild<LLButton>("clear_btn")->setEnabled(has_items || !mPresetName->getText().empty());

    std::string name = mPresetName->getText();
    LLStringUtil::trim(name);
    getChild<LLButton>("save_btn")->setEnabled(has_items && !name.empty());
}

bool FSPanelMakeoverStudio::handleDragAndDrop(S32 x, S32 y, MASK mask, bool drop, EDragAndDropType cargo_type,
                                              void* cargo_data, EAcceptance* accept, std::string& tooltip_msg)
{
    // Only drops onto the composer list are taken; everything else goes the usual way.
    S32 local_x = 0;
    S32 local_y = 0;
    localPointToOtherView(x, y, &local_x, &local_y, mComposerList);
    if (!mComposerList->pointInView(local_x, local_y))
    {
        return LLPanelAppearanceTab::handleDragAndDrop(x, y, mask, drop, cargo_type, cargo_data, accept, tooltip_msg);
    }

    *accept = ACCEPT_NO;
    const LLUUID inv_root = gInventory.getRootFolderID();
    switch (cargo_type)
    {
        case DAD_BODYPART:
        case DAD_CLOTHING:
        case DAD_OBJECT:
        case DAD_GESTURE:
        case DAD_LINK:
        {
            const LLInventoryItem* dragged = static_cast<const LLInventoryItem*>(cargo_data);
            LLViewerInventoryItem* item = dragged ? gInventory.getItem(dragged->getUUID()) : nullptr;
            if (item && item->getIsLinkType())
            {
                item = item->getLinkedItem();
            }
            // Your own inventory only: items in the Library or in the Trash cannot go in a preset.
            if (item && is_wearable_kind(item->getType())
                && gInventory.isObjectDescendentOf(item->getUUID(), inv_root) && !is_in_trash(item->getUUID()))
            {
                *accept = ACCEPT_YES_MULTI;
                if (drop)
                {
                    addComposerItem(item, true);
                    updateButtons();
                }
            }
            break;
        }
        case DAD_CATEGORY:
        {
            const LLInventoryCategory* cat = static_cast<const LLInventoryCategory*>(cargo_data);
            if (cat && gInventory.isObjectDescendentOf(cat->getUUID(), inv_root) && !is_in_trash(cat->getUUID()))
            {
                *accept = ACCEPT_YES_MULTI;
                if (drop)
                {
                    addComposerFolder(cat->getUUID());
                    updateButtons();
                }
            }
            break;
        }
        default:
            break;
    }
    if (*accept == ACCEPT_NO)
    {
        tooltip_msg = getString("drop_refused");
    }
    return true;
}
