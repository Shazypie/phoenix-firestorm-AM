/**
 * @file fsmcptools.h
 * @brief Tools that the MCP server offers to AI agents, and what they share.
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

#ifndef FS_MCPTOOLS_H
#define FS_MCPTOOLS_H

#include "llassettype.h"
#include "llchat.h"
#include "llextendedstatus.h"
#include "llpermissions.h"
#include "llpointer.h"
#include "llsaleinfo.h"
#include "llsd.h"
#include "lluuid.h"
#include "v3dmath.h"
#include "v3math.h"
#include "v4color.h"

#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

class LLInventoryItem;
class LLMessageSystem;
class LLViewerInventoryItem;
class LLViewerObject;
class LLViewerRegion;

// Every tool runs in its own coroutine on the main thread. It may wait, but must look
// objects up again afterwards, because they can leave the region in the meantime.
namespace FSMCPTools
{
    // Thrown by a tool to answer the agent with a message.
    struct Error : public std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    typedef std::function<LLSD(const LLSD& args)> Tool;
    typedef std::map<std::string, Tool> Registry;

    // Runs one tool. Never throws Error: the answer then holds "error".
    LLSD run(const std::string& name, const LLSD& args);
    // For a tool that uses another one; throws Error.
    LLSD callTool(const std::string& name, const LLSD& args);

    void registerScriptTools(Registry& tools);
    void registerInventoryTools(Registry& tools);
    void registerObjectTools(Registry& tools);
    void registerBuildTools(Registry& tools);
    void registerMaterialTools(Registry& tools);
    void registerAvatarTools(Registry& tools);
    void registerSocialTools(Registry& tools);
    void registerLandTools(Registry& tools);
    void registerEnvironmentTools(Registry& tools);
    void registerTransferTools(Registry& tools);
    void registerDisplayTools(Registry& tools);
    void registerSearchTools(Registry& tools);
    void registerFeatureTools(Registry& tools);

    // Runs a tool, then calls done with its result, or with ["error"].
    void run(const std::string& name, const LLSD& args, std::function<void(const LLSD&)> done);

    // Called by the viewer as things happen.
    void onObjectProperties(LLMessageSystem* msg);
    void onScriptRunning(const LLUUID& object_id, const LLUUID& item_id, bool running, const std::string& compile_target);
    void onChat(const LLChat& chat);
    void onInstantMessage(const LLSD& message);
    void onParcelAccessList(S32 parcel_id, U32 flags);
    enum ESearchKind { SEARCH_PLACES, SEARCH_GROUPS, SEARCH_EVENTS };
    void onSearchReply(LLMessageSystem* msg, ESearchKind kind);
    void addEvent(const std::string& kind, LLSD event);

    // ---- For tools ----

    [[noreturn]] void fail(const std::string& message);

    // Waits until done() is true. Returns false after this many seconds.
    bool waitUntil(F32 seconds, const std::function<bool()>& done);

    // A place for a callback to leave its answer, which stays valid if the tool stopped waiting.
    struct Answer
    {
        bool ready = false;
        LLSD value;
        void set(const LLSD& v) { value = v; ready = true; }
    };
    typedef std::shared_ptr<Answer> AnswerPtr;
    LLSD waitFor(const AnswerPtr& answer, F32 seconds, const std::string& what);

    uuid_vec_t ids(const LLSD& list);
    LLSD toSD(const uuid_vec_t& list);
    S32 limit(const LLSD& args, S32 normal, S32 most);
    LLVector3 vec3(const LLSD& value);
    LLSD permissionsToSD(const LLPermissions& perm);
    // Changes only the permissions that are in args.
    void applyPermissionArgs(LLPermissions& perm, const LLSD& args);

    // ---- Objects ----

    LLViewerRegion* region();
    LLViewerObject* objectById(const LLUUID& id);
    // The root of args["object_id"], or of what is selected in Firestorm.
    LLViewerObject* rootObject(const LLSD& args, const char* key = "object_id");
    // The part args["link"] points to, the exact object given, or the root.
    LLViewerObject* part(const LLSD& args);
    LLViewerObject* partByLink(LLViewerObject* root, S32 link);
    std::vector<LLViewerObject*> linkset(LLViewerObject* root); // root first, without seated avatars
    S32 linkNumber(LLViewerObject* object);
    // Refuses no-modify objects, and objects locked by RLV.
    void requireModify(LLViewerObject* object);
    LLVector3 toDegrees(const LLQuaternion& rotation);
    LLQuaternion fromDegrees(const LLSD& degrees);
    LLColor4 colorFrom(const LLSD& value, F32 alpha); // [red, green, blue], 0 to 1

    // Sends one message about several objects, as the Build window does. block adds each object's data;
    // header adds what comes between the agent and the objects.
    void sendObjects(const char* message, const std::vector<LLViewerObject*>& objects, bool with_group,
                     const std::function<void(LLViewerObject*)>& block, const std::function<void()>& header = nullptr);
    // Sends position, rotation or size, for a whole linkset or one part. flags are UPD_ values.
    void sendTransform(LLViewerObject* object, U8 flags);

    // Moves, turns or resizes one object or part, with what is in args.
    LLSD transformObject(const LLSD& args);

    struct Properties
    {
        std::string name;
        std::string description;
        LLPermissions permissions;
        LLSaleInfo sale;
        U64 created = 0;
        F64 received = 0.0;
    };
    // Asks the region for what only it knows. Objects that didn't answer are missing.
    std::map<LLUUID, Properties> getProperties(const uuid_vec_t& object_ids, F32 seconds = 10.f);
    Properties propertiesOf(LLViewerObject* object);

    // Selects objects for an edit, then puts the user's selection back.
    class Selecting
    {
    public:
        Selecting(const uuid_vec_t& object_ids, bool parts_only, bool need_properties = true);
        ~Selecting();
        Selecting(const Selecting&) = delete;
        Selecting& operator=(const Selecting&) = delete;

    private:
        void restore();

        uuid_vec_t mBefore;
        bool mEditLinkedParts;
    };

    // Finds a region on the grid by name. Returns its global position.
    LLVector3d findRegion(const std::string& name);

    // ---- Inventory ----

    LLViewerInventoryItem* inventoryItem(const LLUUID& id); // follows links
    LLUUID inventoryFolder(const LLSD& args, const char* key, LLAssetType::EType type);
    void loadFolder(const LLUUID& folder_id, F32 seconds = 60.f); // with everything below it
    LLSD itemToSD(const LLInventoryItem* item);
    // The asset UUID, only where Firestorm itself would let the user copy it.
    LLUUID visibleAsset(const LLInventoryItem* item);

    // Copy, modify and transfer, and owned by the user.
    bool fullPermission(const LLPermissions& perm);

    // Waits for an object's contents, freshly loaded.
    std::vector<LLPointer<LLViewerInventoryItem>> objectContents(const LLUUID& object_id);
    LLPointer<LLViewerInventoryItem> contentItem(const LLUUID& object_id, const LLUUID& item_id);
    // The item in args["item_id"], in inventory or inside args["object_id"].
    LLPointer<LLViewerInventoryItem> anyItem(const LLSD& args);

    // ---- Scripts and notecards ----

    std::string loadAsset(const LLUUID& object_id, const LLPointer<LLViewerInventoryItem>& item);
    std::string readText(const LLUUID& object_id, const LLPointer<LLViewerInventoryItem>& item);
    // Saves, keeping a backup of the old text. For scripts, the answer holds compile errors.
    LLSD saveText(const LLUUID& object_id, const LLUUID& item_id, const std::string& text);
    LLSD createText(const LLUUID& object_id, const LLUUID& folder_id, LLAssetType::EType type,
                    const std::string& name, const std::string& text, bool lua, bool running);
    struct TextItem
    {
        LLPointer<LLViewerInventoryItem> item;
        std::string path;
    };
    // Scripts and notecards in args["object_id"], or below args["folder_id"].
    std::vector<TextItem> textItems(const LLSD& args);

    // ---- Files ----

    // Refuses paths outside the folders the user allowed. Returns the real path.
    std::string allowedPath(const std::string& path);
    std::string readFile(const std::string& path, size_t most_bytes);
    void writeFile(const std::string& path, const std::string& data);
    std::string safeFileName(const std::string& name);
    std::string temporaryFile(const std::string& extension);
    // Keeps the old version of an item next to the account's other MCP backups. Returns the file's path.
    std::string backUp(const LLInventoryItem* item, const std::string& extension, const std::string& data);

    // Saves a texture as PNG at its full size. The caller checks permissions.
    void saveTexture(const LLUUID& asset_id, const std::string& path);
    // Creates an inventory item and uploads its data, for assets that are free.
    LLUUID createAssetItem(const LLUUID& folder_id, LLAssetType::EType type, S32 inventory_type, U8 subtype,
                           const std::string& name, const std::string& data, const char* capability, const char* permission_key);

    void uploadAsset(const LLUUID& item_id, LLAssetType::EType type, const std::string& data, const char* capability);

    // ---- Money ----

    S32 spentToday();
    // Refuses when this would pass the daily limit; otherwise counts it.
    void spend(S32 amount);

    // ---- Long jobs ----

    struct Job
    {
        std::string what;
        S32 done = 0;
        S32 total = 0;
        bool finished = false;
        bool cancelled = false;
        LLSD problems = LLSD::emptyArray();
    };
    typedef std::shared_ptr<Job> JobPtr;
    // Runs in the background and answers with a job_id straight away.
    LLSD startJob(const std::string& what, S32 total, std::function<void(JobPtr)> work);
    LLSD jobStatus(const LLUUID& id);
    void cancelJob(const LLUUID& id);

    // ---- Windows ----

    // Remembers a window an agent opened, so close_window can close it. Returns its name for the answer.
    std::string windowOpened(const std::string& name, const LLSD& key = LLSD());

    // ---- Events ----

    // Watches friends and arrivals while the MCP server runs.
    void watchPeople(bool on);

    LLSD getEvents(S32 since, S32 most, const std::function<bool(const LLSD&)>& wanted);
}

#endif // FS_MCPTOOLS_H
