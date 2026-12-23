/**
 * @file fsdownloadtopc.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsdownloadtopc.h"

#include "llagent.h"
#include "llassetstorage.h"
#include "llcoros.h"
#include "lldir.h"
#include "lldirpicker.h"
#include "lleventcoro.h"
#include "llfile.h"
#include "llfilesystem.h"
#include "llimagepng.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llnotecard.h"
#include "llnotificationsutil.h"
#include "llsdserialize.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llviewertexture.h"
#include "llviewertexturelist.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <vector>

namespace
{
    constexpr F32    FETCH_TIMEOUT = 20.f;      // seconds to wait for folder or object contents
    constexpr F32    ASSET_TIMEOUT = 30.f;      // seconds to wait for one asset
    constexpr F32    TEXTURE_TIMEOUT = 60.f;    // textures arrive in steps, give them longer
    constexpr F32    POLL_INTERVAL = 0.1f;
    constexpr size_t MAX_NAME_LENGTH = 80;
    constexpr size_t MAX_LISTED_FAILURES = 10;

    bool sBusy = false;

    // Sub folder name and file extension for each asset type that can be saved.
    struct TypeInfo
    {
        const char* folder;
        const char* extension;
    };

    const TypeInfo* download_type_info(LLAssetType::EType type)
    {
        static const std::map<LLAssetType::EType, TypeInfo> types =
        {
            { LLAssetType::AT_TEXTURE,   { "Textures",   ".png" } },
            { LLAssetType::AT_SOUND,     { "Sounds",     ".ogg" } },
            { LLAssetType::AT_ANIMATION, { "Animations", ".anim" } },
            { LLAssetType::AT_LSL_TEXT,  { "Scripts",    ".lsl" } },
            { LLAssetType::AT_NOTECARD,  { "Notecards",  ".txt" } },
            { LLAssetType::AT_GESTURE,   { "Gestures",   ".gesture" } },
            { LLAssetType::AT_LANDMARK,  { "Landmarks",  ".landmark" } },
            { LLAssetType::AT_CLOTHING,  { "Clothing",   ".wearable" } },
            { LLAssetType::AT_BODYPART,  { "Body Parts", ".wearable" } },
            { LLAssetType::AT_MATERIAL,  { "Materials",  ".gltf" } },
            { LLAssetType::AT_SETTINGS,  { "Settings",   ".settings" } },
        };
        auto it = types.find(type);
        return it == types.end() ? nullptr : &it->second;
    }

    // Windows refuses these characters in file names; other systems accept the result too.
    std::string safe_name(const std::string& name)
    {
        std::string result;
        for (char c : name)
        {
            const unsigned char uc = (unsigned char)c;
            if (uc < 32 || std::string("<>:\"/\\|?*").find(c) != std::string::npos)
            {
                result += '_';
            }
            else
            {
                result += c;
            }
        }
        LLStringUtil::trim(result);
        if (result.size() > MAX_NAME_LENGTH)
        {
            result.resize(MAX_NAME_LENGTH);
            // Don't leave half of a UTF-8 character behind.
            while (!result.empty() && ((unsigned char)result.back() & 0xC0) == 0x80)
            {
                result.pop_back();
            }
            if (!result.empty() && ((unsigned char)result.back() & 0x80))
            {
                result.pop_back();
            }
        }
        while (!result.empty() && (result.back() == '.' || result.back() == ' '))
        {
            result.pop_back(); // Windows drops trailing dots and spaces
        }
        return result.empty() ? std::string("Unnamed") : result;
    }

    std::string last4(const LLUUID& id)
    {
        const std::string text = id.asString();
        return text.substr(text.size() - 4);
    }

    // One folder written on disk: an inventory folder, or an object.
    struct Source
    {
        LLUUID      id;
        std::string name;
        LLUUID      task_id;    // the object, for object contents
        std::vector<LLPointer<LLViewerInventoryItem>> items;
    };

    struct Job
    {
        std::string                                 dest;
        std::map<std::string, std::set<std::string>> used_names;   // directory -> lower case file names
        S32                                         saved = 0;
        std::vector<std::string>                    failed;
    };

    struct Pending
    {
        bool        done = false;
        bool        abandoned = false;
        bool        ok = false;
        LLUUID      asset_id;
    };

    bool wait_for(const std::shared_ptr<Pending>& pending, F32 timeout)
    {
        for (F32 waited = 0.f; waited < timeout && !pending->done; waited += POLL_INTERVAL)
        {
            llcoro::suspendUntilTimeout(POLL_INTERVAL);
        }
        if (!pending->done)
        {
            pending->abandoned = true;
            return false;
        }
        return pending->ok;
    }

    bool write_file(const std::string& path, const char* data, size_t size)
    {
        llofstream out(path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            LL_WARNS("DownloadToPC") << "Could not open " << path << " for writing" << LL_ENDL;
            return false;
        }
        out.write(data, size);
        out.close();
        return !out.fail();
    }

    // ---- Textures: decoded by the texture pipeline and saved as PNG ----

    struct TextureRequest
    {
        std::shared_ptr<Pending> pending;
        std::string              path;
    };

    void on_texture_loaded(bool success, LLViewerFetchedTexture* src_vi, LLImageRaw* src, LLImageRaw* aux_src,
                           S32 discard_level, bool final, void* userdata)
    {
        if (!final || !userdata)
        {
            return; // a lower resolution step; wait for the full image
        }
        TextureRequest* request = static_cast<TextureRequest*>(userdata);
        if (!request->pending->abandoned)
        {
            bool ok = false;
            if (success && src && src->getData())
            {
                LLPointer<LLImagePNG> png = new LLImagePNG();
                if (png->encode(src, 0.f))
                {
                    ok = write_file(request->path, (const char*)png->getData(), (size_t)png->getDataSize());
                }
            }
            request->pending->ok = ok;
            request->pending->done = true;
        }
        delete request;
    }

    bool save_texture(const LLUUID& asset_id, const std::string& path)
    {
        if (asset_id.isNull())
        {
            return false;
        }
        auto pending = std::make_shared<Pending>();
        LLViewerFetchedTexture* image = LLViewerTextureManager::getFetchedTexture(asset_id, FTT_DEFAULT, MIPMAP_TRUE);
        if (!image)
        {
            return false;
        }
        image->setBoostLevel(LLViewerTexture::BOOST_MAX_LEVEL);
        image->forceToSaveRawImage(0);
        image->setLoadedCallback(on_texture_loaded, 0, true, false, new TextureRequest{ pending, path }, nullptr);
        return wait_for(pending, TEXTURE_TIMEOUT);
    }

    // ---- Every other asset type: fetched as a file ----

    bool load_asset(const Source& source, const LLViewerInventoryItem* item, std::string& data)
    {
        const LLAssetType::EType type = item->getType();
        auto pending = std::make_shared<Pending>();
        auto callback = [pending](const LLUUID& asset_id, LLAssetType::EType, void*, S32 status, LLExtStat)
        {
            pending->asset_id = asset_id;
            pending->ok = (status == 0);
            pending->done = true;
        };

        // Scripts and notecards must be asked for through the item, so the region
        // can check permissions; so must anything whose asset UUID is hidden.
        if (type == LLAssetType::AT_LSL_TEXT || type == LLAssetType::AT_NOTECARD || item->getAssetUUID().isNull())
        {
            LLHost host;
            if (source.task_id.notNull())
            {
                LLViewerObject* object = gObjectList.findObject(source.task_id);
                if (!object || !object->getRegion())
                {
                    return false;
                }
                host = object->getRegion()->getHost();
            }
            gAssetStorage->getInvItemAsset(host, gAgentID, gAgentSessionID, item->getPermissions().getOwner(),
                source.task_id, item->getUUID(), item->getAssetUUID(), type, callback, nullptr, true);
        }
        else
        {
            gAssetStorage->getAssetData(item->getAssetUUID(), type, callback, nullptr, true);
        }

        if (!wait_for(pending, ASSET_TIMEOUT))
        {
            return false;
        }
        LLFileSystem file(pending->asset_id, type, LLFileSystem::READ);
        const S32 size = file.getSize();
        if (size <= 0)
        {
            return false;
        }
        data.assign((size_t)size, '\0');
        return file.read((U8*)data.data(), size);
    }

    // Turns the asset into the file people expect: plain text for scripts and
    // notecards, the glTF JSON for materials, the asset itself for everything else.
    std::string file_contents(LLAssetType::EType type, std::string data)
    {
        switch (type)
        {
            case LLAssetType::AT_LSL_TEXT:
                data.resize(strnlen(data.c_str(), data.size()));
                return data;
            case LLAssetType::AT_NOTECARD:
            {
                LLNotecard notecard(LLNotecard::MAX_SIZE);
                std::istringstream in(data);
                if (notecard.importStream(in))
                {
                    return notecard.getText();
                }
                return data;
            }
            case LLAssetType::AT_MATERIAL:
            {
                LLSD asset;
                std::istringstream in(data);
                if (LLSDSerialize::deserialize(asset, in, data.size()) && asset.has("data") && asset["data"].isString())
                {
                    return asset["data"].asString();
                }
                return data;
            }
            default:
                return data;
        }
    }

    // Picks a file name in the directory that isn't taken yet: "Name.ext", "Name (2).ext"...
    std::string unique_path(Job& job, const std::string& dir, const std::string& name, const std::string& extension)
    {
        std::set<std::string>& used = job.used_names[dir];
        std::string base = safe_name(name);
        std::string file_name = base + extension;
        for (S32 n = 2; used.count(utf8str_tolower(file_name)); ++n)
        {
            file_name = base + " (" + std::to_string(n) + ")" + extension;
        }
        used.insert(utf8str_tolower(file_name));
        return dir + gDirUtilp->getDirDelimiter() + file_name;
    }

    bool make_dir(const std::string& path)
    {
        return LLFile::mkdir(path) == 0;
    }

    void save_source(Job& job, const Source& source)
    {
        if (source.items.empty())
        {
            return;
        }
        const std::string root = job.dest + gDirUtilp->getDirDelimiter()
            + safe_name(source.name) + " - " + source.id.asString();
        if (!make_dir(root))
        {
            for (const auto& item : source.items)
            {
                job.failed.push_back(item->getName());
            }
            return;
        }

        for (const LLPointer<LLViewerInventoryItem>& item : source.items)
        {
            const LLAssetType::EType type = item->getType();
            const TypeInfo* info = download_type_info(type);
            if (!info)
            {
                continue;
            }
            const std::string dir = root + gDirUtilp->getDirDelimiter() + info->folder + "-" + last4(source.id);
            bool ok = make_dir(dir);
            if (ok)
            {
                std::string extension = info->extension;
                std::string data;
                if (type == LLAssetType::AT_TEXTURE)
                {
                    ok = save_texture(item->getAssetUUID(), unique_path(job, dir, item->getName(), extension));
                }
                else if (load_asset(source, item, data))
                {
                    const std::string contents = file_contents(type, data);
                    if (type == LLAssetType::AT_MATERIAL && contents == data)
                    {
                        extension = ".material"; // not glTF after all; keep the asset as it is
                    }
                    const std::string path = unique_path(job, dir, item->getName(), extension);
                    ok = write_file(path, contents.data(), contents.size());
                }
                else
                {
                    ok = false;
                }
            }
            if (ok)
            {
                ++job.saved;
            }
            else
            {
                job.failed.push_back(item->getName());
            }
        }
    }

    void report(const Job& job, S32 total)
    {
        LLSD args;
        args["COUNT"] = job.saved;
        args["TOTAL"] = total;
        args["PATH"] = job.dest;
        if (job.failed.empty())
        {
            LLNotificationsUtil::add("FSDownloadToPCDone", args);
            return;
        }
        std::string failed;
        for (size_t i = 0; i < job.failed.size() && i < MAX_LISTED_FAILURES; ++i)
        {
            failed += "\n" + job.failed[i];
        }
        if (job.failed.size() > MAX_LISTED_FAILURES)
        {
            failed += "\n...";
        }
        args["FAILED"] = failed;
        LLNotificationsUtil::add("FSDownloadToPCFailed", args);
    }

    void run_job(const std::string& dest, const std::vector<Source>& sources)
    {
        S32 total = 0;
        for (const Source& source : sources)
        {
            total += (S32)source.items.size();
        }
        if (total == 0)
        {
            LLNotificationsUtil::add("FSDownloadToPCNothing");
            return;
        }

        LLSD args;
        args["COUNT"] = total;
        LLNotificationsUtil::add("FSDownloadToPCStarted", args);

        Job job;
        job.dest = dest;
        for (const Source& source : sources)
        {
            save_source(job, source);
        }
        report(job, total);
    }

    // ---- Inventory ----

    LLViewerInventoryItem* resolve(LLViewerInventoryItem* item)
    {
        if (item && item->getIsLinkType())
        {
            return item->getLinkedItem();
        }
        return item;
    }

    bool folder_loaded(const LLUUID& folder_id)
    {
        const LLViewerInventoryCategory* folder = gInventory.getCategory(folder_id);
        if (!folder || folder->getVersion() == LLViewerInventoryCategory::VERSION_UNKNOWN)
        {
            return false;
        }
        LLInventoryModel::cat_array_t cats;
        LLInventoryModel::item_array_t items;
        gInventory.collectDescendents(folder_id, cats, items, LLInventoryModel::EXCLUDE_TRASH);
        for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
        {
            if (cat && cat->getVersion() == LLViewerInventoryCategory::VERSION_UNKNOWN)
            {
                return false;
            }
        }
        return true;
    }

    void inventory_coro(std::string dest, uuid_vec_t ids)
    {
        sBusy = true;

        // Make sure the contents of the selected folders are known.
        for (const LLUUID& id : ids)
        {
            if (gInventory.getCategory(id) && !folder_loaded(id))
            {
                LLInventoryModelBackgroundFetch::instance().start(id, true);
            }
        }
        for (F32 waited = 0.f; waited < FETCH_TIMEOUT; waited += POLL_INTERVAL)
        {
            bool all_loaded = true;
            for (const LLUUID& id : ids)
            {
                all_loaded = all_loaded && (!gInventory.getCategory(id) || folder_loaded(id));
            }
            if (all_loaded)
            {
                break;
            }
            llcoro::suspendUntilTimeout(POLL_INTERVAL);
        }

        // One folder on disk per selected folder; loose items go into a folder
        // named after the inventory folder they are in.
        std::vector<Source> sources;
        std::map<LLUUID, size_t> source_index;
        std::set<LLUUID> seen;
        auto add = [&](const LLUUID& source_id, const std::string& source_name, LLViewerInventoryItem* item)
        {
            item = resolve(item);
            if (!item || !FSDownloadToPC::isDownloadable(item) || !seen.insert(item->getUUID()).second)
            {
                return;
            }
            auto it = source_index.find(source_id);
            if (it == source_index.end())
            {
                it = source_index.emplace(source_id, sources.size()).first;
                Source source;
                source.id = source_id;
                source.name = source_name;
                sources.push_back(source);
            }
            sources[it->second].items.push_back(item);
        };

        for (const LLUUID& id : ids)
        {
            if (LLViewerInventoryCategory* cat = gInventory.getCategory(id))
            {
                LLInventoryModel::cat_array_t cats;
                LLInventoryModel::item_array_t items;
                gInventory.collectDescendents(id, cats, items, LLInventoryModel::EXCLUDE_TRASH);
                for (const LLPointer<LLViewerInventoryItem>& item : items)
                {
                    add(cat->getUUID(), cat->getName(), item.get());
                }
            }
            else if (LLViewerInventoryItem* item = gInventory.getItem(id))
            {
                const LLViewerInventoryCategory* parent = gInventory.getCategory(item->getParentUUID());
                add(item->getParentUUID(), parent ? parent->getName() : std::string("Inventory"), item);
            }
        }

        run_job(dest, sources);
        sBusy = false;
    }

    // ---- Object contents ----

    void object_coro(std::string dest, LLUUID object_id, std::string object_name)
    {
        sBusy = true;

        LLViewerObject* object = gObjectList.findObject(object_id);
        if (object && (!object->getInventoryRoot() || object->isInventoryDirty()) && !object->isInventoryPending())
        {
            object->requestInventory();
        }
        for (F32 waited = 0.f; waited < FETCH_TIMEOUT; waited += POLL_INTERVAL)
        {
            object = gObjectList.findObject(object_id);
            if (!object || (object->getInventoryRoot() && !object->isInventoryPending()))
            {
                break;
            }
            llcoro::suspendUntilTimeout(POLL_INTERVAL);
        }
        object = gObjectList.findObject(object_id);
        if (!object)
        {
            LLNotificationsUtil::add("FSDownloadToPCObjectGone");
            sBusy = false;
            return;
        }

        Source source;
        source.id = object_id;
        source.task_id = object_id;
        source.name = object_name.empty() ? std::string("Object") : object_name;

        LLInventoryObject::object_list_t contents;
        object->getInventoryContents(contents);
        for (const LLPointer<LLInventoryObject>& entry : contents)
        {
            LLViewerInventoryItem* item = dynamic_cast<LLViewerInventoryItem*>(entry.get());
            if (item && FSDownloadToPC::isDownloadable(item))
            {
                source.items.push_back(item);
            }
        }

        run_job(dest, { source });
        sBusy = false;
    }

    // Shows the folder picker, then hands the chosen folder to start.
    void pick_folder(std::function<void(const std::string&)> start)
    {
        if (sBusy)
        {
            LLNotificationsUtil::add("FSDownloadToPCBusy");
            return;
        }
        (new LLDirPickerThread(
            [start](const std::vector<std::string>& dirs, std::string)
            {
                if (!dirs.empty() && !dirs.front().empty() && !sBusy)
                {
                    start(dirs.front());
                }
            },
            std::string()))->getFile();
    }

    // Looks through a folder and its sub folders for one item that can be saved.
    bool folder_has_downloadable(const LLUUID& folder_id)
    {
        const LLUUID trash_id = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
        std::vector<LLUUID> to_visit{ folder_id };
        while (!to_visit.empty())
        {
            const LLUUID id = to_visit.back();
            to_visit.pop_back();
            LLInventoryModel::cat_array_t* cats = nullptr;
            LLInventoryModel::item_array_t* items = nullptr;
            gInventory.getDirectDescendentsOf(id, cats, items);
            if (items)
            {
                for (const LLPointer<LLViewerInventoryItem>& item : *items)
                {
                    if (FSDownloadToPC::isDownloadable(resolve(item.get())))
                    {
                        return true;
                    }
                }
            }
            if (cats)
            {
                for (const LLPointer<LLViewerInventoryCategory>& cat : *cats)
                {
                    if (cat && cat->getUUID() != trash_id)
                    {
                        to_visit.push_back(cat->getUUID());
                    }
                }
            }
        }
        return false;
    }
}

bool FSDownloadToPC::isDownloadable(const LLInventoryItem* item)
{
    return item && item->getCreatorUUID() == gAgentID && download_type_info(item->getType()) != nullptr;
}

bool FSDownloadToPC::canDownload(const LLUUID& inventory_id)
{
    if (gInventory.getCategory(inventory_id))
    {
        return folder_has_downloadable(inventory_id);
    }
    return isDownloadable(resolve(gInventory.getItem(inventory_id)));
}

void FSDownloadToPC::downloadInventory(const uuid_vec_t& ids)
{
    if (ids.empty())
    {
        return;
    }
    pick_folder([ids](const std::string& dest)
    {
        LLCoros::instance().launch("FSDownloadToPC", [dest, ids]() { inventory_coro(dest, ids); });
    });
}

void FSDownloadToPC::downloadObjectContents(const LLUUID& object_id, const std::string& object_name)
{
    if (object_id.isNull())
    {
        return;
    }
    pick_folder([object_id, object_name](const std::string& dest)
    {
        LLCoros::instance().launch("FSDownloadToPC", [dest, object_id, object_name]() { object_coro(dest, object_id, object_name); });
    });
}
