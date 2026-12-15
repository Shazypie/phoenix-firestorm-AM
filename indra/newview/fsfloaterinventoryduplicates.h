/**
 * @file fsfloaterinventoryduplicates.h
 * @brief Finds duplicate items and folders in the agent's inventory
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

#ifndef FS_FLOATERINVENTORYDUPLICATES_H
#define FS_FLOATERINVENTORYDUPLICATES_H

#include "llfloater.h"

class LLButton;
class LLCheckBoxCtrl;
class LLComboBox;
class LLScrollListCtrl;
class LLTextBox;

// Lists inventory objects that look like copies of each other so they can be
// tidied up: items with the same name and type (or the same contents), and
// folders with the same name inside the same parent folder.
class FSFloaterInventoryDuplicates : public LLFloater
{
    LOG_CLASS(FSFloaterInventoryDuplicates);

public:
    FSFloaterInventoryDuplicates(const LLSD& key);

    bool postBuild() override;
    void onOpen(const LLSD& key) override;

private:
    void findDuplicates();
    void onSelectionChanged();
    void onShowSelected();
    void onSelectExtras();
    void onTrashSelected();

    LLScrollListCtrl*   mResultList = nullptr;
    LLComboBox*         mMatchCombo = nullptr;
    LLCheckBoxCtrl*     mSameFolderCheck = nullptr;
    LLTextBox*          mStatusText = nullptr;
    LLButton*           mShowBtn = nullptr;
    LLButton*           mTrashBtn = nullptr;

    // Each group of duplicates, oldest first, so "Select extras" keeps the oldest copy.
    std::vector<std::vector<LLUUID>> mGroups;
};

#endif // FS_FLOATERINVENTORYDUPLICATES_H
