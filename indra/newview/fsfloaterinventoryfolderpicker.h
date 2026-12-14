/**
 * @file fsfloaterinventoryfolderpicker.h
 * @brief Picks an inventory folder, e.g. as an upload destination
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

#ifndef FS_FLOATERINVENTORYFOLDERPICKER_H
#define FS_FLOATERINVENTORYFOLDERPICKER_H

#include "llmodaldialog.h"

#include <deque>
#include <functional>

class LLFilterEditor;
class LLFolderViewItem;
class LLInventoryPanel;

// Modal, so it can be opened from other modal dialogs such as bulk upload.
class FSFloaterInventoryFolderPicker : public LLModalDialog
{
public:
    typedef std::function<void(const LLUUID& folder_id)> pick_callback_t;

    FSFloaterInventoryFolderPicker(const LLSD& key);

    bool postBuild() override;

    // Shows the picker with initial_folder selected; on_pick runs only if a folder is chosen.
    static void show(const LLUUID& initial_folder, pick_callback_t on_pick);

    // Uploads cannot go into Trash, the Current Outfit, the Marketplace or Received Items.
    static bool isValidDestination(const LLUUID& folder_id);

private:
    void onSelectionChange(const std::deque<LLFolderViewItem*>& items, bool user_action);
    void onFilterEdit(const std::string& search_string);
    void onClickSelect();

    LLInventoryPanel* mInventoryPanel = nullptr;
    LLFilterEditor* mFilterEdit = nullptr;
    LLUUID mSelectedFolderId;
    pick_callback_t mCallback;
};

#endif // FS_FLOATERINVENTORYFOLDERPICKER_H
