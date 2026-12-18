/**
 * @file fsmakeoverstudio.h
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

#ifndef FS_MAKEOVERSTUDIO_H
#define FS_MAKEOVERSTUDIO_H

#include "llinventorymodel.h"
#include "llpanelappearancetab.h"
#include "llsingleton.h"
#include "lluuid.h"

#include <functional>

class LLButton;
class LLCheckBoxCtrl;
class LLInventoryObserver;
class LLLineEditor;
class LLScrollListCtrl;
class LLTextBox;

// Each preset is a folder of links inside the "Make Over Studio" folder at the
// root of the inventory, the same shape as an outfit, so replacing the current
// outfit with it uses the viewer's normal outfit code. One more folder there
// holds links to the outfit worn before the last swap, for Reset.
class FSMakeoverStudio : public LLSingleton<FSMakeoverStudio>
{
    LLSINGLETON(FSMakeoverStudio);

public:
    enum ERole
    {
        ROLE_MY_BODY = 0,
        ROLE_OUTFIT_BASE,
        ROLE_COUNT
    };

    static bool roleFromString(const std::string& name, ERole& role);

    // The folder holding the presets, or null if it has not been made yet.
    LLUUID findRootFolder() const;
    // Calls back with the folder, making it first if needed (null on failure).
    void ensureRootFolder(std::function<void(const LLUUID&)> callback);

    // The presets, sorted by name.
    void getPresets(LLInventoryModel::cat_array_t& presets) const;
    bool isPreset(const LLUUID& cat_id) const;

    // Which preset plays each role; at most one preset per role and one role per preset.
    LLUUID getRolePreset(ERole role) const;
    void setRolePreset(ERole role, const LLUUID& cat_id); // null clears the role
    bool hasRole(ERole role) const { return getRolePreset(role).notNull(); }

    // Saves the items as a new preset. With replace_id set, that preset is
    // replaced and keeps its role. Calls back with the new preset (null on failure).
    void savePreset(const std::string& name, const uuid_vec_t& item_ids, const LLUUID& replace_id,
                    std::function<void(const LLUUID&)> callback);
    void deletePreset(const LLUUID& cat_id);

    // Replace the current outfit with a preset, saving the current look for Reset first.
    void applyPreset(const LLUUID& cat_id);
    void applyRole(ERole role);
    // Put back the outfit worn before the last swap.
    void resetOutfit();
    bool canReset() const;

    // The items a preset links to, with links resolved.
    void getPresetItems(const LLUUID& cat_id, LLInventoryModel::item_array_t& items) const;
    // Everything currently worn (Current Outfit folder links, resolved), body parts first.
    static void getWornItems(LLInventoryModel::item_array_t& items);

    typedef boost::signals2::signal<void()> changed_signal_t;
    boost::signals2::connection setChangedCallback(const changed_signal_t::slot_type& cb) { return mChangedSignal.connect(cb); }
    void notifyChanged() { mChangedSignal(); }

private:
    LLUUID findSnapshotFolder() const;
    void ensureSnapshotFolder(const LLUUID& root_id, std::function<void(const LLUUID&)> callback);
    void wearFolder(const LLUUID& cat_id);
    bool isWearingOnly(const LLUUID& preset_id) const;
    bool canChangeOutfit() const;

    LLUUID              mLastAppliedPreset;   // the preset worn by the last swap, until Reset
    bool                mCreatingRoot = false;
    std::vector<std::function<void(const LLUUID&)>> mRootWaiters;
    changed_signal_t    mChangedSignal;
};

// The "Make Over Studio" tab of the Appearance window.
class FSPanelMakeoverStudio : public LLPanelAppearanceTab
{
public:
    FSPanelMakeoverStudio();
    ~FSPanelMakeoverStudio() override;

    bool postBuild() override;
    void onOpen(const LLSD& key) override;
    void draw() override;
    void setPresetsDirty() { mPresetsDirty = true; }
    bool handleDragAndDrop(S32 x, S32 y, MASK mask, bool drop, EDragAndDropType cargo_type,
                           void* cargo_data, EAcceptance* accept, std::string& tooltip_msg) override;

    // LLPanelAppearanceTab
    void onFilterSubStringChanged(const std::string& new_string, const std::string& old_string) override;
    bool isActionEnabled(const LLSD& userdata) override { return false; }
    void updateMenuItemsVisibility() override {}
    LLToggleableMenu* getGearMenu() override { return nullptr; }
    LLToggleableMenu* getSortMenu() override { return nullptr; }
    bool getTrashMenuVisible() override { return false; }

private:
    void refreshPresets();
    void onPresetSelected();
    void onRoleCheck(FSMakeoverStudio::ERole role);
    void onReplaceOutfit();
    void onEditPreset();
    void onDeletePreset();

    void addComposerItem(const LLViewerInventoryItem* item, bool included);
    void addComposerFolder(const LLUUID& cat_id);
    void onAddWorn();
    void onRemoveComposer();
    void onClearComposer();
    void onSavePreset();
    void doSavePreset(const std::string& name, const LLUUID& replace_id);
    void updateButtons();

    LLUUID getSelectedPreset() const;
    LLUUID findPresetByName(const std::string& name) const;

    LLScrollListCtrl*   mPresetList = nullptr;
    LLCheckBoxCtrl*     mMyBodyCheck = nullptr;
    LLCheckBoxCtrl*     mOutfitBaseCheck = nullptr;
    LLScrollListCtrl*   mComposerList = nullptr;
    LLLineEditor*       mPresetName = nullptr;
    LLTextBox*          mStatus = nullptr;

    LLUUID              mEditingPreset;     // the preset loaded with Edit, if any
    bool                mPresetsDirty = true;
    boost::signals2::connection mChangedConnection;
    LLInventoryObserver* mInventoryObserver = nullptr;
};

#endif // FS_MAKEOVERSTUDIO_H
