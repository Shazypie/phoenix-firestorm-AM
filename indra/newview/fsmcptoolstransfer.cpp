/**
 * @file fsmcptoolstransfer.cpp
 * @brief MCP tools for uploads, imports and exports.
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

#include "fsexportperms.h"
#include "llagent.h"
#include "llagentbenefits.h"
#include "lldir.h"
#include "llfile.h"
#include "llfloaterperms.h"
#include "llfloaterreg.h"
#include "llfloatermodelpreview.h"
#include "llinventorydefines.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llmaterialeditor.h"
#include "llmodel.h"
#include "llsdserialize.h"
#include "llsdutil.h"
#include "llselectmgr.h"
#include "llstatusbar.h"
#include "llviewerassetupload.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewermenufile.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "fsyspath.h"

#include <filesystem>
#include <sstream>

using namespace FSMCPTools;

namespace
{
    constexpr size_t MAX_TEXT_FILE = 1024 * 1024;
    constexpr S64 MAX_OXP_FILE = 256LL * 1024 * 1024;
    constexpr S32 MAX_FILES = 2000;
    constexpr F32 UPLOAD_TIMEOUT = 240.f;

    std::string name_for(const LLSD& args, const std::string& path)
    {
        return args.has("name") ? args["name"].asString() : gDirUtilp->getBaseFileName(path, true);
    }

    std::string existing_file(const LLSD& path)
    {
        const std::string allowed = allowedPath(path.asString());
        if (!LLFile::isfile(allowed))
        {
            fail("There is no file " + allowed + ".");
        }
        return allowed;
    }

    std::string lower_extension(const std::string& path)
    {
        std::string extension = gDirUtilp->getExtension(path);
        LLStringUtil::toLower(extension);
        return extension;
    }

    void require_new_file(const std::string& path)
    {
        if (gDirUtilp->fileExists(path))
        {
            fail(path + " exists already. Choose another name.");
        }
    }

    // ---- Text files ----

    bool is_lua(const std::string& extension)
    {
        return extension == "luau" || extension == "lua";
    }

    // AT_NONE for files that are not scripts or notecards.
    LLAssetType::EType text_type(const std::string& path)
    {
        const std::string extension = lower_extension(path);
        return extension == "lsl" || is_lua(extension) ? LLAssetType::AT_LSL_TEXT
             : extension == "txt" || extension == "md" ? LLAssetType::AT_NOTECARD : LLAssetType::AT_NONE;
    }

    std::string text_extension(const LLViewerInventoryItem* item)
    {
        if (item->getType() != LLAssetType::AT_LSL_TEXT)
        {
            return ".txt";
        }
        return (item->getFlags() & LLInventoryItemFlags::II_FLAGS_SUBTYPE_MASK) == SST_LUA ? ".luau" : ".lsl";
    }

    LLSD upload_text_file(const LLSD& args, LLAssetType::EType type)
    {
        const std::string path = existing_file(args["path"]);
        const LLUUID object_id = args["object_id"].asUUID();
        const LLUUID folder_id = object_id.isNull() ? inventoryFolder(args, "folder_id", type) : LLUUID::null;
        return createText(object_id, folder_id, type, name_for(args, path), readFile(path, MAX_TEXT_FILE), is_lua(lower_extension(path)), true);
    }

    struct TextFile
    {
        std::string path;
        std::vector<std::string> folders; // from the chosen folder down
        std::string name;
        LLAssetType::EType type;
    };

    // Scripts and notecards in a folder on the computer, without following links.
    std::vector<TextFile> text_files(const std::string& folder)
    {
        namespace fs = std::filesystem;
        std::vector<TextFile> files;
        std::error_code error;
        const fs::path base = fsyspath(folder);
        fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, error);
        if (error)
        {
            fail("The folder " + folder + " could not be read.");
        }
        for (; it != fs::recursive_directory_iterator(); it.increment(error))
        {
            if (error)
            {
                fail("The folder " + folder + " could not be read completely.");
            }
            const std::string file = fsyspath(it->path()).string();
            const std::string name = fsyspath(it->path().filename()).string();
            if (it->is_symlink(error) || name[0] == '.')
            {
                if (it->is_directory(error))
                {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!it->is_regular_file(error) || text_type(file) == LLAssetType::AT_NONE)
            {
                continue;
            }
            TextFile found{ file, {}, gDirUtilp->getBaseFileName(file, true), text_type(file) };
            for (const fs::path& part : fs::relative(it->path().parent_path(), base, error))
            {
                if (part != ".")
                {
                    found.folders.push_back(fsyspath(part).string());
                }
            }
            files.push_back(found);
            if ((S32)files.size() > MAX_FILES)
            {
                fail(llformat("This folder has more than %d scripts and notecards. Choose a smaller one.", MAX_FILES));
            }
        }
        return files;
    }

    LLUUID subfolder(const LLUUID& parent, const std::string& name)
    {
        LLInventoryModel::cat_array_t* folders = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        gInventory.getDirectDescendentsOf(parent, folders, items);
        if (folders)
        {
            for (const auto& folder : *folders)
            {
                if (folder->getName() == name)
                {
                    return folder->getUUID();
                }
            }
        }
        return callTool("create_folder", llsd::map("name", name, "parent_id", parent))["folder_id"].asUUID();
    }

    LLUUID folder_for(LLUUID folder, const TextFile& file)
    {
        for (const std::string& name : file.folders)
        {
            folder = subfolder(folder, name);
        }
        return folder;
    }

    // One failing file must not stop the others.
    void attempt(const JobPtr& job, const std::string& what, const std::function<void()>& work)
    {
        try
        {
            work();
        }
        catch (const Error& e)
        {
            job->problems.append(what + ": " + e.what());
        }
        ++job->done;
    }

    std::string existing_directory(const LLSD& path)
    {
        const std::string folder = allowedPath(path.asString());
        if (!LLFile::isdir(folder))
        {
            fail("There is no folder " + folder + ".");
        }
        return folder;
    }

    LLSD upload_folder(const LLSD& args)
    {
        const std::string path = existing_directory(args["path"]);
        const std::vector<TextFile> files = text_files(path);
        if (files.empty())
        {
            fail("This folder has no .lsl, .luau, .txt or .md files.");
        }
        const LLUUID parent = args.has("folder_id") ? inventoryFolder(args, "folder_id", LLAssetType::AT_NONE) : gInventory.getRootFolderID();
        const LLUUID folder = callTool("create_folder", llsd::map("name", gDirUtilp->getBaseFileName(path), "parent_id", parent))["folder_id"].asUUID();
        LLSD result = startJob("Uploading " + path, (S32)files.size(), [files, folder](JobPtr job)
        {
            for (const TextFile& file : files)
            {
                if (job->cancelled)
                {
                    return;
                }
                attempt(job, file.path, [&]
                {
                    createText(LLUUID::null, folder_for(folder, file), file.type, file.name, readFile(file.path, MAX_TEXT_FILE), is_lua(lower_extension(file.path)), true);
                });
            }
        });
        result["folder_id"] = folder;
        return result;
    }

    // ---- Uploads that may cost L$ ----

    class Upload : public LLNewFileResourceUploadInfo
    {
    public:
        Upload(const std::string& path, const std::string& name, LLInventoryType::EType type, const char* permissions, S32 cost, const LLUUID& folder, AnswerPtr answer)
            : LLNewFileResourceUploadInfo(path, name, name, 0, LLFolderType::FT_NONE, type, LLFloaterPerms::getNextOwnerPerms(permissions),
                  LLFloaterPerms::getGroupPerms(permissions), LLFloaterPerms::getEveryonePerms(permissions), cost, folder, false),
              mAnswer(answer)
        {
        }
        LLUUID finishUpload(LLSD& result) override
        {
            const LLUUID item_id = LLNewFileResourceUploadInfo::finishUpload(result);
            mAnswer->set(llsd::map("item_id", item_id, "asset_id", result["new_asset"], "price", result["upload_price"]));
            return item_id;
        }
        bool failedUpload(LLSD&, std::string& reason) override
        {
            mAnswer->set(llsd::map("message", reason.empty() ? std::string("No reason was given.") : reason));
            return true;
        }
        bool showUploadDialog() const override
        {
            return false;
        }

    private:
        AnswerPtr mAnswer;
    };

    S32 upload_cost(const std::string& path)
    {
        S32 cost = 0, files = 0, bvh = 0, large = 0;
        if (!get_bulk_upload_expected_cost({ path }, true, cost, files, bvh, large))
        {
            fail("Firestorm can't read this file.");
        }
        return cost;
    }

    LLSD upload_file(const LLSD& args, LLAssetType::EType type, LLInventoryType::EType inventory_type, const char* permissions, const std::set<std::string>& extensions)
    {
        const std::string path = existing_file(args["path"]);
        if (!extensions.count(lower_extension(path)))
        {
            std::string list;
            for (const std::string& each : extensions)
            {
                list += (list.empty() ? "." : ", .") + each;
            }
            fail("This tool takes " + list + " files.");
        }
        // Firestorm stops working on an empty animation file, so never pass one on.
        std::error_code error;
        const auto size = std::filesystem::file_size(fsyspath(path), error);
        if (error || size == 0 || size > 64 * 1024 * 1024)
        {
            fail("This file is empty or too big.");
        }
        if (region()->getCapability("NewFileAgentInventory").empty())
        {
            fail("This region does not accept uploads.");
        }
        const S32 cost = upload_cost(path);
        if (cost > args["cost"].asInteger())
        {
            fail(llformat("This upload costs L$%d, which is more than you were told.", cost));
        }
        if (gStatusBar && cost > gStatusBar->getBalance())
        {
            fail(llformat("This upload costs L$%d, and you have L$%d.", cost, gStatusBar->getBalance()));
        }
        std::string name = name_for(args, path);
        LLStringUtil::replaceNonstandardASCII(name, '?');
        LLInventoryObject::correctInventoryName(name);
        const LLUUID folder = inventoryFolder(args, "folder_id", type);
        spend(cost);
        AnswerPtr answer = std::make_shared<Answer>();
        auto upload = std::make_shared<Upload>(path, name, inventory_type, permissions, cost, folder, answer);
        if (type == LLAssetType::AT_TEXTURE)
        {
            upload->setMaxImageSize((U32)llmax(gSavedSettings.getS32("max_texture_dimension_X"), gSavedSettings.getS32("max_texture_dimension_Y")));
        }
        LLResourceUploadInfo::ptr_t info = upload;
        upload_new_resource(info);
        LLSD result = waitFor(answer, UPLOAD_TIMEOUT, "Uploading " + name + " (check your inventory and balance before trying again)");
        if (result.has("message"))
        {
            fail("The upload failed. " + result["message"].asString());
        }
        result["name"] = name;
        return result;
    }

    LLSD get_upload_cost()
    {
        const LLAgentBenefits& benefits = LLAgentBenefitsMgr::current();
        const S32 most = gSavedSettings.getS32("FSMCPDailyLimit");
        return llsd::map("texture", benefits.getTextureUploadCost(), "texture_over_1024", benefits.getTextureUploadCost(2048, 2048),
            "sound", benefits.getSoundUploadCost(), "animation", benefits.getAnimationUploadCost(), "script", 0, "notecard", 0,
            "balance", gStatusBar ? gStatusBar->getBalance() : 0, "daily_limit", most, "left_today", llmax(0, most - spentToday()),
            "asks_above", gSavedSettings.getS32("FSMCPAskAbove"));
    }

    LLSD waiting(const std::string& window, const LLSD& key = LLSD())
    {
        return llsd::map("waiting_for_user", true, "window", windowOpened(window, key), "note", "The window is open. Nothing is uploaded, created or saved until the user presses its button.");
    }

    LLSD upload_mesh(const LLSD& args)
    {
        const std::string path = existing_file(args["path"]);
        const std::string extension = lower_extension(path);
        if (extension != "dae" && extension != "gltf" && extension != "glb")
        {
            fail("Mesh files end in .dae, .gltf or .glb.");
        }
        LLFloaterModelPreview* window = LLFloaterReg::getTypedInstance<LLFloaterModelPreview>("upload_model");
        if (!window || window->isModelLoading())
        {
            fail("The mesh upload window is busy with another model.");
        }
        window->openFloater();
        window->loadModel(LLModel::LOD_HIGH, path);
        return waiting("upload_model");
    }

    LLSD upload_pbr_material(const LLSD& args)
    {
        const std::string path = existing_file(args["path"]);
        const std::string extension = lower_extension(path);
        if (extension != "gltf" && extension != "glb")
        {
            fail("Material files end in .gltf or .glb.");
        }
        LLMaterialEditor::loadMaterialFromFile(path);
        return waiting("material_editor");
    }

    // ---- Objects ----

    LLSD check_export(const LLSD& args)
    {
        const LLUUID root_id = rootObject(args)->getID();
        const Selecting selecting({ root_id }, false); // the export checks read the selection
        LLSD parts = LLSD::emptyArray();
        bool all_oxp = true, all_dae = true;
        S32 link = 0;
        for (LLViewerObject* object : linkset(objectById(root_id)))
        {
            ++link;
            LLSelectNode* node = LLSelectMgr::getInstance()->getSelection()->findNode(object);
            const bool oxp = node && node->mValid && FSExportPermsCheck::canExportNode(node, false);
            const bool dae = node && node->mValid && FSExportPermsCheck::canExportNode(node, true);
            all_oxp = all_oxp && oxp;
            all_dae = all_dae && dae;
            if (oxp && dae)
            {
                continue;
            }
            std::string reason = "This part did not load.";
            if (node && node->mValid)
            {
                reason = !object->permYouOwner() ? "You don't own it."
                       : node->mPermissions->getCreator() != gAgentID ? "You did not create it."
                       : object->isMesh() && !oxp && dae ? "Mesh can only be exported as Collada."
                       : "You did not create its mesh or sculpt map.";
            }
            parts.append(llsd::map("link", link, "name", node ? node->mName : std::string(), "oxp", oxp, "dae", dae, "why", reason));
        }
        return llsd::map("parts", link, "everything_to_oxp", all_oxp, "everything_to_dae", all_dae, "blocked", parts);
    }

    LLSD open_export(const LLSD& args, const std::string& window)
    {
        LLViewerObject* root = rootObject(args);
        LLSelectMgr::getInstance()->deselectAll();
        LLSelectMgr::getInstance()->selectObjectAndFamily(root);
        const LLUUID id = root->getID();
        if (!waitUntil(15.f, [id]
        {
            LLViewerObject* object = gObjectList.findObject(id);
            LLSelectNode* node = object ? LLSelectMgr::getInstance()->getSelection()->findNode(object) : nullptr;
            return node && node->mValid;
        }))
        {
            fail("Second Life did not send this object's details.");
        }
        LLFloaterReg::showInstance(window);
        return waiting(window);
    }

    LLSD read_export_file(const LLSD& args)
    {
        const std::string path = existing_file(args["path"]);
        std::error_code error;
        const S64 size = (S64)std::filesystem::file_size(fsyspath(path), error);
        if (error || size > MAX_OXP_FILE)
        {
            fail("This file is too big.");
        }
        llifstream in(path.c_str(), std::ios_base::in | std::ios_base::binary);
        LLSD manifest;
        if (!in.is_open() || LLUZipHelper::unzip_llsd(manifest, in, (S32)size) != LLUZipHelper::ZR_OK || !manifest.has("linkset"))
        {
            fail("This is not a Firestorm .oxp export.");
        }
        LLSD objects = LLSD::emptyArray();
        for (const LLSD& linked : llsd::inArray(manifest["linkset"]))
        {
            const LLSD& root = manifest["prim"][linked[0].asString()];
            objects.append(llsd::map("name", root["name"], "parts", (S32)linked.size(), "creator", root["creator_name"]["display_name"]));
        }
        std::map<std::string, S32> types;
        for (const auto& [id, asset] : llsd::inMap(manifest["asset"]))
        {
            ++types[asset["type"].asString()];
        }
        LLSD assets = LLSD::emptyMap();
        for (const auto& [type, count] : types)
        {
            assets[type] = count;
        }
        return llsd::map("client", manifest["client"], "created", manifest["creation_date"], "author", manifest["author"], "grid", manifest["grid"],
                         "objects", objects, "assets", assets);
    }

    // ---- Saving to the computer ----

    LLSD export_texture(const LLSD& args)
    {
        std::string path = allowedPath(args["path"].asString());
        if (lower_extension(path) != "png")
        {
            fail("The file name must end in .png.");
        }
        require_new_file(path);
        const LLPointer<LLViewerInventoryItem> item = inventoryItem(args["item_id"].asUUID());
        if (item->getType() != LLAssetType::AT_TEXTURE)
        {
            fail(item->getName() + " is not a texture.");
        }
        if (!fullPermission(item->getPermissions()))
        {
            fail("You need full permission on " + item->getName() + " to export it.");
        }
        saveTexture(item->getAssetUUID(), path);
        return llsd::map("path", path);
    }

    LLSD export_text(const LLSD& args, LLAssetType::EType type)
    {
        const std::string path = allowedPath(args["path"].asString());
        require_new_file(path);
        const LLPointer<LLViewerInventoryItem> item = anyItem(args);
        if (item->getType() != type)
        {
            fail(item->getName() + (type == LLAssetType::AT_NOTECARD ? " is not a notecard." : " is not a script."));
        }
        writeFile(path, readText(args["object_id"].asUUID(), item));
        return llsd::map("path", path);
    }

    // The folder names between a folder and an item inside it.
    std::vector<std::string> folders_between(const LLUUID& top, const LLUUID& item_id)
    {
        std::vector<std::string> names;
        const LLInventoryObject* object = gInventory.getObject(item_id);
        for (LLUUID id = object ? object->getParentUUID() : LLUUID::null; id.notNull() && id != top;)
        {
            const LLInventoryCategory* folder = gInventory.getCategory(id);
            if (!folder)
            {
                break;
            }
            names.insert(names.begin(), folder->getName());
            id = folder->getParentUUID();
        }
        return names;
    }

    // Makes the folders and returns the full path for a file in them.
    std::string path_in(const std::string& base, const std::vector<std::string>& folders, const std::string& file)
    {
        std::filesystem::path path = fsyspath(base);
        for (const std::string& folder : folders)
        {
            path /= fsyspath(safeFileName(folder));
        }
        std::error_code error;
        std::filesystem::create_directories(path, error);
        path /= fsyspath(safeFileName(file));
        return allowedPath(fsyspath(path).string());
    }

    std::string unused(std::set<std::string>& used, const std::string& base, const std::vector<std::string>& folders, const std::string& name, const std::string& extension)
    {
        std::string path = path_in(base, folders, name + extension);
        for (S32 copy = 2; !used.insert(utf8str_tolower(path)).second || gDirUtilp->fileExists(path); ++copy)
        {
            path = path_in(base, folders, llformat("%s (%d)", name.c_str(), copy) + extension);
        }
        return path;
    }

    LLSD export_items(const LLSD& args, bool contents)
    {
        // The folder may be new, but the one around it must be allowed.
        const std::string path = allowedPath(args["path"].asString());
        if (gDirUtilp->fileExists(path) && !LLFile::isdir(path))
        {
            fail(path + " is a file. Give a folder.");
        }
        std::error_code error;
        std::filesystem::create_directories(fsyspath(path), error);
        if (error)
        {
            fail("The folder " + path + " could not be created.");
        }
        const LLUUID object_id = contents ? part(args)->getID() : LLUUID::null;
        LLUUID folder_id;
        std::vector<LLPointer<LLViewerInventoryItem>> items;
        if (contents)
        {
            items = objectContents(object_id);
        }
        else
        {
            folder_id = inventoryFolder(args, "folder_id", LLAssetType::AT_NONE);
            loadFolder(folder_id);
            LLInventoryModel::cat_array_t folders;
            LLInventoryModel::item_array_t found;
            gInventory.collectDescendents(folder_id, folders, found, LLInventoryModel::EXCLUDE_TRASH);
            for (const auto& item : found)
            {
                if (!item->getIsLinkType())
                {
                    items.push_back(item);
                }
            }
        }
        items.erase(std::remove_if(items.begin(), items.end(), [contents](const auto& item)
        {
            const LLAssetType::EType type = item->getType();
            const bool text = type == LLAssetType::AT_LSL_TEXT || type == LLAssetType::AT_NOTECARD;
            return !(text || (!contents && (type == LLAssetType::AT_TEXTURE || type == LLAssetType::AT_SETTINGS)));
        }), items.end());
        return startJob("Saving to " + path, (S32)items.size(), [items, object_id, folder_id, path](JobPtr job)
        {
            std::set<std::string> used;
            for (const auto& item : items)
            {
                if (job->cancelled)
                {
                    return;
                }
                attempt(job, item->getName(), [&]
                {
                    const std::vector<std::string> folders = object_id.isNull() ? folders_between(folder_id, item->getUUID()) : std::vector<std::string>();
                    switch (item->getType())
                    {
                        case LLAssetType::AT_TEXTURE:
                            callTool("export_texture", llsd::map("item_id", item->getUUID(), "path", unused(used, path, folders, item->getName(), ".png")));
                            break;
                        case LLAssetType::AT_SETTINGS:
                            callTool("export_eep_xml", llsd::map("item_id", item->getUUID(), "path", unused(used, path, folders, item->getName(), ".xml")));
                            break;
                        default:
                        {
                            const std::string text = readText(object_id, item);
                            writeFile(unused(used, path, folders, item->getName(), text_extension(item)), text);
                        }
                    }
                });
            }
        });
    }

    // ---- Sync ----

    // Matches items and files by folder, name and kind. Nothing is deleted on either side.
    std::string sync_key(const std::vector<std::string>& folders, const std::string& name, LLAssetType::EType type)
    {
        std::string key = type == LLAssetType::AT_NOTECARD ? "n:" : "s:";
        for (const std::string& folder : folders)
        {
            key += safeFileName(folder) + "/";
        }
        return utf8str_tolower(key + safeFileName(name));
    }

    std::string same_lines(std::string text)
    {
        LLStringUtil::replaceString(text, "\r\n", "\n");
        return text;
    }

    LLSD sync_folder(const LLSD& args)
    {
        const std::string path = existing_directory(args["path"]);
        const bool upload = args["direction"].asString() == "to_second_life";
        const LLUUID object_id = args["object_id"].asUUID();
        const LLUUID folder_id = object_id.isNull() ? inventoryFolder(args, "folder_id", LLAssetType::AT_NONE) : LLUUID::null;
        if (args.has("object_id") == args.has("folder_id"))
        {
            fail("Give folder_id or object_id, one of them.");
        }
        struct Pair
        {
            std::string name;
            std::vector<std::string> folders;
            LLPointer<LLViewerInventoryItem> item;
            std::string path;
            LLAssetType::EType type = LLAssetType::AT_NONE;
            bool unclear = false;
        };
        std::map<std::string, Pair> pairs;
        for (const TextItem& text : textItems(args))
        {
            const std::vector<std::string> folders = object_id.isNull() ? folders_between(folder_id, text.item->getUUID()) : std::vector<std::string>();
            Pair& pair = pairs[sync_key(folders, text.item->getName(), text.item->getType())];
            pair.unclear = pair.item.notNull();
            pair.name = text.item->getName();
            pair.folders = folders;
            pair.item = text.item;
            pair.type = text.item->getType();
        }
        for (const TextFile& file : text_files(path))
        {
            if (object_id.notNull() && !file.folders.empty())
            {
                continue; // objects have no folders
            }
            Pair& pair = pairs[sync_key(file.folders, file.name, file.type)];
            pair.unclear = pair.unclear || !pair.path.empty();
            pair.path = file.path;
            pair.type = file.type;
            if (pair.item.isNull())
            {
                pair.name = file.name;
                pair.folders = file.folders;
            }
        }
        std::vector<Pair> work;
        for (const auto& [key, pair] : pairs)
        {
            if (upload ? !pair.path.empty() : pair.item.notNull())
            {
                work.push_back(pair);
            }
        }
        return startJob("Syncing " + path, (S32)work.size(), [work, upload, object_id, folder_id, path](JobPtr job)
        {
            for (const Pair& pair : work)
            {
                if (job->cancelled)
                {
                    return;
                }
                attempt(job, pair.name, [&]
                {
                    if (pair.unclear)
                    {
                        fail("Skipped, because more than one has this name.");
                    }
                    const std::string now = pair.item.notNull() ? readText(object_id, pair.item) : std::string();
                    const std::string file = pair.path.empty() ? std::string() : readFile(pair.path, MAX_TEXT_FILE);
                    if (pair.item.notNull() && !pair.path.empty() && same_lines(now) == same_lines(file))
                    {
                        return;
                    }
                    if (!upload)
                    {
                        writeFile(pair.path.empty() ? path_in(path, pair.folders, pair.name + text_extension(pair.item)) : pair.path, now);
                    }
                    else if (pair.item.notNull())
                    {
                        const LLSD saved = saveText(object_id, pair.item->getUUID(), file);
                        if (saved.has("errors") && saved["errors"].size() > 0)
                        {
                            fail("Saved, but it does not compile.");
                        }
                    }
                    else
                    {
                        const TextFile described{ pair.path, pair.folders, pair.name, pair.type };
                        createText(object_id, object_id.isNull() ? folder_for(folder_id, described) : LLUUID::null, pair.type, pair.name, file,
                                   is_lua(lower_extension(pair.path)), true);
                    }
                });
            }
        });
    }

    // ---- UUID report ----

    std::string csv(std::string value)
    {
        // A leading sign would make a spreadsheet run the name as a formula.
        if (!value.empty() && std::string("=+-@").find(value[0]) != std::string::npos)
        {
            value = "'" + value;
        }
        LLStringUtil::replaceString(value, "\"", "\"\"");
        return "\"" + value + "\"";
    }

    LLSD export_uuid_report(const LLSD& args)
    {
        const std::string path = allowedPath(args["path"].asString());
        if (lower_extension(path) != "csv")
        {
            fail("The file name must end in .csv.");
        }
        require_new_file(path);
        std::vector<LLPointer<LLViewerInventoryItem>> items;
        LLUUID folder_id;
        if (args.has("object_id"))
        {
            items = objectContents(args["object_id"].asUUID());
        }
        else if (args.has("folder_id"))
        {
            folder_id = inventoryFolder(args, "folder_id", LLAssetType::AT_NONE);
            loadFolder(folder_id);
            LLInventoryModel::cat_array_t folders;
            LLInventoryModel::item_array_t found;
            gInventory.collectDescendents(folder_id, folders, found, LLInventoryModel::EXCLUDE_TRASH);
            items.assign(found.begin(), found.end());
        }
        else
        {
            fail("Give a folder_id or an object_id.");
        }
        std::string text = "Name,Type,Folder,Item UUID,Asset UUID\n";
        S32 hidden = 0;
        for (const auto& item : items)
        {
            std::string folder;
            for (const std::string& name : folder_id.notNull() ? folders_between(folder_id, item->getUUID()) : std::vector<std::string>())
            {
                folder += (folder.empty() ? "" : "/") + name;
            }
            const LLUUID asset = visibleAsset(item);
            hidden += asset.isNull() ? 1 : 0;
            text += csv(item->getName()) + "," + LLAssetType::lookup(item->getType()) + "," + csv(folder) + "," + item->getUUID().asString() + ","
                  + (asset.isNull() ? std::string() : asset.asString()) + "\n";
        }
        writeFile(path, text);
        return llsd::map("path", path, "items", (S32)items.size(), "without_asset_uuid", hidden);
    }
}

void FSMCPTools::registerTransferTools(Registry& tools)
{
    tools["upload_script"] = [](const LLSD& args) { return upload_text_file(args, LLAssetType::AT_LSL_TEXT); };
    tools["upload_notecard"] = [](const LLSD& args) { return upload_text_file(args, LLAssetType::AT_NOTECARD); };
    tools["upload_folder"] = upload_folder;
    tools["upload_texture"] = [](const LLSD& args)
    {
        return upload_file(args, LLAssetType::AT_TEXTURE, LLInventoryType::IT_TEXTURE, "Uploads", { "png", "jpg", "jpeg", "tga", "bmp" });
    };
    tools["upload_sound"] = [](const LLSD& args) { return upload_file(args, LLAssetType::AT_SOUND, LLInventoryType::IT_SOUND, "Uploads", { "wav" }); };
    tools["upload_animation"] = [](const LLSD& args)
    {
        return upload_file(args, LLAssetType::AT_ANIMATION, LLInventoryType::IT_ANIMATION, "Uploads", { "anim" });
    };
    tools["upload_pbr_material"] = upload_pbr_material;
    tools["upload_mesh"] = upload_mesh;
    tools["get_upload_cost"] = [](const LLSD&) { return get_upload_cost(); };

    tools["check_export"] = check_export;
    tools["export_object"] = [](const LLSD& args) { return open_export(args, "fs_export"); };
    tools["export_object_dae"] = [](const LLSD& args) { return open_export(args, "export_collada"); };
    tools["read_export_file"] = read_export_file;
    tools["import_object"] = [](const LLSD& args)
    {
        const std::string path = existing_file(args["path"]);
        if (lower_extension(path) != "oxp")
        {
            fail("Object exports end in .oxp.");
        }
        LLFloaterReg::showInstance("fs_import", LLSD(path));
        return waiting("fs_import", LLSD(path));
    };
    tools["preview_local_mesh"] = [](const LLSD&)
    {
        LLFloaterReg::showInstance("local_mesh_floater");
        return llsd::map("window", windowOpened("local_mesh_floater"));
    };
    tools["export_texture"] = export_texture;
    tools["export_script"] = [](const LLSD& args) { return export_text(args, LLAssetType::AT_LSL_TEXT); };
    tools["export_notecard"] = [](const LLSD& args) { return export_text(args, LLAssetType::AT_NOTECARD); };
    tools["export_folder"] = [](const LLSD& args) { return export_items(args, false); };
    tools["export_object_contents"] = [](const LLSD& args) { return export_items(args, true); };
    tools["sync_folder"] = sync_folder;
    tools["get_job_status"] = [](const LLSD& args) { return jobStatus(args["job_id"].asUUID()); };
    tools["cancel_job"] = [](const LLSD& args)
    {
        cancelJob(args["job_id"].asUUID());
        return LLSD();
    };
    tools["export_uuid_report"] = export_uuid_report;
}
