/**
 * @file fsmcptools.cpp
 * @brief What the MCP tools share: running, waiting, looking things up and saving.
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

#include "fsyspath.h"
#include "llagent.h"
#include "llassetstorage.h"
#include "llcoros.h"
#include "lldate.h"
#include "lldir.h"
#include "lleventcoro.h"
#include "llexperiencecache.h"
#include "llfile.h"
#include "llfilesystem.h"
#include "llfloaterperms.h"
#include "llframetimer.h"
#include "llinventoryfunctions.h"
#include "llimview.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llnotecard.h"
#include "llsdutil.h"
#include "llsdutil_math.h"
#include "llselectmgr.h"
#include "lltimer.h"
#include "llviewerassetstorage.h"
#include "llviewerassettype.h"
#include "llviewerassetupload.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llvoinventorylistener.h"
#include "message.h"
#include "rlvactions.h"
#include "rlvhandler.h"

#include <algorithm>
#include <deque>
#include <filesystem>
#include <set>
#include <sstream>

namespace
{
    constexpr size_t MAX_EVENTS = 2000;
    constexpr S32 MAX_SELECT_BLOCKS = 250;
    constexpr F32 SAVE_TIMEOUT = 90.f;
    constexpr F32 CREATE_TIMEOUT = 30.f;
    constexpr F32 LOAD_TIMEOUT = 30.f;
    constexpr char PREPROCESSOR_MARK[] = "//start_unprocessed_text";

    std::map<LLUUID, FSMCPTools::Properties> sProperties;
    std::map<LLUUID, LLSD> sScriptState; // by item, from the region's answers
    std::deque<LLSD> sEvents;
    S32 sLastEvent = 0;
    std::map<LLUUID, FSMCPTools::JobPtr> sJobs;
    bool sSelecting = false;

    const FSMCPTools::Registry& registry()
    {
        static const FSMCPTools::Registry tools = []
        {
            FSMCPTools::Registry r;
            FSMCPTools::registerScriptTools(r);
            FSMCPTools::registerInventoryTools(r);
            FSMCPTools::registerObjectTools(r);
            FSMCPTools::registerBuildTools(r);
            FSMCPTools::registerMaterialTools(r);
            FSMCPTools::registerAvatarTools(r);
            FSMCPTools::registerSocialTools(r);
            FSMCPTools::registerLandTools(r);
            FSMCPTools::registerEnvironmentTools(r);
            FSMCPTools::registerTransferTools(r);
            FSMCPTools::registerDisplayTools(r);
            FSMCPTools::registerSearchTools(r);
            FSMCPTools::registerFeatureTools(r);
            return r;
        }();
        return tools;
    }

    void send_select(const std::vector<LLViewerObject*>& objects, bool select)
    {
        // All in one region: the tools only look at loaded objects, grouped by the caller.
        LLMessageSystem* msg = gMessageSystem;
        S32 blocks = 0;
        LLViewerRegion* last = nullptr;
        for (LLViewerObject* object : objects)
        {
            if (blocks > 0 && (object->getRegion() != last || blocks >= MAX_SELECT_BLOCKS || msg->isSendFull(nullptr)))
            {
                msg->sendReliable(last->getHost());
                blocks = 0;
            }
            if (blocks == 0)
            {
                msg->newMessageFast(select ? _PREHASH_ObjectSelect : _PREHASH_ObjectDeselect);
                msg->nextBlockFast(_PREHASH_AgentData);
                msg->addUUIDFast(_PREHASH_AgentID, gAgentID);
                msg->addUUIDFast(_PREHASH_SessionID, gAgentSessionID);
            }
            msg->nextBlockFast(_PREHASH_ObjectData);
            msg->addU32Fast(_PREHASH_ObjectLocalID, object->getLocalID());
            last = object->getRegion();
            ++blocks;
        }
        if (blocks > 0)
        {
            msg->sendReliable(last->getHost());
        }
    }

    // Hears when an object's contents arrive.
    class ContentsListener : public LLVOInventoryListener
    {
    public:
        explicit ContentsListener(LLViewerObject* object)
        {
            object->dirtyInventory();
            registerVOInventoryListener(object, nullptr);
            requestVOInventory();
        }
        void inventoryChanged(LLViewerObject*, LLInventoryObject::object_list_t*, S32, void*) override { ready = true; }
        bool ready = false;
    };

    std::string backup_folder()
    {
        const std::string folder = gDirUtilp->getExpandedFilename(LL_PATH_PER_SL_ACCOUNT, "mcp_backups");
        LLFile::mkdir(folder);
        return folder;
    }

    std::string today()
    {
        return LLDate::now().toLocalDateString("%Y-%m-%d");
    }
}

// ---- Running ----

void FSMCPTools::run(const std::string& name, const LLSD& args, std::function<void(const LLSD&)> done)
{
    const auto found = registry().find(name);
    if (found == registry().end())
    {
        done(LLSD().with("error", "Firestorm does not have the tool " + name + "."));
        return;
    }
    const Tool tool = found->second;
    LLCoros::instance().launch("FSMCPTools::" + name, [tool, name, args, done]()
    {
        LLSD result;
        try
        {
            result = tool(args);
            if (!result.isMap())
            {
                result = LLSD().with("ok", true);
            }
        }
        catch (const LLCoros::Stop&)
        {
            throw; // the viewer is closing
        }
        catch (const std::exception& e)
        {
            LL_WARNS("MCP") << name << ": " << e.what() << LL_ENDL;
            result = LLSD().with("error", e.what());
        }
        done(result);
    });
}

void FSMCPTools::fail(const std::string& message)
{
    throw Error(message);
}

bool FSMCPTools::waitUntil(F32 seconds, const std::function<bool()>& done)
{
    LLTimer timer;
    while (!done())
    {
        if (timer.getElapsedTimeF32() > seconds)
        {
            return false;
        }
        llcoro::suspendUntilNextFrame();
    }
    return true;
}

LLSD FSMCPTools::waitFor(const AnswerPtr& answer, F32 seconds, const std::string& what)
{
    if (!waitUntil(seconds, [answer] { return answer->ready; }))
    {
        fail(what + " took too long. It may still finish; check before trying again.");
    }
    return answer->value;
}

// ---- Values ----

uuid_vec_t FSMCPTools::ids(const LLSD& list)
{
    uuid_vec_t result;
    for (const LLSD& id : llsd::inArray(list))
    {
        result.push_back(id.asUUID());
    }
    return result;
}

LLSD FSMCPTools::toSD(const uuid_vec_t& list)
{
    LLSD result = LLSD::emptyArray();
    for (const LLUUID& id : list)
    {
        result.append(id);
    }
    return result;
}

S32 FSMCPTools::limit(const LLSD& args, S32 normal, S32 most)
{
    return args.has("limit") ? llclamp(args["limit"].asInteger(), 1, most) : normal;
}

LLVector3 FSMCPTools::vec3(const LLSD& value)
{
    const LLVector3 v = ll_vector3_from_sd(value);
    if (!v.isFinite())
    {
        fail("That is not a usable position or size.");
    }
    return v;
}

LLSD FSMCPTools::permissionsToSD(const LLPermissions& perm)
{
    auto bits = [](U32 mask)
    {
        return llsd::map("modify", (mask & PERM_MODIFY) != 0, "copy", (mask & PERM_COPY) != 0,
                         "transfer", (mask & PERM_TRANSFER) != 0, "move", (mask & PERM_MOVE) != 0);
    };
    LLSD result;
    result["you"] = bits(perm.getMaskOwner());
    result["next_owner"] = bits(perm.getMaskNextOwner());
    result["group"] = bits(perm.getMaskGroup());
    result["everyone"] = bits(perm.getMaskEveryone());
    result["export"] = (perm.getMaskEveryone() & PERM_EXPORT) != 0;
    result["creator_id"] = perm.getCreator();
    result["owner_id"] = perm.getOwner();
    result["group_id"] = perm.getGroup();
    return result;
}

void FSMCPTools::applyPermissionArgs(LLPermissions& perm, const LLSD& args)
{
    U32 next = perm.getMaskNextOwner();
    auto apply = [&args](U32& mask, const char* key, U32 bit)
    {
        if (args.has(key))
        {
            mask = args[key].asBoolean() ? (mask | bit) : (mask & ~bit);
        }
    };
    apply(next, "next_modify", PERM_MODIFY);
    apply(next, "next_copy", PERM_COPY);
    apply(next, "next_transfer", PERM_TRANSFER);
    if (!(next & (PERM_COPY | PERM_TRANSFER)))
    {
        fail("The next owner must be able to copy or transfer it.");
    }
    U32 group = perm.getMaskGroup();
    apply(group, "share_group", PERM_MODIFY | PERM_COPY | PERM_MOVE);
    U32 everyone = perm.getMaskEveryone();
    apply(everyone, "everyone_copy", PERM_COPY);
    const U32 base = perm.getMaskBase();
    perm.setMaskNext(next & base);
    perm.setMaskGroup(group & base);
    perm.setMaskEveryone(everyone & base);
}

// ---- Objects ----

LLViewerRegion* FSMCPTools::region()
{
    LLViewerRegion* region = gAgent.getRegion();
    if (!region)
    {
        fail("You are not connected to a region.");
    }
    return region;
}

LLViewerObject* FSMCPTools::objectById(const LLUUID& id)
{
    LLViewerObject* object = gObjectList.findObject(id);
    if (!object || object->isDead() || !object->getRegion())
    {
        fail("The object " + id.asString() + " is not loaded. It must be near you.");
    }
    if (object->isAvatar())
    {
        fail(id.asString() + " is an avatar, not an object.");
    }
    return object;
}

LLViewerObject* FSMCPTools::rootObject(const LLSD& args, const char* key)
{
    if (args.has(key))
    {
        return objectById(args[key].asUUID())->getRootEdit();
    }
    LLViewerObject* object = LLSelectMgr::getInstance()->getSelection()->getFirstRootObject(true);
    if (!object)
    {
        fail("Give an object_id, or select an object in Firestorm.");
    }
    return object->getRootEdit();
}

std::vector<LLViewerObject*> FSMCPTools::linkset(LLViewerObject* root)
{
    std::vector<LLViewerObject*> parts{ root };
    for (const LLPointer<LLViewerObject>& child : root->getChildren())
    {
        if (child && !child->isDead() && !child->isAvatar())
        {
            parts.push_back(child.get());
        }
    }
    return parts;
}

LLViewerObject* FSMCPTools::partByLink(LLViewerObject* root, S32 link)
{
    const std::vector<LLViewerObject*> parts = linkset(root);
    if (link < 1 || link > (S32)parts.size())
    {
        fail(llformat("There is no link %d. This object has %d parts.", link, (S32)parts.size()));
    }
    return parts[link - 1];
}

LLViewerObject* FSMCPTools::part(const LLSD& args)
{
    if (args.has("link"))
    {
        return partByLink(rootObject(args), args["link"].asInteger());
    }
    return args.has("object_id") ? objectById(args["object_id"].asUUID()) : rootObject(args);
}

S32 FSMCPTools::linkNumber(LLViewerObject* object)
{
    const std::vector<LLViewerObject*> parts = linkset(object->getRootEdit());
    const auto found = std::find(parts.begin(), parts.end(), object);
    return found == parts.end() ? 0 : (S32)(found - parts.begin()) + 1;
}

void FSMCPTools::requireModify(LLViewerObject* object)
{
    if (!object->permModify() || object->isPermanentEnforced())
    {
        fail("You don't have permission to modify " + object->getID().asString() + ".");
    }
    if (!RlvActions::canEdit(object))
    {
        fail("RLV restrictions stop you from editing this object.");
    }
}

LLVector3 FSMCPTools::toDegrees(const LLQuaternion& rotation)
{
    LLVector3 angles;
    rotation.getEulerAngles(&angles.mV[VX], &angles.mV[VY], &angles.mV[VZ]);
    return angles * RAD_TO_DEG;
}

LLColor4 FSMCPTools::colorFrom(const LLSD& value, F32 alpha)
{
    return LLColor4((F32)value[0].asReal(), (F32)value[1].asReal(), (F32)value[2].asReal(), alpha);
}

std::string FSMCPTools::backUp(const LLInventoryItem* item, const std::string& extension, const std::string& data)
{
    const std::string name = item->getUUID().asString() + LLDate::now().toLocalDateString("_%Y%m%d-%H%M%S") + "." + extension;
    writeFile(gDirUtilp->add(backup_folder(), name), data);
    return name;
}

LLQuaternion FSMCPTools::fromDegrees(const LLSD& degrees)
{
    const LLVector3 angles = vec3(degrees) * DEG_TO_RAD;
    LLQuaternion rotation;
    rotation.setEulerAngles(angles.mV[VX], angles.mV[VY], angles.mV[VZ]);
    return rotation;
}

void FSMCPTools::sendObjects(const char* message, const std::vector<LLViewerObject*>& objects, bool with_group,
                             const std::function<void(LLViewerObject*)>& block, const std::function<void()>& header)
{
    // One region, so one message is enough; linksets can't hold more than 255 parts.
    if (objects.empty())
    {
        return;
    }
    LLViewerRegion* where = objects.front()->getRegion();
    LLMessageSystem* msg = gMessageSystem;
    msg->newMessage(message);
    msg->nextBlockFast(_PREHASH_AgentData);
    msg->addUUIDFast(_PREHASH_AgentID, gAgentID);
    msg->addUUIDFast(_PREHASH_SessionID, gAgentSessionID);
    if (with_group)
    {
        msg->addUUIDFast(_PREHASH_GroupID, gAgent.getGroupID());
    }
    if (header)
    {
        header();
    }
    for (LLViewerObject* object : objects)
    {
        if (object->getRegion() != where)
        {
            msg->clearMessage();
            fail("The objects must be in the same region.");
        }
        msg->nextBlockFast(_PREHASH_ObjectData);
        block(object);
    }
    msg->sendReliable(where->getHost());
}

void FSMCPTools::sendTransform(LLViewerObject* object, U8 flags)
{
    U8 data[36];
    S32 size = 0;
    auto pack = [&data, &size](const LLVector3& v)
    {
        htolememcpy(&data[size], v.mV, MVT_LLVector3, 12);
        size += 12;
    };
    // The region reads them in this order.
    if (flags & UPD_POSITION)
    {
        pack(object->getPosition());
    }
    if (flags & UPD_ROTATION)
    {
        pack(object->getRotation().packToVector3());
    }
    if (flags & UPD_SCALE)
    {
        pack(object->getScale());
    }
    sendObjects("MultipleObjectUpdate", { object }, false, [&](LLViewerObject* o)
    {
        gMessageSystem->addU32Fast(_PREHASH_ObjectLocalID, o->getLocalID());
        gMessageSystem->addU8Fast(_PREHASH_Type, flags);
        gMessageSystem->addBinaryDataFast(_PREHASH_Data, data, size);
    });
}

void FSMCPTools::onObjectProperties(LLMessageSystem* msg)
{
    const S32 count = msg->getNumberOfBlocksFast(_PREHASH_ObjectData);
    for (S32 i = 0; i < count; ++i)
    {
        LLUUID id, creator, owner, group, last_owner;
        U32 base, own, grp, every, next;
        msg->getUUIDFast(_PREHASH_ObjectData, _PREHASH_ObjectID, id, i);
        msg->getUUIDFast(_PREHASH_ObjectData, _PREHASH_CreatorID, creator, i);
        msg->getUUIDFast(_PREHASH_ObjectData, _PREHASH_OwnerID, owner, i);
        msg->getUUIDFast(_PREHASH_ObjectData, _PREHASH_GroupID, group, i);
        msg->getUUIDFast(_PREHASH_ObjectData, _PREHASH_LastOwnerID, last_owner, i);
        msg->getU32Fast(_PREHASH_ObjectData, _PREHASH_BaseMask, base, i);
        msg->getU32Fast(_PREHASH_ObjectData, _PREHASH_OwnerMask, own, i);
        msg->getU32Fast(_PREHASH_ObjectData, _PREHASH_GroupMask, grp, i);
        msg->getU32Fast(_PREHASH_ObjectData, _PREHASH_EveryoneMask, every, i);
        msg->getU32Fast(_PREHASH_ObjectData, _PREHASH_NextOwnerMask, next, i);

        Properties& p = sProperties[id];
        msg->getStringFast(_PREHASH_ObjectData, _PREHASH_Name, p.name, i);
        msg->getStringFast(_PREHASH_ObjectData, _PREHASH_Description, p.description, i);
        msg->getU64Fast(_PREHASH_ObjectData, _PREHASH_CreationDate, p.created, i);
        p.permissions.init(creator, owner, last_owner, group);
        p.permissions.initMasks(base, own, every, grp, next);
        p.sale.unpackMultiMessage(msg, _PREHASH_ObjectData, i);
        p.received = LLTimer::getTotalSeconds();
    }
}

std::map<LLUUID, FSMCPTools::Properties> FSMCPTools::getProperties(const uuid_vec_t& object_ids, F32 seconds)
{
    const F64 asked = LLTimer::getTotalSeconds();
    std::vector<LLViewerObject*> objects;
    for (const LLUUID& id : object_ids)
    {
        LLViewerObject* object = gObjectList.findObject(id);
        if (object && object->getRegion())
        {
            objects.push_back(object);
        }
    }
    send_select(objects, true);
    const size_t wanted = objects.size();

    auto fresh = [&object_ids, asked]
    {
        return (size_t)std::count_if(object_ids.begin(), object_ids.end(), [asked](const LLUUID& id)
        {
            const auto found = sProperties.find(id);
            return found != sProperties.end() && found->second.received >= asked;
        });
    };
    waitUntil(seconds, [&] { return fresh() >= wanted; });

    // Tell the region we are done, except for what the user has selected.
    objects.clear();
    std::map<LLUUID, Properties> result;
    for (const LLUUID& id : object_ids)
    {
        LLViewerObject* object = gObjectList.findObject(id);
        if (object && object->getRegion() && !object->isSelected())
        {
            objects.push_back(object);
        }
        const auto found = sProperties.find(id);
        if (found != sProperties.end() && found->second.received >= asked)
        {
            result[id] = found->second;
        }
    }
    send_select(objects, false);
    sProperties.clear();
    return result;
}

FSMCPTools::Properties FSMCPTools::propertiesOf(LLViewerObject* object)
{
    const LLUUID id = object->getID();
    const auto found = getProperties({ id });
    if (found.empty())
    {
        fail("The region did not answer about this object. Try again.");
    }
    return found.begin()->second;
}

FSMCPTools::Selecting::Selecting(const uuid_vec_t& object_ids, bool parts_only, bool need_properties)
:   mEditLinkedParts(false)
{
    // Two tools must not change the selection under each other.
    if (!waitUntil(60.f, [] { return !sSelecting; }))
    {
        fail("Another edit is still running.");
    }
    sSelecting = true;
    LLSelectMgr* mgr = LLSelectMgr::getInstance();
    for (LLObjectSelection::iterator it = mgr->getSelection()->begin(); it != mgr->getSelection()->end(); ++it)
    {
        if ((*it)->getObject())
        {
            mBefore.push_back((*it)->getObject()->getID());
        }
    }
    mEditLinkedParts = gSavedSettings.getBOOL("EditLinkedParts");
    mgr->deselectAll();
    gSavedSettings.setBOOL("EditLinkedParts", parts_only);

    const bool ok = [&]
    {
        for (const LLUUID& id : object_ids)
        {
            LLViewerObject* object = gObjectList.findObject(id);
            if (!object)
            {
                return false;
            }
            parts_only ? mgr->selectObjectOnly(object) : mgr->selectObjectAndFamily(object);
            if (!object->isSelected())
            {
                return false;
            }
        }
        return !need_properties || waitUntil(10.f, [mgr] { return mgr->selectGetAllValid(); });
    }();
    if (!ok)
    {
        // The destructor doesn't run when a constructor throws.
        restore();
        fail("Firestorm could not select the object. It may have gone, or RLV may forbid it.");
    }
}

FSMCPTools::Selecting::~Selecting()
{
    restore();
}

void FSMCPTools::Selecting::restore()
{
    LLSelectMgr* mgr = LLSelectMgr::getInstance();
    mgr->deselectAll();
    gSavedSettings.setBOOL("EditLinkedParts", mEditLinkedParts);
    for (const LLUUID& id : mBefore)
    {
        if (LLViewerObject* object = gObjectList.findObject(id))
        {
            mgr->selectObjectOnly(object);
        }
    }
    sSelecting = false;
}

// ---- Inventory ----

LLViewerInventoryItem* FSMCPTools::inventoryItem(const LLUUID& id)
{
    LLViewerInventoryItem* item = gInventory.getItem(gInventory.getLinkedItemID(id));
    if (!item)
    {
        fail("There is no inventory item " + id.asString() + ".");
    }
    return item;
}

LLUUID FSMCPTools::inventoryFolder(const LLSD& args, const char* key, LLAssetType::EType type)
{
    if (!args.has(key))
    {
        return type == LLAssetType::AT_NONE ? gInventory.getRootFolderID()
                                            : gInventory.findCategoryUUIDForType(LLFolderType::assetTypeToFolderType(type));
    }
    const LLUUID id = args[key].asUUID();
    if (!gInventory.getCategory(id))
    {
        fail("There is no inventory folder " + id.asString() + ".");
    }
    return id;
}

void FSMCPTools::loadFolder(const LLUUID& folder_id, F32 seconds)
{
    auto complete = [folder_id]
    {
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        gInventory.collectDescendents(folder_id, folders, items, LLInventoryModel::INCLUDE_TRASH);
        return gInventory.isCategoryComplete(folder_id)
            && std::all_of(folders.begin(), folders.end(), [](const LLPointer<LLViewerInventoryCategory>& folder)
                { return gInventory.isCategoryComplete(folder->getUUID()); });
    };
    if (complete())
    {
        return;
    }
    LLInventoryModelBackgroundFetch::instance().start(folder_id);
    // Checking a big tree every frame would be slow.
    LLTimer timer;
    while (!complete())
    {
        if (timer.getElapsedTimeF32() > seconds)
        {
            fail("Your inventory is still loading. Try again in a minute.");
        }
        llcoro::suspendUntilTimeout(0.5f);
    }
}

bool FSMCPTools::fullPermission(const LLPermissions& perm)
{
    return perm.getOwner() == gAgentID && (perm.getMaskOwner() & PERM_ITEM_UNRESTRICTED) == PERM_ITEM_UNRESTRICTED;
}

LLUUID FSMCPTools::createAssetItem(const LLUUID& folder_id, LLAssetType::EType type, S32 inventory_type, U8 subtype,
                                   const std::string& given_name, const std::string& data, const char* capability, const char* permission_key)
{
    std::string name = given_name;
    LLInventoryObject::correctInventoryName(name);
    if (name.empty())
    {
        fail("Give it a name.");
    }
    if (region()->getCapability(capability).empty())
    {
        fail("This region can't save that kind of item.");
    }
    std::string description;
    LLViewerAssetType::generateDescriptionFor(type, description);
    AnswerPtr created = std::make_shared<Answer>();
    create_inventory_item(gAgentID, gAgentSessionID, folder_id, LLTransactionID::tnull, name, description, type,
        (LLInventoryType::EType)inventory_type, subtype, LLFloaterPerms::getNextOwnerPerms(permission_key),
        new LLBoostFuncInventoryCallback([created](const LLUUID& id) { created->set(id); }));
    const LLUUID item_id = waitFor(created, CREATE_TIMEOUT, "Creating " + name).asUUID();
    if (item_id.isNull())
    {
        fail("Second Life would not create " + name + ".");
    }
    uploadAsset(item_id, type, data, capability);
    return item_id;
}

void FSMCPTools::uploadAsset(const LLUUID& item_id, LLAssetType::EType type, const std::string& data, const char* capability)
{
    const std::string url = region()->getCapability(capability);
    if (url.empty())
    {
        fail("This region can't save that kind of item.");
    }
    AnswerPtr uploaded = std::make_shared<Answer>();
    LLViewerAssetUpload::EnqueueInventoryUpload(url, std::make_shared<LLBufferedAssetUploadInfo>(item_id, type, data,
        [uploaded](LLUUID, LLUUID, LLUUID, LLSD) { uploaded->set(LLSD()); },
        [uploaded](LLUUID, LLUUID, LLSD, std::string reason)
        {
            uploaded->set(llsd::map("message", reason.empty() ? std::string("No reason was given.") : reason));
            return true;
        }));
    const LLSD result = waitFor(uploaded, 60.f, "Saving");
    if (result.has("message"))
    {
        fail("Second Life did not save it. " + result["message"].asString());
    }
}

LLUUID FSMCPTools::visibleAsset(const LLInventoryItem* item)
{
    const bool full = (item->getPermissions().getMaskOwner() & PERM_ITEM_UNRESTRICTED) == PERM_ITEM_UNRESTRICTED;
    return full ? item->getAssetUUID() : LLUUID::null;
}

LLSD FSMCPTools::itemToSD(const LLInventoryItem* item)
{
    LLSD result;
    result["item_id"] = item->getUUID();
    result["name"] = item->getName();
    result["description"] = item->getDescription();
    result["type"] = LLAssetType::lookup(item->getType());
    result["permissions"] = permissionsToSD(item->getPermissions());
    if (item->getCreationDate() > 0)
    {
        result["created"] = LLDate((F64)item->getCreationDate()).asString();
    }
    if (visibleAsset(item).notNull())
    {
        result["asset_id"] = visibleAsset(item);
    }
    return result;
}

std::vector<LLPointer<LLViewerInventoryItem>> FSMCPTools::objectContents(const LLUUID& object_id)
{
    std::vector<LLPointer<LLViewerInventoryItem>> result;
    LLPointer<LLViewerObject> object = objectById(object_id);
    if (!object->permModify() && !object->permYouOwner() && !object->flagObjectAnyOwner())
    {
        fail("You can't look inside this object.");
    }
    {
        ContentsListener listener(object);
        if (!waitUntil(LOAD_TIMEOUT, [&] { return listener.ready || object->isDead(); }))
        {
            fail("The object's contents did not load. Try again.");
        }
    }
    LLInventoryObject::object_list_t contents;
    object->getInventoryContents(contents);
    for (const LLPointer<LLInventoryObject>& entry : contents)
    {
        if (LLViewerInventoryItem* item = dynamic_cast<LLViewerInventoryItem*>(entry.get()))
        {
            result.push_back(new LLViewerInventoryItem(item));
        }
    }
    return result;
}

LLPointer<LLViewerInventoryItem> FSMCPTools::contentItem(const LLUUID& object_id, const LLUUID& item_id)
{
    for (const LLPointer<LLViewerInventoryItem>& item : objectContents(object_id))
    {
        if (item->getUUID() == item_id)
        {
            return item;
        }
    }
    fail("There is no item " + item_id.asString() + " in that object. Use list_object_contents.");
}

LLPointer<LLViewerInventoryItem> FSMCPTools::anyItem(const LLSD& args)
{
    if (args.has("object_id"))
    {
        return contentItem(args["object_id"].asUUID(), args["item_id"].asUUID());
    }
    return inventoryItem(args["item_id"].asUUID());
}

// ---- Scripts and notecards ----

std::string FSMCPTools::loadAsset(const LLUUID& object_id, const LLPointer<LLViewerInventoryItem>& item)
{
    if (item->getAssetUUID().isNull())
    {
        return "";
    }
    LLHost host;
    if (object_id.notNull())
    {
        host = objectById(object_id)->getRegion()->getHost();
    }
    AnswerPtr answer = std::make_shared<Answer>();
    gAssetStorage->getInvItemAsset(host, gAgentID, gAgentSessionID, item->getPermissions().getOwner(),
        object_id, item->getUUID(), item->getAssetUUID(), item->getType(),
        [answer](const LLUUID& asset_id, LLAssetType::EType, void*, S32 status, LLExtStat)
        {
            answer->set(llsd::map("status", status, "asset_id", asset_id));
        },
        nullptr, true);
    const LLSD loaded = waitFor(answer, LOAD_TIMEOUT, "Loading " + item->getName());
    if (loaded["status"].asInteger() != 0)
    {
        fail("Second Life would not send the contents of " + item->getName() + ".");
    }
    LLFileSystem file(loaded["asset_id"].asUUID(), item->getType(), LLFileSystem::READ);
    const S32 size = file.getSize();
    std::string data((size_t)llmax(size, 0), '\0');
    if (size > 0 && !file.read((U8*)data.data(), size))
    {
        fail("The contents of " + item->getName() + " could not be read.");
    }
    data.resize(strnlen(data.c_str(), data.size()));
    return data;
}

std::string FSMCPTools::readText(const LLUUID& object_id, const LLPointer<LLViewerInventoryItem>& item)
{
    const bool is_script = item->getType() == LLAssetType::AT_LSL_TEXT;
    if (!is_script && item->getType() != LLAssetType::AT_NOTECARD)
    {
        fail(item->getName() + " is not a script or notecard.");
    }
    // The same rights the viewer's own editors need to show the text.
    const LLPermissions& perm = item->getPermissions();
    const bool copy = gAgent.allowOperation(PERM_COPY, perm, GP_OBJECT_MANIPULATE);
    if (is_script && (!copy || !gAgent.allowOperation(PERM_MODIFY, perm, GP_OBJECT_MANIPULATE)))
    {
        fail("You don't have permission to view the script " + item->getName() + ".");
    }
    if (!is_script && object_id.notNull() && !copy && !gAgent.isGodlike())
    {
        fail("You don't have permission to view the notecard " + item->getName() + ".");
    }

    const std::string data = loadAsset(object_id, item);
    if (is_script || data.compare(0, 19, "Linden text version") != 0)
    {
        return data;
    }
    LLNotecard notecard(LLNotecard::MAX_SIZE);
    std::istringstream in(data);
    if (!notecard.importStream(in))
    {
        fail("The notecard " + item->getName() + " could not be read.");
    }
    return notecard.getText();
}

namespace
{
    // What the script is now, so that saving doesn't change it.
    LLSD script_state(const LLUUID& object_id, const LLUUID& item_id)
    {
        LLViewerObject* object = FSMCPTools::objectById(object_id);
        sScriptState.erase(item_id);
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(_PREHASH_GetScriptRunning);
        msg->nextBlockFast(_PREHASH_Script);
        msg->addUUIDFast(_PREHASH_ObjectID, object_id);
        msg->addUUIDFast(_PREHASH_ItemID, item_id);
        msg->sendReliable(object->getRegion()->getHost());

        FSMCPTools::AnswerPtr experience = std::make_shared<FSMCPTools::Answer>();
        const std::string url = object->getRegion()->getCapability("GetMetadata");
        if (url.empty())
        {
            experience->set(LLSD());
        }
        else
        {
            LLExperienceCache::instance().fetchAssociatedExperience(object_id, item_id, url,
                [experience](const LLSD& answer) { experience->set(answer); });
        }
        if (!FSMCPTools::waitUntil(15.f, [&] { return sScriptState.count(item_id) && experience->ready; }))
        {
            FSMCPTools::fail("The region did not say whether the script is running, so it was not saved. Try again.");
        }
        LLSD state = sScriptState[item_id];
        sScriptState.erase(item_id);
        state["experience"] = experience->value.has(LLExperienceCache::EXPERIENCE_ID)
            ? experience->value[LLExperienceCache::EXPERIENCE_ID].asUUID() : LLUUID::null;
        return state;
    }

    // Uploads text into an item that exists.
    LLSD upload_text(const LLUUID& object_id, const LLViewerInventoryItem* item, const std::string& text,
                     const std::string& target, bool running, const LLUUID& experience)
    {
        const bool is_script = item->getType() == LLAssetType::AT_LSL_TEXT;
        const bool in_object = object_id.notNull();
        LLViewerRegion* region = in_object ? FSMCPTools::objectById(object_id)->getRegion() : FSMCPTools::region();
        const std::string url = region->getCapability(is_script ? (in_object ? "UpdateScriptTask" : "UpdateScriptAgent")
                                                  : (in_object ? "UpdateNotecardTaskInventory" : "UpdateNotecardAgentInventory"));
        if (url.empty())
        {
            FSMCPTools::fail("This region does not accept the upload.");
        }

        const LLUUID item_id = item->getUUID();
        const LLUUID old_asset = item->getAssetUUID();
        const LLAssetType::EType type = item->getType();
        FSMCPTools::AnswerPtr answer = std::make_shared<FSMCPTools::Answer>();
        auto done = [answer, old_asset, type](LLUUID, LLUUID, LLUUID, LLSD response)
        {
            if (old_asset.notNull())
            {
                LLFileSystem::removeFile(old_asset, type);
            }
            answer->set(response.isMap() ? response : LLSD::emptyMap());
        };
        auto failed = [answer](LLUUID, LLUUID, LLSD, std::string reason)
        {
            answer->set(LLSD().with("failed", reason));
            return false;
        };

        LLResourceUploadInfo::ptr_t info;
        if (is_script)
        {
            info = in_object
                ? std::make_shared<LLScriptAssetUpload>(object_id, item_id, target, running, experience, text, done, failed)
                : std::make_shared<LLScriptAssetUpload>(item_id, target, text, done, failed);
        }
        else if (in_object)
        {
            info = std::make_shared<LLBufferedAssetUploadInfo>(object_id, item_id, type, text, done, failed);
        }
        else
        {
            info = std::make_shared<LLBufferedAssetUploadInfo>(item_id, type, text, done, failed);
        }
        LLViewerAssetUpload::EnqueueInventoryUpload(url, info);

        const LLSD response = FSMCPTools::waitFor(answer, SAVE_TIMEOUT, "Saving");
        if (response.has("failed"))
        {
            FSMCPTools::fail("It was not saved: " + response["failed"].asString());
        }
        LLSD result = llsd::map("item_id", item_id, "saved", true);
        if (is_script)
        {
            result["compiled"] = !response.has("compiled") || response["compiled"].asBoolean();
            if (response["errors"].size() > 0)
            {
                result["errors"] = response["errors"];
            }
        }
        return result;
    }

    std::string notecard_data(LLNotecard& notecard, const std::string& text)
    {
        notecard.setText(text);
        std::ostringstream out;
        notecard.exportStream(out);
        return out.str();
    }

    void check_text(const std::string& text)
    {
        if (text.size() > LLNotecard::MAX_SIZE)
        {
            FSMCPTools::fail(llformat("The text is %d bytes. Scripts and notecards hold at most %d.",
                                      (S32)text.size(), (S32)LLNotecard::MAX_SIZE));
        }
        if (!utf8str_to_wstring(text).empty() && wstring_to_utf8str(utf8str_to_wstring(text)) != text)
        {
            FSMCPTools::fail("The text is not valid UTF-8.");
        }
    }
}

LLSD FSMCPTools::saveText(const LLUUID& object_id, const LLUUID& item_id, const std::string& text)
{
    check_text(text);
    const LLSD where = object_id.notNull() ? llsd::map("object_id", object_id, "item_id", item_id) : llsd::map("item_id", item_id);
    LLPointer<LLViewerInventoryItem> item = new LLViewerInventoryItem(anyItem(where).get());
    if (!gAgent.allowOperation(PERM_MODIFY, item->getPermissions(), GP_OBJECT_MANIPULATE))
    {
        fail("You don't have permission to modify " + item->getName() + ".");
    }
    if (object_id.notNull())
    {
        requireModify(objectById(object_id));
    }

    const std::string before = readText(object_id, item);
    LLSD result;
    if (item->getType() == LLAssetType::AT_LSL_TEXT)
    {
        if (before.compare(0, sizeof(PREPROCESSOR_MARK) - 1, PREPROCESSOR_MARK) == 0
            && text.compare(0, sizeof(PREPROCESSOR_MARK) - 1, PREPROCESSOR_MARK) != 0)
        {
            fail("This script uses Firestorm's preprocessor, which only runs in the script editor. Open it with open_script.");
        }
        std::string target = gSavedSettings.getBOOL("FSSaveInventoryScriptsAsMono") ? "mono" : "lsl2";
        bool running = true;
        LLUUID experience;
        if (object_id.notNull())
        {
            const LLSD state = script_state(object_id, item_id);
            target = state["target"].asString();
            running = state["running"].asBoolean();
            experience = state["experience"].asUUID();
        }
        else if (item->getInventorySubType() == SST_LUA)
        {
            target = "luau";
        }
        const std::string backup = backUp(item, item->getType() == LLAssetType::AT_LSL_TEXT ? "lsl" : "txt", before);
        result = upload_text(object_id, item, text, target, running, experience);
        result["backup"] = backup;
    }
    else
    {
        // Keep the items inside the notecard.
        LLNotecard notecard(LLNotecard::MAX_SIZE);
        const std::string data = loadAsset(object_id, item);
        if (data.compare(0, 19, "Linden text version") == 0)
        {
            std::istringstream in(data);
            notecard.importStream(in);
        }
        const std::string backup = backUp(item, item->getType() == LLAssetType::AT_LSL_TEXT ? "lsl" : "txt", before);
        result = upload_text(object_id, item, notecard_data(notecard, text), "", false, LLUUID::null);
        result["backup"] = backup;
    }
    return result;
}

LLSD FSMCPTools::createText(const LLUUID& object_id, const LLUUID& folder_id, LLAssetType::EType type,
                            const std::string& given_name, const std::string& text, bool lua, bool running)
{
    check_text(text);
    const bool is_script = type == LLAssetType::AT_LSL_TEXT;
    std::string name = given_name;
    LLInventoryObject::correctInventoryName(name);
    if (name.empty())
    {
        fail("Give it a name.");
    }
    const char* perm_key = is_script ? "Scripts" : "Notecards";
    const LLInventoryType::EType inv_type = is_script ? LLInventoryType::IT_LSL : LLInventoryType::IT_NOTECARD;
    const U8 subtype = is_script ? (lua ? SST_LUA : SST_LSL) : 0;
    std::string description;
    LLViewerAssetType::generateDescriptionFor(type, description);
    AnswerPtr answer = std::make_shared<Answer>();

    if (object_id.isNull())
    {
        create_inventory_item(gAgentID, gAgentSessionID, folder_id, LLTransactionID::tnull, name, description, type, inv_type,
            is_script ? subtype : NO_INV_SUBTYPE, LLFloaterPerms::getNextOwnerPerms(perm_key),
            new LLBoostFuncInventoryCallback([answer](const LLUUID& id) { answer->set(id); }));
    }
    else
    {
        LLViewerObject* object = objectById(object_id);
        requireModify(object);
        if (object->getRegion()->getCapability("CreateTaskInventoryItem").empty())
        {
            fail("This region can't create items inside objects.");
        }
        LLPermissions perm;
        perm.init(gAgentID, gAgentID, LLUUID::null, LLUUID::null);
        perm.initMasks(PERM_ALL, PERM_ALL, LLFloaterPerms::getEveryonePerms(perm_key), LLFloaterPerms::getGroupPerms(perm_key),
                       PERM_MOVE | LLFloaterPerms::getNextOwnerPerms(perm_key));
        LLSD params;
        if (is_script)
        {
            params = llsd::map("enabled", running, "vm", lua ? "luau" : "mono");
        }
        object->createInventoryItem(type, inv_type, subtype, name, description, perm, params,
            [answer](bool success, const LLSD& response)
            {
                answer->set(success ? LLSD(response["item_id"].asUUID()) : LLSD().with("message", response["message"]));
            });
    }

    const LLSD created = waitFor(answer, CREATE_TIMEOUT, "Creating " + name);
    if (created.isMap() || created.asUUID().isNull())
    {
        fail("Second Life would not create " + name + ". " + created["message"].asString());
    }
    const LLUUID item_id = created.asUUID();
    LLPointer<LLViewerInventoryItem> item = new LLViewerInventoryItem(item_id, LLUUID::null, name, inv_type);
    item->setType(type);
    LLNotecard notecard(LLNotecard::MAX_SIZE);
    const std::string target = lua ? "luau" : (object_id.notNull() || gSavedSettings.getBOOL("FSSaveInventoryScriptsAsMono")) ? "mono" : "lsl2";
    LLSD result = upload_text(object_id, item, is_script ? text : notecard_data(notecard, text), target, running, LLUUID::null);
    result["name"] = name;
    return result;
}

std::vector<FSMCPTools::TextItem> FSMCPTools::textItems(const LLSD& args)
{
    auto is_text = [](const LLInventoryItem* item)
    {
        return item->getType() == LLAssetType::AT_LSL_TEXT || item->getType() == LLAssetType::AT_NOTECARD;
    };
    std::vector<TextItem> result;
    if (args.has("object_id"))
    {
        for (const LLPointer<LLViewerInventoryItem>& item : objectContents(args["object_id"].asUUID()))
        {
            if (is_text(item))
            {
                result.push_back({ item, item->getName() });
            }
        }
        return result;
    }
    if (!args.has("folder_id"))
    {
        fail("Give a folder_id or an object_id.");
    }
    const LLUUID folder = inventoryFolder(args, "folder_id", LLAssetType::AT_NONE);
    loadFolder(folder);
    LLInventoryModel::cat_array_t folders;
    LLInventoryModel::item_array_t items;
    gInventory.collectDescendents(folder, folders, items, LLInventoryModel::EXCLUDE_TRASH);
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        if (is_text(item) && !item->getIsLinkType())
        {
            result.push_back({ item, make_inventory_path(item->getUUID()) });
        }
    }
    return result;
}

void FSMCPTools::onScriptRunning(const LLUUID&, const LLUUID& item_id, bool running, const std::string& compile_target)
{
    if (sScriptState.size() > 100)
    {
        sScriptState.clear(); // answers to the user's own editors
    }
    sScriptState[item_id] = llsd::map("running", running, "target", compile_target);
}

// ---- Files ----

std::string FSMCPTools::allowedPath(const std::string& path)
{
    std::error_code error;
    // Resolves links and "..", so a path can't lead out of an allowed folder.
    const std::filesystem::path real = std::filesystem::weakly_canonical(fsyspath(path), error);
    if (error || !fsyspath(path).is_absolute())
    {
        fail("Give the full path.");
    }
    std::istringstream folders(gSavedSettings.getString("FSMCPFolders"));
    std::string line;
    while (std::getline(folders, line))
    {
        LLStringUtil::trim(line);
        if (line.empty())
        {
            continue;
        }
        const std::filesystem::path folder = std::filesystem::weakly_canonical(fsyspath(line), error);
        if (!error && folder.has_relative_path())
        {
            const auto ends = std::mismatch(folder.begin(), folder.end(), real.begin(), real.end());
            if (ends.first == folder.end() || (std::next(ends.first) == folder.end() && ends.first->empty()))
            {
                return fsyspath(real).string();
            }
        }
    }
    fail("Agents may not use " + path + ". The user can allow its folder in Preferences > MCP.");
}

std::string FSMCPTools::readFile(const std::string& path, size_t most_bytes)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(fsyspath(path), error);
    if (error || !std::filesystem::is_regular_file(fsyspath(path), error))
    {
        fail("There is no file " + path + ".");
    }
    if (size > most_bytes)
    {
        fail(path + " is too large.");
    }
    llifstream in(path, std::ios::in | std::ios::binary);
    std::ostringstream data;
    data << in.rdbuf();
    if (!in)
    {
        // An empty file sets the fail bit on the output side only.
        fail(path + " could not be read.");
    }
    return data.str();
}

void FSMCPTools::writeFile(const std::string& path, const std::string& data)
{
    llofstream out(path, std::ios::out | std::ios::binary | std::ios::trunc);
    out << data;
    out.close();
    if (!out)
    {
        fail(path + " could not be written.");
    }
}

std::string FSMCPTools::safeFileName(const std::string& name)
{
    std::string result = gDirUtilp->getScrubbedFileName(name);
    LLStringUtil::trim(result);
    while (!result.empty() && result.front() == '.')
    {
        result.erase(0, 1);
    }
    return result.empty() ? "unnamed" : result.substr(0, 120);
}

std::string FSMCPTools::temporaryFile(const std::string& extension)
{
    return gDirUtilp->getExpandedFilename(LL_PATH_TEMP, "mcp_" + LLUUID::generateNewID().asString() + extension);
}

// ---- Money ----

S32 FSMCPTools::spentToday()
{
    return gSavedPerAccountSettings.getString("FSMCPSpentDate") == today() ? gSavedPerAccountSettings.getS32("FSMCPSpent") : 0;
}

void FSMCPTools::spend(S32 amount)
{
    if (amount < 0)
    {
        fail("The amount can't be negative.");
    }
    const S32 spent = spentToday();
    const S32 most = gSavedSettings.getS32("FSMCPDailyLimit");
    if (amount > most - spent)
    {
        fail(llformat("That would pass the daily limit of L$%d (L$%d already used). The user can change it in Preferences > MCP.", most, spent));
    }
    gSavedPerAccountSettings.setString("FSMCPSpentDate", today());
    gSavedPerAccountSettings.setS32("FSMCPSpent", spent + amount);
}

// ---- Jobs ----

LLSD FSMCPTools::startJob(const std::string& what, S32 total, std::function<void(JobPtr)> work)
{
    JobPtr job = std::make_shared<Job>();
    job->what = what;
    job->total = total;
    const LLUUID id = LLUUID::generateNewID();
    sJobs[id] = job;
    LLCoros::instance().launch("FSMCPTools::job", [job, work]()
    {
        try
        {
            work(job);
        }
        catch (const LLCoros::Stop&)
        {
            throw;
        }
        catch (const std::exception& e)
        {
            job->problems.append(e.what());
        }
        job->finished = true;
    });
    return llsd::map("job_id", id, "what", what, "total", total);
}

LLSD FSMCPTools::jobStatus(const LLUUID& id)
{
    LLSD jobs = LLSD::emptyArray();
    for (const auto& [job_id, job] : sJobs)
    {
        if (id.isNull() || id == job_id)
        {
            jobs.append(llsd::map("job_id", job_id, "what", job->what, "done", job->done, "total", job->total,
                                  "finished", job->finished, "cancelled", job->cancelled, "problems", job->problems));
        }
    }
    if (id.notNull() && jobs.size() == 0)
    {
        fail("There is no such job.");
    }
    return llsd::map("jobs", jobs);
}

void FSMCPTools::cancelJob(const LLUUID& id)
{
    const auto found = sJobs.find(id);
    if (found == sJobs.end())
    {
        fail("There is no such job.");
    }
    found->second->cancelled = true;
}

// ---- Running ----

LLSD FSMCPTools::callTool(const std::string& name, const LLSD& args)
{
    static const Registry tools = []
    {
        Registry all;
        registerScriptTools(all);
        registerInventoryTools(all);
        registerObjectTools(all);
        registerBuildTools(all);
        registerMaterialTools(all);
        registerAvatarTools(all);
        registerSocialTools(all);
        registerLandTools(all);
        registerEnvironmentTools(all);
        registerTransferTools(all);
        registerDisplayTools(all);
        return all;
    }();
    const auto found = tools.find(name);
    if (found == tools.end())
    {
        fail("This Firestorm has no tool named " + name + ".");
    }
    return found->second(args);
}

LLSD FSMCPTools::run(const std::string& name, const LLSD& args)
{
    try
    {
        const LLSD result = callTool(name, args);
        return result.isMap() ? result : llsd::map("result", result.isUndefined() ? LLSD("Done.") : result);
    }
    catch (const LLCoros::Stop&)
    {
        throw; // Firestorm is closing
    }
    catch (const std::exception& e)
    {
        return llsd::map("error", e.what());
    }
}

// ---- Events ----

void FSMCPTools::addEvent(const std::string& kind, LLSD event)
{
    event["number"] = ++sLastEvent;
    event["kind"] = kind;
    event["time"] = LLDate::now().toLocalDateString("%Y-%m-%d %H:%M:%S");
    sEvents.push_back(event);
    if (sEvents.size() > MAX_EVENTS)
    {
        sEvents.pop_front();
    }
}

LLSD FSMCPTools::getEvents(S32 since, S32 most, const std::function<bool(const LLSD&)>& wanted)
{
    std::vector<LLSD> found;
    for (auto it = sEvents.rbegin(); it != sEvents.rend() && (*it)["number"].asInteger() > since && (S32)found.size() < most; ++it)
    {
        if (wanted(*it))
        {
            found.push_back(*it);
        }
    }
    LLSD events = LLSD::emptyArray();
    for (auto it = found.rbegin(); it != found.rend(); ++it)
    {
        events.append(*it);
    }
    return llsd::map("events", events, "latest", sLastEvent);
}

void FSMCPTools::onChat(const LLChat& chat)
{
    if (chat.mText.empty())
    {
        return;
    }
    const bool error = chat.mChatType == CHAT_TYPE_DEBUG_MSG;
    LLSD event = llsd::map("from", chat.mFromName, "from_id", chat.mFromID, "text", chat.mText);
    if (error)
    {
        event["channel"] = chat.mText.find("Script run-time error") != std::string::npos ? "error" : "debug";
    }
    addEvent(error ? "script_error" : "chat", event);
}

void FSMCPTools::onInstantMessage(const LLSD& message)
{
    const bool group = message["session_type"].asInteger() == LLIMModel::LLIMSession::GROUP_SESSION;
    addEvent(group ? "group_chat" : "im", llsd::map("from", message["from"], "from_id", message["from_id"],
                             "session_id", message["session_id"], "text", message["message"]));
}
