/**
 * @file fsfloaterinventoryfolderpicker.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsfloaterinventoryfolderpicker.h"

#include "llfiltereditor.h"
#include "llfloaterreg.h"
#include "llfolderview.h"
#include "llfolderviewitem.h"
#include "llfolderviewmodelinventory.h"
#include "llinventorymodel.h"
#include "llinventorypanel.h"
#include "llviewerinventory.h"

namespace
{
    const std::string FLOATER_NAME("fs_inventory_folder_picker");
}

FSFloaterInventoryFolderPicker::FSFloaterInventoryFolderPicker(const LLSD& key)
:   LLModalDialog(key, true, false) // keep the dialog that opened us visible underneath
{
}

bool FSFloaterInventoryFolderPicker::postBuild()
{
    mInventoryPanel = getChild<LLInventoryPanel>("folder_list");
    // Show folders only: no item types pass the filter.
    mInventoryPanel->setFilterTypes(0);
    mInventoryPanel->setShowFolderState(LLInventoryFilter::SHOW_ALL_FOLDERS);
    mInventoryPanel->setSuppressOpenItemAction(true);
    mInventoryPanel->setSelectCallback([this](const std::deque<LLFolderViewItem*>& items, bool user_action)
                                       { onSelectionChange(items, user_action); });

    mFilterEdit = getChild<LLFilterEditor>("folder_filter");
    mFilterEdit->setCommitCallback([this](LLUICtrl*, const LLSD& value) { onFilterEdit(value.asString()); });

    childSetAction("select_btn", [this](void*) { onClickSelect(); }, this);
    childSetAction("cancel_btn", [this](void*) { closeFloater(); }, this);
    getChildView("select_btn")->setEnabled(false);

    return LLModalDialog::postBuild();
}

// static
void FSFloaterInventoryFolderPicker::show(const LLUUID& initial_folder, pick_callback_t on_pick)
{
    FSFloaterInventoryFolderPicker* picker = LLFloaterReg::showTypedInstance<FSFloaterInventoryFolderPicker>(FLOATER_NAME);
    if (!picker)
    {
        return;
    }
    picker->mCallback = on_pick;
    picker->mSelectedFolderId.setNull();
    picker->getChildView("select_btn")->setEnabled(false);
    if (initial_folder.notNull())
    {
        picker->mInventoryPanel->setSelection(initial_folder, TAKE_FOCUS_NO);
    }
}

// static
bool FSFloaterInventoryFolderPicker::isValidDestination(const LLUUID& folder_id)
{
    // Walk up to My Inventory; anything under the Library or a system folder that
    // cannot hold uploads is rejected.
    LLUUID id = folder_id;
    while (id.notNull())
    {
        const LLViewerInventoryCategory* cat = gInventory.getCategory(id);
        if (!cat)
        {
            return false;
        }
        switch (cat->getPreferredType())
        {
            case LLFolderType::FT_TRASH:
            case LLFolderType::FT_CURRENT_OUTFIT:
            case LLFolderType::FT_MARKETPLACE_LISTINGS:
            case LLFolderType::FT_MARKETPLACE_STOCK:
            case LLFolderType::FT_MARKETPLACE_VERSION:
            case LLFolderType::FT_OUTBOX:
            case LLFolderType::FT_INBOX:
                return false;
            default:
                break;
        }
        if (id == gInventory.getRootFolderID())
        {
            return true;
        }
        id = cat->getParentUUID();
    }
    return false;
}

void FSFloaterInventoryFolderPicker::onSelectionChange(const std::deque<LLFolderViewItem*>& items, bool)
{
    mSelectedFolderId.setNull();
    if (!items.empty() && items.front())
    {
        auto* model = dynamic_cast<LLFolderViewModelItemInventory*>(items.front()->getViewModelItem());
        if (model && gInventory.getCategory(model->getUUID()) && isValidDestination(model->getUUID()))
        {
            mSelectedFolderId = model->getUUID();
        }
    }
    getChildView("select_btn")->setEnabled(mSelectedFolderId.notNull());
}

void FSFloaterInventoryFolderPicker::onFilterEdit(const std::string& search_string)
{
    mInventoryPanel->setFilterSubString(search_string);
}

void FSFloaterInventoryFolderPicker::onClickSelect()
{
    // Copy first: closing may let the opener replace the callback.
    const LLUUID folder_id = mSelectedFolderId;
    pick_callback_t callback = mCallback;
    mCallback = nullptr;
    closeFloater();
    if (callback && folder_id.notNull())
    {
        callback(folder_id);
    }
}
