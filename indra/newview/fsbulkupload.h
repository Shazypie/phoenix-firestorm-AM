/**
 * @file fsbulkupload.h
 * @brief Bulk upload helpers: scripts and notecards from text files, and whole folders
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

#ifndef FS_BULKUPLOAD_H
#define FS_BULKUPLOAD_H

#include "llassettype.h"
#include "lluuid.h"

#include <functional>
#include <string>
#include <vector>

namespace FSBulkUpload
{
    // .lsl uploads as a script; .txt and .md upload as notecards.
    bool getTextAssetType(const std::string& extension, LLAssetType::EType& asset_type);

    // True if bulk or folder upload can handle this file.
    bool isSupportedFile(const std::string& filename);

    // Creates a script or notecard named item_name in dest_folder (or the default
    // folder for its type when dest_folder is null) and uploads the file's text into it.
    void uploadTextFile(const std::string& filename, const std::string& item_name, const LLUUID& dest_folder);

    // Asks for one or more .lsl files and uploads each as a script into dest_folder
    // (or the Scripts folder when null). Scripts are free, so there is no cost prompt.
    void pickScriptAndUpload(const LLUUID& dest_folder);

    // Asks for a folder on disk, then offers to upload every supported file in it,
    // recreating its subfolders inside dest_folder (or My Inventory when null).
    void pickFolderAndUpload(const LLUUID& dest_folder);

    // Creates the inventory folder tree for source_root inside dest_folder and
    // uploads each file into the inventory folder matching its folder on disk.
    void uploadFolder(const std::string& source_root, const std::vector<std::string>& files,
                      bool allow_2k, const LLUUID& dest_folder);

    // Creates a notecard named name in dest_folder (or the Notecards folder when null)
    // holding text, which must fit in a notecard. on_saved gets the new item's ID once
    // the text is saved, or a null ID if creating or saving failed.
    void createNotecardFromText(const std::string& name, const std::string& text, const LLUUID& dest_folder,
                                std::function<void(const LLUUID& item_id)> on_saved = nullptr);

    // True if uploadFilesToObject can put this file into an object.
    bool isObjectUploadFile(const std::string& filename);

    // Puts each file into the contents of the object object_id: .lsl as an LSL script,
    // .lua and .luau as a Lua script (when allow_lua is true), .txt and .md as a notecard.
    // Textures, sounds, .anim animations and glTF materials are uploaded to inventory
    // the usual way, for the usual fee after a cost prompt, and a copy is put into the object.
    // If approve is given and returns true for the total cost, there is no cost prompt.
    void uploadFilesToObject(const LLUUID& object_id, const std::vector<std::string>& filenames, bool allow_lua,
                             const std::function<bool(S32 cost)>& approve = nullptr);

    // Asks for files on this computer and passes them to uploadFilesToObject.
    void pickAndUploadToObject(const LLUUID& object_id, bool allow_lua);
}

#endif // FS_BULKUPLOAD_H
