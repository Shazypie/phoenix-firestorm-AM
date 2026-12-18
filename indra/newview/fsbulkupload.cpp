/**
 * @file fsbulkupload.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsbulkupload.h"

#include "fsyspath.h"
#include "llagent.h"
#include "llcoros.h"
#include "lldir.h"
#include "lldirpicker.h"
#include "lleventcoro.h"
#include "llevents.h"
#include "llfile.h"
#include "llfloaterperms.h"
#include "llinventorymodel.h"
#include "llnotecard.h"
#include "llnotificationsutil.h"
#include "llpermissions.h"
#include "llsdutil.h"
#include "llselectmgr.h"
#include "lltimer.h"
#include "llviewerassetupload.h"
#include "llviewerassettype.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewermenufile.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace
{
    // Scripts and notecards both cap their text at 64 KB.
    constexpr size_t MAX_TEXT_UPLOAD_BYTES = LLNotecard::MAX_SIZE;

    // Stops an accidental pick of a huge folder (such as the home folder) from
    // scanning or queueing thousands of uploads.
    constexpr size_t MAX_FOLDER_UPLOAD_FILES = 1000;

    std::string lowercase_extension(const std::string& filename_or_ext)
    {
        std::string ext = filename_or_ext;
        if (ext.find('.') != std::string::npos || ext.find_first_of("/\\") != std::string::npos)
        {
            ext = gDirUtilp->getExtension(filename_or_ext);
        }
        LLStringUtil::toLower(ext);
        return ext;
    }

    void notify_text_failure(const std::string& name, const std::string& reason)
    {
        LLSD args;
        args["NAME"] = name;
        args["REASON"] = reason;
        LLNotificationsUtil::add("FSBulkUploadTextFailed", args);
    }

    bool read_text_file(const std::string& filename, std::string& text)
    {
        llifstream in(filename, std::ios::in | std::ios::binary);
        if (!in.is_open())
        {
            return false;
        }
        std::ostringstream contents;
        contents << in.rdbuf();
        text = contents.str();

        // Drop a UTF-8 byte order mark and use LF line endings, as the in-world editors do.
        if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
        {
            text.erase(0, 3);
        }
        std::string normalized;
        normalized.reserve(text.size());
        for (size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == '\r')
            {
                normalized += '\n';
                if (i + 1 < text.size() && text[i + 1] == '\n')
                {
                    ++i;
                }
            }
            else
            {
                normalized += text[i];
            }
        }
        text.swap(normalized);
        return true;
    }

    typedef std::function<void(const LLUUID& item_id)> saved_callback_t;

    void upload_text_into_item(const LLUUID& item_id, LLAssetType::EType asset_type,
                               const std::string& text, const std::string& name,
                               saved_callback_t on_saved = nullptr)
    {
        auto fail = [name, on_saved](const std::string& reason)
        {
            notify_text_failure(name, reason);
            if (on_saved)
            {
                on_saved(LLUUID::null);
            }
        };

        if (item_id.isNull())
        {
            fail("the inventory item could not be created");
            return;
        }

        LLViewerRegion* region = gAgent.getRegion();
        if (!region)
        {
            fail("you are not connected to a region");
            return;
        }

        auto failed = [fail](LLUUID, LLUUID, LLSD, std::string reason)
        {
            fail(reason);
            return false;
        };

        std::string url;
        LLResourceUploadInfo::ptr_t upload_info;
        if (asset_type == LLAssetType::AT_LSL_TEXT)
        {
            url = region->getCapability("UpdateScriptAgent");
            const std::string compile_target = gSavedSettings.getBOOL("FSSaveInventoryScriptsAsMono") ? "mono" : "lsl2";
            upload_info = std::make_shared<LLScriptAssetUpload>(item_id, compile_target, text,
                [name](LLUUID, LLUUID, LLUUID, LLSD response)
                {
                    if (response.has("compiled") && !response["compiled"].asBoolean())
                    {
                        std::string errors;
                        for (const LLSD& line : llsd::inArray(response["errors"]))
                        {
                            errors += line.asString() + "\n";
                        }
                        LLSD args;
                        args["NAME"] = name;
                        args["ERRORS"] = errors;
                        LLNotificationsUtil::add("FSBulkUploadScriptErrors", args);
                    }
                },
                failed);
        }
        else
        {
            url = region->getCapability("UpdateNotecardAgentInventory");
            LLNotecard notecard(LLNotecard::MAX_SIZE);
            notecard.setText(text);
            std::ostringstream buffer;
            notecard.exportStream(buffer);
            upload_info = std::make_shared<LLBufferedAssetUploadInfo>(item_id, LLAssetType::AT_NOTECARD, buffer.str(),
                [on_saved](LLUUID saved_item_id, LLUUID, LLUUID, LLSD)
                {
                    if (on_saved)
                    {
                        on_saved(saved_item_id);
                    }
                },
                failed);
        }

        if (url.empty())
        {
            fail("this region does not accept the upload");
            return;
        }
        LLViewerAssetUpload::EnqueueInventoryUpload(url, upload_info);
    }

    // Shared by the callbacks that create one inventory folder per folder on disk.
    struct FolderUpload
    {
        bool allow_2k = true;
        std::map<std::string, std::vector<std::string>> files_by_dir; // relative dir -> files
        std::map<std::string, std::set<std::string>> children;        // relative dir -> child dirs
    };

    std::string leaf_name(const std::string& relative_dir)
    {
        const size_t slash = relative_dir.rfind('/');
        return slash == std::string::npos ? relative_dir : relative_dir.substr(slash + 1);
    }

    void create_folder_and_upload(std::shared_ptr<FolderUpload> state, const std::string& relative_dir,
                                  const LLUUID& parent_id, std::string folder_name)
    {
        LLInventoryObject::correctInventoryName(folder_name);
        gInventory.createNewCategory(parent_id, LLFolderType::FT_NONE, folder_name,
            [state, relative_dir, folder_name](const LLUUID& new_id)
            {
                if (new_id.isNull())
                {
                    LL_WARNS("FSBulkUpload") << "Could not create inventory folder " << folder_name << LL_ENDL;
                    LLSD args;
                    args["NAME"] = folder_name;
                    LLNotificationsUtil::add("FSBulkUploadFolderCreateFailed", args);
                    return;
                }
                const std::vector<std::string>& files = state->files_by_dir[relative_dir];
                if (!files.empty())
                {
                    do_bulk_upload(files, state->allow_2k, new_id);
                }
                for (const std::string& child : state->children[relative_dir])
                {
                    create_folder_and_upload(state, child, new_id, leaf_name(child));
                }
            });
    }

    void on_folder_picked(const std::vector<std::string>& dirs, const LLUUID& dest_folder)
    {
        if (dirs.empty() || dirs.front().empty())
        {
            return; // cancelled
        }
        const std::string root = dirs.front();
        namespace fs = std::filesystem;

        std::vector<std::string> files;
        bool too_many = false;
        std::error_code ec;
        fs::recursive_directory_iterator it(fsyspath(root), fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            const std::string name = fsyspath(it->path().filename()).string();
            if (!name.empty() && name[0] == '.')
            {
                // Skip hidden files and folders such as .git or .DS_Store.
                if (it->is_directory(ec))
                {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!it->is_regular_file(ec))
            {
                continue;
            }
            const std::string path = fsyspath(it->path()).string();
            if (FSBulkUpload::isSupportedFile(path))
            {
                if (files.size() >= MAX_FOLDER_UPLOAD_FILES)
                {
                    too_many = true;
                    break;
                }
                files.push_back(path);
            }
        }
        if (ec)
        {
            LL_WARNS("FSBulkUpload") << "Error scanning " << root << ": " << ec.message() << LL_ENDL;
        }

        if (too_many)
        {
            LLSD args;
            args["MAX"] = LLSD::Integer(MAX_FOLDER_UPLOAD_FILES);
            LLNotificationsUtil::add("FSBulkUploadFolderTooMany", args);
            return;
        }
        if (files.empty())
        {
            LLNotificationsUtil::add("BulkUploadNoCompatibleFiles");
            return;
        }
        std::sort(files.begin(), files.end());
        upload_bulk_from_folder(files, true, dest_folder, root);
    }
}

bool FSBulkUpload::getTextAssetType(const std::string& extension, LLAssetType::EType& asset_type)
{
    const std::string ext = lowercase_extension(extension);
    if (ext == "lsl")
    {
        asset_type = LLAssetType::AT_LSL_TEXT;
        return true;
    }
    if (ext == "txt" || ext == "md")
    {
        asset_type = LLAssetType::AT_NOTECARD;
        return true;
    }
    return false;
}

bool FSBulkUpload::isSupportedFile(const std::string& filename)
{
    const std::string ext = lowercase_extension(gDirUtilp->getExtension(filename));
    if (ext.empty() || ext == "bvh") // bulk upload cannot convert BVH animations
    {
        return false;
    }
    LLAssetType::EType asset_type;
    U32 codec;
    return getTextAssetType(ext, asset_type)
        || ext == "gltf" || ext == "glb"
        || LLResourceUploadInfo::findAssetTypeAndCodecOfExtension(ext, asset_type, codec);
}

void FSBulkUpload::uploadTextFile(const std::string& filename, const std::string& item_name, const LLUUID& dest_folder)
{
    LLAssetType::EType asset_type;
    if (!getTextAssetType(gDirUtilp->getExtension(filename), asset_type))
    {
        return;
    }

    std::string text;
    if (!read_text_file(filename, text))
    {
        notify_text_failure(item_name, "the file could not be read");
        return;
    }
    if (text.size() > MAX_TEXT_UPLOAD_BYTES)
    {
        LLSD args;
        args["NAME"] = item_name;
        args["MAX"] = LLSD::Integer(MAX_TEXT_UPLOAD_BYTES);
        LLNotificationsUtil::add("FSBulkUploadTextTooLarge", args);
        return;
    }

    const bool is_script = asset_type == LLAssetType::AT_LSL_TEXT;
    const LLUUID parent_id = dest_folder.notNull() ? dest_folder
        : gInventory.findCategoryUUIDForType(is_script ? LLFolderType::FT_LSL_TEXT : LLFolderType::FT_NOTECARD);
    std::string desc;
    LLViewerAssetType::generateDescriptionFor(asset_type, desc);

    LLPointer<LLInventoryCallback> cb = new LLBoostFuncInventoryCallback(
        [asset_type, text, item_name](const LLUUID& item_id)
        {
            upload_text_into_item(item_id, asset_type, text, item_name);
        });

    create_inventory_item(gAgent.getID(), gAgent.getSessionID(), parent_id, LLTransactionID::tnull,
                          item_name, desc, asset_type,
                          is_script ? LLInventoryType::IT_LSL : LLInventoryType::IT_NOTECARD,
                          NO_INV_SUBTYPE,
                          LLFloaterPerms::getNextOwnerPerms(is_script ? "Scripts" : "Notecards"),
                          cb);
}

void FSBulkUpload::pickScriptAndUpload(const LLUUID& dest_folder)
{
    LLFilePickerReplyThread::startPicker(
        [dest_folder](const std::vector<std::string>& filenames, LLFilePicker::ELoadFilter, LLFilePicker::ESaveFilter)
        {
            std::vector<std::string> scripts;
            for (const std::string& filename : filenames)
            {
                if (lowercase_extension(gDirUtilp->getExtension(filename)) == "lsl")
                {
                    scripts.push_back(filename);
                }
                else
                {
                    // The script picker also offers Lua files, which can't be uploaded as LSL.
                    notify_text_failure(gDirUtilp->getBaseFileName(filename), "only .lsl files can be uploaded as scripts");
                }
            }
            if (!scripts.empty())
            {
                do_bulk_upload(scripts, false, dest_folder);
            }
        },
        LLFilePicker::FFLOAD_SCRIPT, true);
}

void FSBulkUpload::pickFolderAndUpload(const LLUUID& dest_folder)
{
    (new LLDirPickerThread(
        [dest_folder](const std::vector<std::string>& dirs, std::string) { on_folder_picked(dirs, dest_folder); },
        std::string()))->getFile();
}

void FSBulkUpload::uploadFolder(const std::string& source_root, const std::vector<std::string>& files,
                                bool allow_2k, const LLUUID& dest_folder)
{
    namespace fs = std::filesystem;
    auto state = std::make_shared<FolderUpload>();
    state->allow_2k = allow_2k;

    const fsyspath root_path(source_root);
    for (const std::string& file : files)
    {
        std::string relative = fsyspath(fsyspath(file).parent_path().lexically_relative(root_path)).string();
        std::replace(relative.begin(), relative.end(), '\\', '/');
        if (relative == "." || relative.rfind("..", 0) == 0)
        {
            relative.clear(); // the root itself, or (unexpectedly) outside it
        }
        state->files_by_dir[relative].push_back(file);

        // Register every ancestor folder so empty intermediate folders are still created.
        std::string child = relative;
        while (!child.empty())
        {
            const size_t slash = child.rfind('/');
            const std::string parent = slash == std::string::npos ? std::string() : child.substr(0, slash);
            state->children[parent].insert(child);
            child = parent;
        }
    }

    std::string root_name = fsyspath(root_path.filename()).string();
    if (root_name.empty())
    {
        // A trailing separator leaves filename() empty; use the parent's name instead.
        root_name = fsyspath(root_path.parent_path().filename()).string();
    }
    if (root_name.empty())
    {
        root_name = "Uploads";
    }
    const LLUUID parent_id = dest_folder.notNull() ? dest_folder : gInventory.getRootFolderID();
    create_folder_and_upload(state, std::string(), parent_id, root_name);
}

void FSBulkUpload::createNotecardFromText(const std::string& name, const std::string& text, const LLUUID& dest_folder,
                                          std::function<void(const LLUUID& item_id)> on_saved)
{
    const LLUUID parent_id = dest_folder.notNull() ? dest_folder
        : gInventory.findCategoryUUIDForType(LLFolderType::FT_NOTECARD);
    std::string desc;
    LLViewerAssetType::generateDescriptionFor(LLAssetType::AT_NOTECARD, desc);

    LLPointer<LLInventoryCallback> cb = new LLBoostFuncInventoryCallback(
        [text, name, on_saved](const LLUUID& item_id)
        {
            upload_text_into_item(item_id, LLAssetType::AT_NOTECARD, text, name, on_saved);
        });

    create_inventory_item(gAgent.getID(), gAgent.getSessionID(), parent_id, LLTransactionID::tnull,
                          name, desc, LLAssetType::AT_NOTECARD, LLInventoryType::IT_NOTECARD, NO_INV_SUBTYPE,
                          LLFloaterPerms::getNextOwnerPerms("Notecards"), cb);
}

namespace
{
    struct ObjectUploadFile
    {
        std::string         path;
        std::string         name;
        LLAssetType::EType  asset_type = LLAssetType::AT_NOTECARD;
        bool                lua = false;
    };

    constexpr F32 OBJECT_ITEM_CREATE_TIMEOUT = 30.f;  // seconds for the server to create the item
    constexpr F32 OBJECT_ITEM_FIND_TIMEOUT = 15.f;    // seconds for it to show up in the object's contents
    constexpr F32 OBJECT_UPLOAD_TIMEOUT = 90.f;       // seconds for the text to be saved (and compiled)

    std::set<LLUUID> task_item_ids(LLViewerObject* object)
    {
        std::set<LLUUID> ids;
        LLInventoryObject::object_list_t contents;
        object->getInventoryContents(contents);
        for (const LLPointer<LLInventoryObject>& obj : contents)
        {
            if (obj)
            {
                ids.insert(obj->getUUID());
            }
        }
        return ids;
    }

    // Used when the server's answer does not name the new item: looks for an item of the
    // right type that was not in the object before, preferring one with the expected name.
    LLUUID wait_for_new_task_item(const LLUUID& object_id, const std::set<LLUUID>& before,
                                  LLAssetType::EType asset_type, const std::string& name)
    {
        LLTimer timer;
        while (timer.getElapsedTimeF32() < OBJECT_ITEM_FIND_TIMEOUT)
        {
            LLViewerObject* object = gObjectList.findObject(object_id);
            if (!object)
            {
                return LLUUID::null;
            }
            if (!object->isInventoryPending())
            {
                LLUUID fallback;
                LLInventoryObject::object_list_t contents;
                object->getInventoryContents(contents);
                for (const LLPointer<LLInventoryObject>& obj : contents)
                {
                    const LLInventoryItem* item = dynamic_cast<const LLInventoryItem*>(obj.get());
                    if (!item || item->getType() != asset_type || before.count(item->getUUID()))
                    {
                        continue;
                    }
                    if (item->getName() == name)
                    {
                        return item->getUUID();
                    }
                    if (fallback.isNull())
                    {
                        fallback = item->getUUID();
                    }
                }
                if (fallback.notNull())
                {
                    return fallback;
                }
            }
            llcoro::suspendUntilTimeout(0.25f);
        }
        return LLUUID::null;
    }

    // Returns true if the text was saved into a new item in the object.
    bool upload_file_to_object(const LLUUID& object_id, const ObjectUploadFile& file)
    {
        std::string text;
        if (!read_text_file(file.path, text))
        {
            notify_text_failure(file.name, "the file could not be read");
            return false;
        }
        if (text.size() > MAX_TEXT_UPLOAD_BYTES)
        {
            LLSD args;
            args["NAME"] = file.name;
            args["MAX"] = LLSD::Integer(MAX_TEXT_UPLOAD_BYTES);
            LLNotificationsUtil::add("FSBulkUploadTextTooLarge", args);
            return false;
        }

        LLViewerObject* object = gObjectList.findObject(object_id);
        if (!object || !object->getRegion())
        {
            notify_text_failure(file.name, "the object is no longer in view");
            return false;
        }
        if (object->getRegion()->getCapability("CreateTaskInventoryItem").empty())
        {
            notify_text_failure(file.name, "this region cannot create items inside objects");
            return false;
        }

        const bool is_script = file.asset_type == LLAssetType::AT_LSL_TEXT;
        const char* perm_key = is_script ? "Scripts" : "Notecards";
        LLPermissions perm;
        perm.init(gAgent.getID(), gAgent.getID(), LLUUID::null, LLUUID::null);
        perm.initMasks(PERM_ALL, PERM_ALL,
                       LLFloaterPerms::getEveryonePerms(perm_key),
                       LLFloaterPerms::getGroupPerms(perm_key),
                       PERM_MOVE | LLFloaterPerms::getNextOwnerPerms(perm_key));
        std::string desc;
        LLViewerAssetType::generateDescriptionFor(file.asset_type, desc);

        LLSD params;
        if (is_script)
        {
            params["enabled"] = true;
            params["vm"] = file.lua ? "luau" : "mono";
        }

        const std::set<LLUUID> before = task_item_ids(object);

        // Step 1: create an empty item in the object.
        LLEventMailDrop create_pump("FSObjectUploadCreate." + LLUUID::generateNewID().asString(), true);
        const std::string create_pump_name = create_pump.getName();
        object->createInventoryItem(file.asset_type,
                                    is_script ? LLInventoryType::IT_LSL : LLInventoryType::IT_NOTECARD,
                                    is_script ? (file.lua ? SST_LUA : SST_LSL) : 0,
                                    file.name, desc, perm, params,
            [create_pump_name](bool success, const LLSD& response)
            {
                LLSD event;
                event["success"] = success;
                event["response"] = response;
                LLEventPumps::instance().obtain(create_pump_name).post(event);
            });

        const LLSD created = llcoro::suspendUntilEventOnWithTimeout(create_pump, OBJECT_ITEM_CREATE_TIMEOUT,
                                                                    LLSD().with("timeout", true));
        if (created.has("timeout"))
        {
            notify_text_failure(file.name, "the server did not answer in time");
            return false;
        }
        if (!created["success"].asBoolean())
        {
            std::string reason = created["response"]["message"].asString();
            notify_text_failure(file.name, reason.empty() ? "the server refused to create the item" : reason);
            return false;
        }

        LLUUID item_id = created["response"]["item_id"].asUUID();
        if (item_id.isNull())
        {
            item_id = wait_for_new_task_item(object_id, before, file.asset_type, file.name);
        }
        if (item_id.isNull())
        {
            notify_text_failure(file.name, "the new item did not appear in the object");
            return false;
        }

        object = gObjectList.findObject(object_id);
        LLViewerRegion* region = object ? object->getRegion() : nullptr;
        if (!region)
        {
            notify_text_failure(file.name, "the object is no longer in view");
            return false;
        }

        // Step 2: save the file's text into the new item.
        LLEventMailDrop upload_pump("FSObjectUploadSave." + LLUUID::generateNewID().asString(), true);
        const std::string upload_pump_name = upload_pump.getName();
        auto on_done = [upload_pump_name](LLUUID, LLUUID, LLUUID, LLSD response)
        {
            LLEventPumps::instance().obtain(upload_pump_name).post(LLSD().with("done", response));
        };
        auto on_failed = [upload_pump_name](LLUUID, LLUUID, LLSD, std::string reason)
        {
            LLEventPumps::instance().obtain(upload_pump_name).post(LLSD().with("failed", reason));
            return false;
        };

        std::string url;
        LLResourceUploadInfo::ptr_t upload_info;
        if (is_script)
        {
            url = region->getCapability("UpdateScriptTask");
            upload_info = std::make_shared<LLScriptAssetUpload>(object_id, item_id, file.lua ? "luau" : "mono",
                                                                true, LLUUID::null, text, on_done, on_failed);
        }
        else
        {
            url = region->getCapability("UpdateNotecardTaskInventory");
            LLNotecard notecard(LLNotecard::MAX_SIZE);
            notecard.setText(text);
            std::ostringstream buffer;
            notecard.exportStream(buffer);
            upload_info = std::make_shared<LLBufferedAssetUploadInfo>(object_id, item_id, LLAssetType::AT_NOTECARD,
                                                                      buffer.str(), on_done, on_failed);
        }
        if (url.empty())
        {
            notify_text_failure(file.name, "this region does not accept the upload");
            return false;
        }
        LLViewerAssetUpload::EnqueueInventoryUpload(url, upload_info);

        const LLSD saved = llcoro::suspendUntilEventOnWithTimeout(upload_pump, OBJECT_UPLOAD_TIMEOUT,
                                                                  LLSD().with("timeout", true));
        if (saved.has("timeout"))
        {
            notify_text_failure(file.name, "the upload timed out; the item may still be empty");
            return false;
        }
        if (saved.has("failed"))
        {
            notify_text_failure(file.name, saved["failed"].asString());
            return false;
        }

        const LLSD& response = saved["done"];
        if (is_script && response.has("compiled") && !response["compiled"].asBoolean())
        {
            std::string errors;
            for (const LLSD& line : llsd::inArray(response["errors"]))
            {
                errors += line.asString() + "\n";
            }
            LLSD args;
            args["NAME"] = file.name;
            args["ERRORS"] = errors;
            LLNotificationsUtil::add("FSBulkUploadScriptErrors", args);
        }
        return true;
    }

    void upload_files_to_object_coro(LLUUID object_id, std::string object_name, std::vector<ObjectUploadFile> files)
    {
        S32 done = 0;
        for (const ObjectUploadFile& file : files)
        {
            if (upload_file_to_object(object_id, file))
            {
                ++done;
            }
        }

        LLSD args;
        args["DONE"] = done;
        args["TOTAL"] = (S32)files.size();
        args["OBJECT"] = object_name;
        LLNotificationsUtil::add("FSObjectUploadDone", args);
    }
}

void FSBulkUpload::pickAndUploadToObject(const LLUUID& object_id, bool allow_lua)
{
    if (object_id.isNull() || !gObjectList.findObject(object_id))
    {
        LLNotificationsUtil::add("FSObjectUploadNoObject");
        return;
    }

    LLFilePickerReplyThread::startPicker(
        [object_id, allow_lua](const std::vector<std::string>& filenames, LLFilePicker::ELoadFilter, LLFilePicker::ESaveFilter)
        {
            std::vector<ObjectUploadFile> files;
            std::string skipped;
            for (const std::string& filename : filenames)
            {
                ObjectUploadFile file;
                file.path = filename;
                file.name = gDirUtilp->getBaseFileName(filename, true);
                LLInventoryObject::correctInventoryName(file.name);

                const std::string ext = lowercase_extension(gDirUtilp->getExtension(filename));
                if (ext == "lua" || ext == "luau")
                {
                    if (!allow_lua)
                    {
                        skipped += gDirUtilp->getBaseFileName(filename) + " (this region does not run Lua scripts)\n";
                        continue;
                    }
                    file.asset_type = LLAssetType::AT_LSL_TEXT;
                    file.lua = true;
                }
                else if (!getTextAssetType(ext, file.asset_type))
                {
                    skipped += gDirUtilp->getBaseFileName(filename) + "\n";
                    continue;
                }
                if (file.name.empty())
                {
                    file.name = file.asset_type == LLAssetType::AT_LSL_TEXT ? "New Script" : "New Note";
                }
                files.push_back(file);
            }

            if (!skipped.empty())
            {
                LLSD args;
                args["FILES"] = skipped;
                LLNotificationsUtil::add("FSObjectUploadUnsupported", args);
            }
            if (files.empty())
            {
                return;
            }

            LLViewerObject* object = gObjectList.findObject(object_id);
            if (!object)
            {
                LLNotificationsUtil::add("FSObjectUploadNoObject");
                return;
            }
            std::string object_name;
            if (LLSelectNode* node = LLSelectMgr::getInstance()->getSelection()->findNode(object))
            {
                object_name = node->mName;
            }
            if (object_name.empty())
            {
                object_name = "the selected object";
            }

            // One file at a time, so each new item can be told apart from the next.
            LLCoros::instance().launch("FSBulkUpload::uploadToObject",
                [object_id, object_name, files]() { upload_files_to_object_coro(object_id, object_name, files); });
        },
        LLFilePicker::FFLOAD_ALL, true);
}
