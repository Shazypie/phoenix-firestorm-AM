/**
 * @file fsdownloadtopc.h
 * @brief Saves the assets of items you created to a folder on this computer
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

#ifndef FS_DOWNLOADTOPC_H
#define FS_DOWNLOADTOPC_H

#include "llinventory.h"
#include "lluuid.h"

#include <string>

// Download to PC: asks for a folder on this computer and saves into it the assets of
// items whose creator is you. Every source (an inventory folder, or an object whose
// contents are saved) gets its own folder named "<Name> - <UUID>", with one sub folder
// per asset type named "<Type>-<last 4 characters of the source UUID>", such as
// "Scripts-1a2b".
namespace FSDownloadToPC
{
    // True for an item you created whose asset type can be saved as a file.
    bool isDownloadable(const LLInventoryItem* item);

    // True when the inventory item (or the item a link points to) can be saved, or
    // when the inventory folder holds at least one such item.
    bool canDownload(const LLUUID& inventory_id);

    // Saves the selected inventory items and folders.
    void downloadInventory(const uuid_vec_t& ids);

    // Saves the contents of an object in world that you created.
    void downloadObjectContents(const LLUUID& object_id, const std::string& object_name);
}

#endif // FS_DOWNLOADTOPC_H
