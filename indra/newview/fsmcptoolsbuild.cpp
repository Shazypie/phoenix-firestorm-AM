/**
 * @file fsmcptoolsbuild.cpp
 * @brief MCP tools for building.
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

#include "fscommon.h"
#include "llagent.h"
#include "llfloatertools.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llparcel.h"
#include "llsdutil.h"
#include "llsdutil_math.h"
#include "llselectmgr.h"
#include "llsurface.h"
#include "lltooldraganddrop.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llvograss.h"
#include "llvolumemessage.h"
#include "llvotree.h"
#include "llvovolume.h"
#include "llworld.h"
#include "message.h"
#include "rlvactions.h"
#include "roles_constants.h"

#include <algorithm>
#include <set>

using namespace FSMCPTools;

namespace
{
    constexpr F32 REGION_TIMEOUT = 15.f; // seconds for the region to carry out an edit

    void add_local_id(LLViewerObject* object)
    {
        gMessageSystem->addU32Fast(_PREHASH_ObjectLocalID, object->getLocalID());
    }

    void require_own(LLViewerObject* object, const std::string& to_do)
    {
        if (!object->permYouOwner() && !(object->permGroupOwner() && gAgent.hasPowerInGroup(object->mOwnerID, GP_OBJECT_MANIPULATE)))
        {
            fail("Only the owner can " + to_do + ".");
        }
    }

    void require_world_object(LLViewerObject* object)
    {
        if (object->isAttachment())
        {
            fail("This object is worn. Detach it first, or use the attachment tools.");
        }
    }

    // ---- Creating ----

    LLVector3 place_for(const LLSD& args)
    {
        LLVector3 position;
        if (args.has("position"))
        {
            position = vec3(args["position"]);
        }
        else
        {
            position = gAgent.getPositionAgent() + gAgent.getAtAxis() * 2.f;
        }
        const F32 width = region()->getWidth();
        if (position.mV[VX] < 0.f || position.mV[VY] < 0.f || position.mV[VX] > width || position.mV[VY] > width
            || position.mV[VZ] < 0.f || position.mV[VZ] > LLWorld::getInstance()->getRegionMaxHeight())
        {
            fail("That position is outside the region.");
        }
        return position;
    }

    std::set<LLUUID> own_roots()
    {
        std::set<LLUUID> found;
        for (S32 i = 0; i < gObjectList.getNumObjects(); ++i)
        {
            LLViewerObject* object = gObjectList.getObject(i);
            if (object && !object->isDead() && !object->isAvatar() && object->isRootEdit() && !object->isAttachment() && object->permYouOwner())
            {
                found.insert(object->getID());
            }
        }
        return found;
    }

    // The new object of yours nearest to where it should be.
    LLUUID wait_for_new(const std::set<LLUUID>& before, const LLVector3& position)
    {
        LLUUID result;
        waitUntil(REGION_TIMEOUT, [&]
        {
            F32 nearest = 10.f;
            for (const LLUUID& id : own_roots())
            {
                LLViewerObject* object = gObjectList.findObject(id);
                const F32 distance = (object->getPositionRegion() - position).length();
                if (!before.count(id) && distance < nearest)
                {
                    nearest = distance;
                    result = id;
                }
            }
            return result.notNull();
        });
        if (result.isNull())
        {
            fail("No new object appeared. You may not be allowed to build here, or the land may be full.");
        }
        return result;
    }

    struct Shape
    {
        U8 profile;
        U8 path;
        F32 begin_s;
        F32 end_s;
        F32 end_t;
        F32 ratio_x;
        F32 ratio_y;
        F32 shear_x;
        bool upright; // sphere, torus, tube and ring are created lying on their side
    };

    const std::map<std::string, Shape> SHAPES = {
        { "box",           { LL_PCODE_PROFILE_SQUARE,      LL_PCODE_PATH_LINE,   0.f,   1.f,   1.f,  1.f, 1.f,   0.f,  false } },
        { "prism",         { LL_PCODE_PROFILE_SQUARE,      LL_PCODE_PATH_LINE,   0.f,   1.f,   1.f,  0.f, 1.f,   -0.5f, false } },
        { "pyramid",       { LL_PCODE_PROFILE_SQUARE,      LL_PCODE_PATH_LINE,   0.f,   1.f,   1.f,  0.f, 0.f,   0.f,  false } },
        { "tetrahedron",   { LL_PCODE_PROFILE_EQUALTRI,    LL_PCODE_PATH_LINE,   0.f,   1.f,   1.f,  0.f, 0.f,   0.f,  false } },
        { "cylinder",      { LL_PCODE_PROFILE_CIRCLE,      LL_PCODE_PATH_LINE,   0.f,   1.f,   1.f,  1.f, 1.f,   0.f,  false } },
        { "half_cylinder", { LL_PCODE_PROFILE_CIRCLE,      LL_PCODE_PATH_LINE,   0.25f, 0.75f, 1.f,  1.f, 1.f,   0.f,  false } },
        { "cone",          { LL_PCODE_PROFILE_CIRCLE,      LL_PCODE_PATH_LINE,   0.f,   1.f,   1.f,  0.f, 0.f,   0.f,  false } },
        { "half_cone",     { LL_PCODE_PROFILE_CIRCLE,      LL_PCODE_PATH_LINE,   0.25f, 0.75f, 1.f,  0.f, 0.f,   0.f,  false } },
        { "sphere",        { LL_PCODE_PROFILE_CIRCLE_HALF, LL_PCODE_PATH_CIRCLE, 0.f,   1.f,   1.f,  1.f, 1.f,   0.f,  true } },
        { "half_sphere",   { LL_PCODE_PROFILE_CIRCLE_HALF, LL_PCODE_PATH_CIRCLE, 0.f,   1.f,   0.5f, 1.f, 1.f,   0.f,  false } },
        { "torus",         { LL_PCODE_PROFILE_CIRCLE,      LL_PCODE_PATH_CIRCLE, 0.f,   1.f,   1.f,  1.f, 0.25f, 0.f,  true } },
        { "tube",          { LL_PCODE_PROFILE_SQUARE,      LL_PCODE_PATH_CIRCLE, 0.f,   1.f,   1.f,  1.f, 0.25f, 0.f,  true } },
        { "ring",          { LL_PCODE_PROFILE_EQUALTRI,    LL_PCODE_PATH_CIRCLE, 0.f,   1.f,   1.f,  1.f, 0.25f, 0.f,  true } },
    };

    LLVolumeParams volume_for(const Shape& shape)
    {
        LLVolumeParams params;
        params.setType(shape.profile, shape.path);
        params.setBeginAndEndS(shape.begin_s, shape.end_s);
        params.setBeginAndEndT(0.f, shape.end_t);
        params.setRatio(shape.ratio_x, shape.ratio_y);
        params.setShear(shape.shear_x, 0.f);
        return params;
    }

    void check_size(const LLVector3& size)
    {
        const F32 least = LLWorld::getInstance()->getRegionMinPrimScale();
        const F32 most = LLWorld::getInstance()->getRegionMaxPrimScale();
        for (S32 i = 0; i < 3; ++i)
        {
            if (size.mV[i] < least || size.mV[i] > most)
            {
                fail(llformat("Sizes must be between %.3f and %.1f metres.", least, most));
            }
        }
    }

    void send_object_add(LLPCode pcode, const LLVolumeParams* volume, const LLVector3& position, const LLVector3& size,
                         const LLQuaternion& rotation, U8 state)
    {
        if (!RlvActions::canRez())
        {
            fail("RLV restrictions stop you from creating objects.");
        }
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(_PREHASH_ObjectAdd);
        msg->nextBlockFast(_PREHASH_AgentData);
        msg->addUUIDFast(_PREHASH_AgentID, gAgentID);
        msg->addUUIDFast(_PREHASH_SessionID, gAgentSessionID);
        msg->addUUIDFast(_PREHASH_GroupID, FSCommon::getGroupForRezzing());
        msg->nextBlockFast(_PREHASH_ObjectData);
        msg->addU8Fast(_PREHASH_Material, LL_MCODE_WOOD);
        msg->addU32Fast(_PREHASH_AddFlags, 0);
        LLVolumeMessage::packVolumeParams(volume, msg);
        msg->addU8Fast(_PREHASH_PCode, pcode);
        msg->addVector3Fast(_PREHASH_Scale, size);
        msg->addQuatFast(_PREHASH_Rotation, rotation);
        msg->addVector3Fast(_PREHASH_RayStart, position);
        msg->addVector3Fast(_PREHASH_RayEnd, position);
        msg->addU8Fast(_PREHASH_BypassRaycast, 1);
        msg->addU8Fast(_PREHASH_RayEndIsIntersection, 0);
        msg->addU8Fast(_PREHASH_State, state);
        msg->addUUIDFast(_PREHASH_RayTargetID, LLUUID::null);
        msg->sendReliable(region()->getHost());
    }

    void send_name(LLViewerObject* object, const std::string& name)
    {
        sendObjects("ObjectName", { object }, false, [&name](LLViewerObject* o)
        {
            gMessageSystem->addU32Fast(_PREHASH_LocalID, o->getLocalID());
            gMessageSystem->addStringFast(_PREHASH_Name, name);
        });
    }

    LLSD create_prim(const LLSD& args)
    {
        const Shape& shape = SHAPES.at(args["shape"].asString());
        const LLVector3 position = place_for(args);
        const LLVector3 size = args.has("size") ? vec3(args["size"]) : LLVector3(0.5f, 0.5f, 0.5f);
        check_size(size);
        LLQuaternion rotation;
        if (args.has("rotation"))
        {
            rotation = fromDegrees(args["rotation"]);
        }
        else if (shape.upright)
        {
            rotation.setAngleAxis(F_PI_BY_TWO, LLVector3::y_axis);
        }
        const LLVolumeParams volume = volume_for(shape);
        const std::set<LLUUID> before = own_roots();
        send_object_add(LL_PCODE_VOLUME, &volume, position, size, rotation, 0);
        const LLUUID id = wait_for_new(before, position);

        LLViewerObject* object = objectById(id);
        object->setPositionEdit(position);
        sendTransform(object, UPD_POSITION);
        if (args.has("name"))
        {
            send_name(object, args["name"].asString());
        }
        return llsd::map("object_id", id);
    }

    template <typename Table>
    U8 species_number(const Table& table, const std::string& wanted, const char* kind)
    {
        std::string names;
        for (const auto& [number, data] : table)
        {
            std::string name = data->mName, want = wanted;
            LLStringUtil::toLower(name);
            LLStringUtil::toLower(want);
            if (want.empty() || name == want)
            {
                return (U8)number;
            }
            names += (names.empty() ? "" : ", ") + data->mName;
        }
        fail(std::string("There is no such ") + kind + ". Choose from: " + names + ".");
    }

    LLSD create_plant(const LLSD& args)
    {
        const bool tree = args["kind"].asString() == "tree";
        const U8 species = tree ? species_number(LLVOTree::sSpeciesTable, args["species"].asString(), "tree")
                                : species_number(LLVOGrass::sSpeciesTable, args["species"].asString(), "grass");
        LLVector3 position = place_for(args);
        if (!args.has("position"))
        {
            position.mV[VZ] = region()->getLandHeightRegion(position);
        }
        const std::set<LLUUID> before = own_roots();
        send_object_add(tree ? LL_PCODE_LEGACY_TREE : LL_PCODE_LEGACY_GRASS, nullptr, position,
                        tree ? LLVector3(0.5f, 0.5f, 0.5f) : LLVector3(10.f, 10.f, 1.f), LLQuaternion(), species);
        return llsd::map("object_id", wait_for_new(before, position));
    }

    LLSD rez_object(const LLSD& args)
    {
        LLViewerInventoryItem* item = inventoryItem(args["item_id"].asUUID());
        if (item->getType() != LLAssetType::AT_OBJECT)
        {
            fail(item->getName() + " is not an object.");
        }
        if (get_is_item_worn(item))
        {
            fail(item->getName() + " is being worn. Take it off first.");
        }
        if (!RlvActions::canRez())
        {
            fail("RLV restrictions stop you from placing objects.");
        }
        const LLVector3 position = place_for(args);
        const bool copy = item->getPermissions().allowCopyBy(gAgentID);
        const LLUUID item_id = item->getUUID();
        const std::set<LLUUID> before = own_roots();

        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(_PREHASH_RezObject);
        msg->nextBlockFast(_PREHASH_AgentData);
        msg->addUUIDFast(_PREHASH_AgentID, gAgentID);
        msg->addUUIDFast(_PREHASH_SessionID, gAgentSessionID);
        msg->addUUIDFast(_PREHASH_GroupID, FSCommon::getGroupForRezzing());
        msg->nextBlock("RezData");
        msg->addUUIDFast(_PREHASH_FromTaskID, LLUUID::null);
        msg->addU8Fast(_PREHASH_BypassRaycast, 1);
        msg->addVector3Fast(_PREHASH_RayStart, position);
        msg->addVector3Fast(_PREHASH_RayEnd, position);
        msg->addUUIDFast(_PREHASH_RayTargetID, LLUUID::null);
        msg->addBOOLFast(_PREHASH_RayEndIsIntersection, false);
        msg->addBOOLFast(_PREHASH_RezSelected, false);
        msg->addBOOLFast(_PREHASH_RemoveItem, !copy);
        pack_permissions_slam(msg, item->getFlags(), item->getPermissions());
        msg->nextBlockFast(_PREHASH_InventoryData);
        item->packMessage(msg);
        msg->sendReliable(region()->getHost());
        if (!copy)
        {
            // As when the user drags it out: the region puts it back if this fails.
            gInventory.deleteObject(item_id);
            gInventory.notifyObservers();
        }
        return llsd::map("object_id", wait_for_new(before, position), "left_inventory", !copy);
    }

    LLSD duplicate_object(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        require_world_object(root);
        if (!root->permCopy() || !RlvActions::canRez())
        {
            fail("You can't copy this object.");
        }
        const LLUUID id = root->getID();
        const LLVector3 offset = vec3(args["offset"]);
        const S32 count = args.has("count") ? llclamp(args["count"].asInteger(), 1, 50) : 1;
        const LLVector3 start = root->getPositionRegion();
        LLSD copies = LLSD::emptyArray();
        for (S32 i = 1; i <= count; ++i)
        {
            const std::set<LLUUID> before = own_roots();
            sendObjects("ObjectDuplicate", { objectById(id) }, true, add_local_id, [&]
            {
                gMessageSystem->nextBlockFast(_PREHASH_SharedData);
                gMessageSystem->addVector3Fast(_PREHASH_Offset, offset * (F32)i);
                gMessageSystem->addU32Fast(_PREHASH_DuplicateFlags, 0);
            });
            copies.append(wait_for_new(before, start + offset * (F32)i));
        }
        return llsd::map("object_ids", copies);
    }

    LLSD derez(const LLSD& args, EDeRezDestination destination)
    {
        LLViewerObject* root = rootObject(args);
        require_world_object(root);
        const LLUUID id = root->getID();
        const Properties p = propertiesOf(root);
        root = objectById(id);
        const bool copy = destination == DRD_ACQUIRE_TO_AGENT_INVENTORY;
        const bool allowed = !root->isPermanentEnforced()
            && (copy ? root->permCopy() && p.permissions.allowTransferTo(gAgentID)
                     : (p.permissions.getOwner() == gAgentID || (p.permissions.allowTransferTo(gAgentID) && root->permModify())));
        if (!allowed || (!copy && !RlvActions::canEdit(root)))
        {
            fail(copy ? "You can't take a copy of this object." : "You can't take this object.");
        }
        if (!copy && p.permissions.getOwner() != gAgentID)
        {
            fail("This object belongs to someone else, so agents may not take it.");
        }
        const LLUUID folder = destination == DRD_TRASH ? gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH)
                                                       : inventoryFolder(args, "folder_id", LLAssetType::AT_OBJECT);
        const LLUUID transaction = LLUUID::generateNewID();
        LLMessageSystem* msg = gMessageSystem;
        sendObjects("DeRezObject", { root }, false, add_local_id, [&]
        {
            msg->nextBlockFast(_PREHASH_AgentBlock);
            msg->addUUIDFast(_PREHASH_GroupID, gAgent.getGroupID());
            msg->addU8Fast(_PREHASH_Destination, (U8)destination);
            msg->addUUIDFast(_PREHASH_DestinationID, folder);
            msg->addUUIDFast(_PREHASH_TransactionID, transaction);
            msg->addU8Fast(_PREHASH_PacketCount, 1);
            msg->addU8Fast(_PREHASH_PacketNumber, 0);
        });
        if (!copy && !waitUntil(REGION_TIMEOUT, [&id] { return !gObjectList.findObject(id); }))
        {
            fail("The object is still there. The region may have refused.");
        }
        return llsd::map("ok", true, "name", p.name, "folder_id", folder);
    }

    // ---- Moving ----

    void require_move(LLViewerObject* object)
    {
        if ((!object->permMove() && !object->permModify()) || object->isPermanentEnforced() || !RlvActions::canEdit(object))
        {
            fail("You can't move this object. It may be locked.");
        }
        if (object != object->getRootEdit())
        {
            requireModify(object);
        }
    }

    U8 whole(LLViewerObject* object, const LLSD& args)
    {
        return object->isRootEdit() && !args.has("link") ? UPD_LINKED_SETS : UPD_NONE;
    }

    LLSD transform_result(const LLUUID& id)
    {
        LLViewerObject* object = objectById(id);
        return llsd::map("object_id", id, "position", ll_sd_from_vector3(object->getPositionEdit()),
                         "rotation", ll_sd_from_vector3(toDegrees(object->getRotationEdit())),
                         "size", ll_sd_from_vector3(object->getScale()));
    }

    // Moves, turns or resizes one object or part, with what is in args.
    LLSD transform(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        require_move(object);
        const LLUUID id = object->getID();
        U8 flags = whole(object, args);
        if (args.has("position") || args.has("offset"))
        {
            LLVector3 position = args.has("position") ? vec3(args["position"]) : object->getPositionEdit();
            if (args.has("offset"))
            {
                position += vec3(args["offset"]);
            }
            if (object->isRootEdit() && !object->isAttachment())
            {
                place_for(llsd::map("position", ll_sd_from_vector3(position)));
            }
            object->setPositionEdit(position);
            flags |= UPD_POSITION;
        }
        if (args.has("rotation") || args.has("by"))
        {
            LLQuaternion rotation = args.has("rotation") ? fromDegrees(args["rotation"]) : object->getRotationEdit();
            if (args.has("by"))
            {
                rotation = rotation * fromDegrees(args["by"]);
            }
            object->setRotation(rotation);
            flags |= UPD_ROTATION;
        }
        if (args.has("size"))
        {
            requireModify(object);
            const LLVector3 size = vec3(args["size"]);
            check_size(size);
            object->setScale(size);
            // Resizing with the whole-set flag would stretch every part.
            flags = (U8)((flags & ~UPD_LINKED_SETS) | UPD_SCALE | UPD_POSITION);
        }
        if (!(flags & (UPD_POSITION | UPD_ROTATION | UPD_SCALE)))
        {
            fail("Say where to move it, how to turn it, or what size to make it.");
        }
        sendTransform(object, flags);
        waitUntil(1.f, [] { return false; });
        return transform_result(id);
    }

    LLSD scale_object(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        const LLUUID id = object->getID();
        if (args.has("size") == args.has("factor"))
        {
            fail("Give either size or factor.");
        }
        const bool all = whole(object, args) && args.has("factor");
        uuid_vec_t scaled{ id };
        if (all)
        {
            scaled.clear();
            for (LLViewerObject* each : linkset(object))
            {
                check_size(each->getScale() * (F32)args["factor"].asReal());
                scaled.push_back(each->getID());
            }
        }
        const bool stretch = !args.has("stretch_textures") || args["stretch_textures"].asBoolean();
        Selecting selecting(scaled, true);
        LLSelectMgr::getInstance()->saveSelectedObjectTransform(SELECT_ACTION_TYPE_PICK); // remembers texture density
        object = objectById(id);
        if (args.has("size"))
        {
            LLSD one = args;
            one.erase("stretch_textures");
            transform(one);
        }
        else
        {
            const F32 factor = (F32)args["factor"].asReal();
            for (const LLUUID& each : scaled)
            {
                LLViewerObject* p = objectById(each);
                const LLVector3 size = p->getScale() * factor;
                check_size(size);
                p->setScale(size);
                if (p != object)
                {
                    p->setPositionEdit(p->getPositionEdit() * factor);
                }
            }
            sendTransform(object, UPD_SCALE | UPD_POSITION | UPD_UNIFORM | (all ? UPD_LINKED_SETS : UPD_NONE));
            waitUntil(1.f, [] { return false; });
        }
        LLSelectMgr::getInstance()->adjustTexturesByScale(true, stretch);
        return transform_result(id);
    }

    LLSD align_objects(const LLSD& args)
    {
        const uuid_vec_t list = ids(args["object_ids"]);
        if (list.size() < 2)
        {
            fail("Give at least two objects.");
        }
        const std::string axis_name = args["axis"].asString();
        const S32 axis = axis_name == "x" ? VX : axis_name == "y" ? VY : VZ;
        const std::string edge = args["edge"].asString();
        auto line = [&](LLViewerObject* object)
        {
            // Rotated objects: measure along the region's axes.
            LLBBox box = object->getBoundingBoxAgent();
            const LLVector3 half = box.getExtentLocal() * 0.5f;
            const LLQuaternion rotation = box.getRotation();
            F32 reach = 0.f;
            for (S32 i = 0; i < 3; ++i)
            {
                LLVector3 side;
                side.mV[i] = half.mV[i];
                reach += fabsf((side * rotation).mV[axis]);
            }
            const F32 center = box.getCenterAgent().mV[axis];
            return edge == "min" ? center - reach : edge == "max" ? center + reach : center;
        };
        for (const LLUUID& id : list)
        {
            LLViewerObject* object = objectById(id)->getRootEdit();
            require_world_object(object);
            require_move(object);
        }
        const F32 target = line(objectById(list[0])->getRootEdit());
        for (size_t i = 1; i < list.size(); ++i)
        {
            LLViewerObject* object = objectById(list[i])->getRootEdit();
            LLVector3 position = object->getPositionEdit();
            position.mV[axis] += target - line(object);
            object->setPositionEdit(position);
            sendTransform(object, UPD_POSITION | UPD_LINKED_SETS);
        }
        return LLSD();
    }

    LLSD snap_to_grid(const LLSD& args)
    {
        LLViewerObject* object = rootObject(args);
        require_world_object(object);
        const F32 grid = args.has("grid") ? (F32)args["grid"].asReal() : gSavedSettings.getF32("GridResolution");
        if (grid < 0.001f || grid > 64.f)
        {
            fail("The grid must be between 0.001 and 64 metres.");
        }
        LLVector3 position = object->getPositionEdit();
        for (S32 i = 0; i < 3; ++i)
        {
            position.mV[i] = ll_round(position.mV[i] / grid) * grid;
        }
        return transform(llsd::map("object_id", object->getID(), "position", ll_sd_from_vector3(position)));
    }

    LLSD set_grid_options(const LLSD& args)
    {
        if (args.has("mode"))
        {
            const std::string mode = args["mode"].asString();
            const EGridMode value = mode == "world" ? GRID_MODE_WORLD : mode == "local" ? GRID_MODE_LOCAL : GRID_MODE_REF_OBJECT;
            gSavedSettings.setS32("GridMode", (S32)value);
            LLSelectMgr::getInstance()->setGridMode(value);
        }
        auto number = [&args](const char* key, const char* setting, F32 least, F32 most)
        {
            if (args.has(key))
            {
                gSavedSettings.setF32(setting, llclamp((F32)args[key].asReal(), least, most));
            }
        };
        number("size", "GridResolution", 0.001f, 64.f);
        number("extent", "GridDrawSize", 1.f, 50.f);
        number("opacity", "GridOpacity", 0.f, 1.f);
        if (args.has("snap"))
        {
            gSavedSettings.setBOOL("SnapEnabled", args["snap"].asBoolean());
        }
        if (args.has("sub_units"))
        {
            gSavedSettings.setBOOL("GridSubUnit", args["sub_units"].asBoolean());
        }
        return llsd::map("size", gSavedSettings.getF32("GridResolution"), "extent", gSavedSettings.getF32("GridDrawSize"),
                         "opacity", gSavedSettings.getF32("GridOpacity"), "snap", gSavedSettings.getBOOL("SnapEnabled"));
    }

    LLSD copy_transform(const LLSD& args)
    {
        const std::string what = args["what"].asString();
        const LLSD from = transform_result(args["object_id"].asUUID());
        for (const LLUUID& id : ids(args["target_ids"]))
        {
            LLSD to = llsd::map("object_id", id);
            for (const char* key : { "position", "rotation", "size" })
            {
                if (what == key || what == "all")
                {
                    to[key] = from[key];
                }
            }
            transform(to);
        }
        return LLSD();
    }

    // ---- Linking ----

    void check_linkable(const std::vector<LLViewerObject*>& roots)
    {
        S32 parts = 0;
        for (LLViewerObject* object : roots)
        {
            require_world_object(object);
            requireModify(object);
            if (object->mOwnerID != roots.front()->mOwnerID)
            {
                fail("Objects with different owners can't be linked.");
            }
            if (object->getPCode() != LL_PCODE_VOLUME)
            {
                fail("Trees and grass can't be linked.");
            }
            parts += (S32)linkset(object).size();
        }
        if (roots.size() < 2)
        {
            fail("Give at least two separate objects.");
        }
        if (parts > LLWorld::getInstance()->getMaxLinkedPrims() + 1)
        {
            fail(llformat("That would be %d parts. An object can have at most %d.", parts, LLWorld::getInstance()->getMaxLinkedPrims() + 1));
        }
    }

    // Links whole objects. The first becomes the root.
    void link(const uuid_vec_t& roots)
    {
        std::vector<LLViewerObject*> objects;
        for (const LLUUID& id : roots)
        {
            LLViewerObject* root = objectById(id)->getRootEdit();
            if (std::find(objects.begin(), objects.end(), root) == objects.end())
            {
                objects.push_back(root);
            }
        }
        check_linkable(objects);
        const LLUUID new_root = objects.front()->getID();
        uuid_vec_t linked;
        for (LLViewerObject* object : objects)
        {
            linked.push_back(object->getID());
        }
        sendObjects("ObjectLink", objects, false, add_local_id);
        const bool ok = waitUntil(REGION_TIMEOUT, [&]
        {
            return std::all_of(linked.begin(), linked.end(), [&](const LLUUID& id)
            {
                LLViewerObject* object = gObjectList.findObject(id);
                return object && object->getRootEdit()->getID() == new_root;
            });
        });
        if (!ok)
        {
            fail("The region did not link them. They may be too far apart.");
        }
    }

    void unlink(const LLUUID& root_id, const uuid_vec_t& parts)
    {
        std::vector<LLViewerObject*> objects;
        LLViewerObject* root = objectById(root_id);
        require_world_object(root);
        requireModify(root);
        for (const LLUUID& id : parts)
        {
            objects.push_back(objectById(id));
        }
        sendObjects("ObjectDelink", objects, false, add_local_id);
        const bool ok = waitUntil(REGION_TIMEOUT, [&]
        {
            return std::all_of(parts.begin(), parts.end(), [](const LLUUID& id)
            {
                LLViewerObject* object = gObjectList.findObject(id);
                return object && object->isRootEdit();
            });
        });
        if (!ok)
        {
            fail("The region did not unlink all the parts.");
        }
    }

    uuid_vec_t part_ids(LLViewerObject* root)
    {
        uuid_vec_t list;
        for (LLViewerObject* object : linkset(root))
        {
            list.push_back(object->getID());
        }
        return list;
    }

    LLSD linkset_result(const LLUUID& root)
    {
        return llsd::map("object_id", root, "parts_in_link_order", toSD(part_ids(objectById(root))));
    }

    LLSD link_objects(const LLSD& args)
    {
        uuid_vec_t list = ids(args["object_ids"]);
        if (args.has("root_id"))
        {
            list.insert(list.begin(), args["root_id"].asUUID());
        }
        if (list.empty())
        {
            fail("Give the objects to link.");
        }
        const LLUUID root = objectById(list.front())->getRootEdit()->getID();
        link(list);
        return linkset_result(root);
    }

    LLSD unlink_part(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID root_id = root->getID();
        uuid_vec_t removed;
        for (const LLSD& number : llsd::inArray(args["links"]))
        {
            if (number.asInteger() == 1)
            {
                fail("Link 1 is the root. Use set_root_part first, or unlink_objects.");
            }
            removed.push_back(partByLink(root, number.asInteger())->getID());
        }
        if (removed.empty())
        {
            fail("Give at least one link number.");
        }
        unlink(root_id, removed);
        LLSD result = linkset_result(root_id);
        result["removed"] = toSD(removed);
        return result;
    }

    LLSD set_root_part(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID wanted = partByLink(root, args["link"].asInteger())->getID();
        uuid_vec_t all = part_ids(root);
        if (wanted == all.front())
        {
            return linkset_result(wanted);
        }
        unlink(all.front(), all);
        all.erase(std::find(all.begin(), all.end(), wanted));
        all.insert(all.begin(), wanted);
        link(all);
        return linkset_result(wanted);
    }

    LLSD select_linked_part(const LLSD& args)
    {
        LLSelectMgr* mgr = LLSelectMgr::getInstance();
        LLViewerObject* object = args.has("object_id") ? objectById(args["object_id"].asUUID()) : mgr->getSelection()->getFirstObject();
        if (!object)
        {
            fail("Give an object_id, or select an object in Firestorm.");
        }
        LLViewerObject* root = object->getRootEdit();
        S32 number = args.has("link") ? args["link"].asInteger() : linkNumber(object);
        if (args.has("step"))
        {
            const S32 count = (S32)linkset(root).size();
            number = (number - 1 + (args["step"].asString() == "next" ? 1 : count - 1)) % count + 1;
        }
        object = partByLink(root, number);
        gSavedSettings.setBOOL("EditLinkedParts", true);
        mgr->deselectAll();
        mgr->selectObjectOnly(object);
        return llsd::map("object_id", object->getID(), "link", number);
    }

    LLSD find_linked_part(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID root_id = root->getID();
        const auto properties = getProperties(part_ids(root));
        std::string wanted = args["name"].asString();
        LLStringUtil::toLower(wanted);
        LLSD found = LLSD::emptyArray();
        S32 number = 0;
        for (LLViewerObject* object : linkset(objectById(root_id)))
        {
            ++number;
            const auto p = properties.find(object->getID());
            std::string name = p == properties.end() ? std::string() : p->second.name;
            const std::string shown = name;
            LLStringUtil::toLower(name);
            const LLVector3 size = object->getScale();
            const F32 longest = llmax(size.mV[VX], size.mV[VY], size.mV[VZ]);
            bool uses = !args.has("asset_id");
            for (S32 te = 0; !uses && te < object->getNumTEs(); ++te)
            {
                uses = object->getTE(te)->getID() == args["asset_id"].asUUID()
                    || object->getRenderMaterialID((U8)te) == args["asset_id"].asUUID();
            }
            if (uses && (wanted.empty() || name.find(wanted) != std::string::npos)
                && (!args.has("scripted") || object->flagScripted() == args["scripted"].asBoolean())
                && (!args.has("smaller_than") || longest < args["smaller_than"].asReal())
                && (!args.has("larger_than") || longest > args["larger_than"].asReal()))
            {
                found.append(llsd::map("link", number, "object_id", object->getID(), "name", shown, "size", ll_sd_from_vector3(size)));
            }
        }
        return llsd::map("parts", found);
    }

    // ---- Shape ----

    LLViewerObject* prim(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        if (object->getPCode() != LL_PCODE_VOLUME || !object->getVolume())
        {
            fail("This works on prims only.");
        }
        if (object->isMesh())
        {
            fail("This part is a mesh. Its shape can't be changed here.");
        }
        return object;
    }

    bool is_line(U8 path)
    {
        return path == LL_PCODE_PATH_LINE || path == LL_PCODE_PATH_FLEXIBLE;
    }

    LLSD set_prim_type(const LLSD& args)
    {
        LLViewerObject* object = prim(args);
        Shape shape = SHAPES.at(args["shape"].asString());
        if (args["shape"].asString() == "prism")
        {
            shape.profile = LL_PCODE_PROFILE_EQUALTRI; // as in the Build window
            shape.ratio_x = 1.f;
            shape.shear_x = 0.f;
        }
        object->setParameterEntryInUse(LLNetworkData::PARAMS_SCULPT, false, true);
        object->updateVolume(volume_for(shape));
        return LLSD();
    }

    LLSD set_prim_shape(const LLSD& args)
    {
        LLViewerObject* object = prim(args);
        LLVolumeParams p = object->getVolume()->getParams();
        const U8 path = p.getPathParams().getCurveType();
        const bool line = is_line(path);
        auto pair = [&args](const char* key) { return std::make_pair((F32)args[key][0].asReal(), (F32)args[key][1].asReal()); };
        auto range = [&pair](const char* key)
        {
            const auto [begin, end] = pair(key);
            if (begin < 0.f || end > 1.f || begin > end - OBJECT_MIN_CUT_INC)
            {
                fail(std::string(key) + " must go from a lower to a higher number between 0 and 1, at least 0.02 apart.");
            }
            return std::make_pair(begin, end);
        };
        auto line_only = [line](bool for_line, const char* key)
        {
            if (line != for_line)
            {
                fail(std::string(key) + (for_line ? " works on boxes, prisms and cylinders only." : " works on spheres, toruses, tubes and rings only."));
            }
        };
        bool ok = true;
        if (args.has("hole"))
        {
            const std::string hole = args["hole"].asString();
            const U8 kind = hole == "circle" ? LL_PCODE_HOLE_CIRCLE : hole == "square" ? LL_PCODE_HOLE_SQUARE
                          : hole == "triangle" ? LL_PCODE_HOLE_TRIANGLE : LL_PCODE_HOLE_SAME;
            ok &= p.setType((p.getProfileParams().getCurveType() & LL_PCODE_PROFILE_MASK) | kind, path);
        }
        if (args.has("path_cut"))
        {
            const auto [begin, end] = range("path_cut");
            ok &= line ? p.setBeginAndEndS(begin, end) : p.setBeginAndEndT(begin, end);
        }
        if (args.has("slice"))
        {
            const auto [begin, end] = range("slice");
            ok &= line ? p.setBeginAndEndT(begin, end) : p.setBeginAndEndS(begin, end);
        }
        if (args.has("hollow"))
        {
            ok &= p.setHollow((F32)args["hollow"].asReal() / 100.f);
        }
        if (args.has("twist"))
        {
            const auto [begin, end] = pair("twist");
            const F32 most = line ? OBJECT_TWIST_LINEAR_MAX : OBJECT_TWIST_MAX;
            ok &= p.setTwistBegin(begin / most);
            ok &= p.setTwistEnd(end / most);
        }
        if (args.has("taper"))
        {
            const auto [x, y] = pair("taper");
            ok &= line ? p.setRatio(1.f - x, 1.f - y) : p.setTaper(x, y);
        }
        if (args.has("shear"))
        {
            const auto [x, y] = pair("shear");
            ok &= p.setShear(x, y);
        }
        if (args.has("hole_size"))
        {
            line_only(false, "hole_size");
            const auto [x, y] = pair("hole_size");
            ok &= p.setRatio(x, y);
        }
        if (args.has("skew"))
        {
            line_only(false, "skew");
            ok &= p.setSkew((F32)args["skew"].asReal());
        }
        if (args.has("revolutions"))
        {
            line_only(false, "revolutions");
            ok &= p.setRevolutions((F32)args["revolutions"].asReal());
        }
        if (args.has("radius_offset"))
        {
            line_only(false, "radius_offset");
            ok &= p.setRadiusOffset((F32)args["radius_offset"].asReal());
        }
        object->updateVolume(p);
        return llsd::map("ok", true, "adjusted", !ok,
                         "note", ok ? "" : "Some values were outside the limits and were adjusted. Check with get_object.");
    }

    LLSD set_sculpt(const LLSD& args)
    {
        LLViewerObject* object = prim(args);
        const std::string stitching = args.has("stitching") ? args["stitching"].asString() : "sphere";
        U8 type = stitching == "torus" ? LL_SCULPT_TYPE_TORUS : stitching == "plane" ? LL_SCULPT_TYPE_PLANE
                : stitching == "cylinder" ? LL_SCULPT_TYPE_CYLINDER : LL_SCULPT_TYPE_SPHERE;
        type |= args["mirror"].asBoolean() ? LL_SCULPT_FLAG_MIRROR : 0;
        type |= args["invert"].asBoolean() ? LL_SCULPT_FLAG_INVERT : 0;
        LLVolumeParams volume;
        volume.setType(LL_PCODE_PROFILE_CIRCLE, LL_PCODE_PATH_CIRCLE);
        volume.setBeginAndEndS(0.f, 1.f);
        volume.setBeginAndEndT(0.f, 1.f);
        volume.setRatio(1.f, 0.5f);
        object->updateVolume(volume);
        LLSculptParams sculpt;
        sculpt.setSculptTexture(args["asset_id"].asUUID(), type);
        object->setParameterEntry(LLNetworkData::PARAMS_SCULPT, sculpt, true);
        return LLSD();
    }

    LLSD copy_shape(const LLSD& args)
    {
        LLViewerObject* from = prim(args);
        const LLVolumeParams volume = from->getVolume()->getParams();
        if (from->isSculpted())
        {
            fail("This part is a sculpt. Use set_sculpt on the others.");
        }
        for (const LLUUID& id : ids(args["target_ids"]))
        {
            LLViewerObject* to = prim(llsd::map("object_id", id));
            to->setParameterEntryInUse(LLNetworkData::PARAMS_SCULPT, false, true);
            to->updateVolume(volume);
        }
        return LLSD();
    }

    // ---- General ----

    LLSD rename_object(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        const LLUUID id = object->getID();
        const std::string name = args["name"].asString().substr(0, DB_INV_ITEM_NAME_STR_LEN);
        send_name(object, name);
        waitUntil(1.f, [] { return false; });
        return llsd::map("object_id", id, "name", propertiesOf(objectById(id)).name);
    }

    LLSD set_object_description(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        const LLUUID id = object->getID();
        const std::string text = args["description"].asString().substr(0, DB_INV_ITEM_DESC_STR_LEN);
        sendObjects("ObjectDescription", { object }, false, [&text](LLViewerObject* o)
        {
            gMessageSystem->addU32Fast(_PREHASH_LocalID, o->getLocalID());
            gMessageSystem->addStringFast(_PREHASH_Description, text);
        });
        waitUntil(1.f, [] { return false; });
        return llsd::map("object_id", id, "description", propertiesOf(objectById(id)).description);
    }

    void send_permission(LLViewerObject* object, U8 field, bool set, U32 mask)
    {
        sendObjects("ObjectPermissions", { object }, false,
            [&](LLViewerObject* o)
            {
                add_local_id(o);
                gMessageSystem->addU8Fast(_PREHASH_Field, field);
                gMessageSystem->addBOOLFast(_PREHASH_Set, set);
                gMessageSystem->addU32Fast(_PREHASH_Mask, mask);
            },
            []
            {
                gMessageSystem->nextBlockFast(_PREHASH_HeaderData);
                gMessageSystem->addBOOLFast(_PREHASH_Override, false);
            });
    }

    LLSD set_object_flags(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        require_own(root, "change these");
        require_world_object(root);
        auto flag = [&](const char* key, U32 bit)
        {
            if (args.has(key))
            {
                requireModify(root);
                root->setFlags(bit, args[key].asBoolean());
            }
        };
        if (args["physical"].asBoolean() && linkset(root).size() > 32)
        {
            fail("Physical objects can have at most 32 parts.");
        }
        flag("physical", FLAGS_USE_PHYSICS);
        flag("temporary", FLAGS_TEMPORARY_ON_REZ);
        flag("phantom", FLAGS_PHANTOM);
        if (args.has("locked"))
        {
            send_permission(root, PERM_OWNER, !args["locked"].asBoolean(), PERM_MOVE | PERM_MODIFY);
        }
        return LLSD();
    }

    LLSD set_object_permissions(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        require_own(root, "change permissions");
        const LLUUID id = root->getID();
        const Properties p = propertiesOf(root);
        LLPermissions check = p.permissions;
        applyPermissionArgs(check, args); // refuses combinations Second Life doesn't allow
        root = objectById(id);
        auto send = [&](const char* key, U8 field, U32 bit)
        {
            if (args.has(key))
            {
                send_permission(root, field, args[key].asBoolean(), bit);
            }
        };
        if (args["export"].asBoolean() && (p.permissions.getCreator() != gAgentID
            || (check.getMaskNextOwner() & PERM_ITEM_UNRESTRICTED) != PERM_ITEM_UNRESTRICTED))
        {
            fail("Export needs you to be the creator, with full permissions for the next owner.");
        }
        send("next_modify", PERM_NEXT_OWNER, PERM_MODIFY);
        send("next_copy", PERM_NEXT_OWNER, PERM_COPY);
        send("next_transfer", PERM_NEXT_OWNER, PERM_TRANSFER);
        send("everyone_copy", PERM_EVERYONE, PERM_COPY);
        send("everyone_move", PERM_EVERYONE, PERM_MOVE);
        send("export", PERM_EVERYONE, PERM_EXPORT);
        waitUntil(1.f, [] { return false; });
        return permissionsToSD(propertiesOf(objectById(id)).permissions);
    }

    LLSD set_object_group(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        require_own(root, "set the group");
        const LLUUID group = args["group_id"].asUUID();
        if (group.notNull() && !gAgent.isInGroup(group))
        {
            fail("You are not in that group.");
        }
        // Here the group in the message is the new one, not the active one.
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(_PREHASH_ObjectGroup);
        msg->nextBlockFast(_PREHASH_AgentData);
        msg->addUUIDFast(_PREHASH_AgentID, gAgentID);
        msg->addUUIDFast(_PREHASH_SessionID, gAgentSessionID);
        msg->addUUIDFast(_PREHASH_GroupID, group);
        msg->nextBlockFast(_PREHASH_ObjectData);
        add_local_id(root);
        msg->sendReliable(root->getRegion()->getHost());
        return LLSD();
    }

    LLSD set_click_action(const LLSD& args)
    {
        static const std::map<std::string, U8> actions = {
            { "touch", CLICK_ACTION_TOUCH }, { "sit", CLICK_ACTION_SIT }, { "buy", CLICK_ACTION_BUY }, { "pay", CLICK_ACTION_PAY },
            { "open", CLICK_ACTION_OPEN }, { "play", CLICK_ACTION_PLAY }, { "open_media", CLICK_ACTION_OPEN_MEDIA },
            { "zoom", CLICK_ACTION_ZOOM }, { "none", CLICK_ACTION_DISABLED }, { "ignore", CLICK_ACTION_IGNORE } };
        LLViewerObject* root = rootObject(args);
        requireModify(root);
        const U8 action = actions.at(args["action"].asString());
        sendObjects("ObjectClickAction", { root }, false, [action](LLViewerObject* o)
        {
            add_local_id(o);
            gMessageSystem->addU8Fast(_PREHASH_ClickAction, action);
        });
        return LLSD();
    }

    LLSD set_for_sale(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        require_own(root, "sell this object");
        const bool sell = args["for_sale"].asBoolean();
        const std::string kind = args.has("kind") ? args["kind"].asString() : "copy";
        const S32 price = args["price"].asInteger();
        if (sell && (!args.has("price") || price < 0))
        {
            fail("Give a price of L$0 or more.");
        }
        if (sell && (!root->permTransfer() || (kind == "copy" && !root->permCopy())))
        {
            fail("Your permissions don't let you sell this object that way.");
        }
        const U8 type = !sell ? LLSaleInfo::FS_NOT : kind == "original" ? LLSaleInfo::FS_ORIGINAL
                      : kind == "contents" ? LLSaleInfo::FS_CONTENTS : LLSaleInfo::FS_COPY;
        const LLUUID id = root->getID();
        sendObjects("ObjectSaleInfo", { root }, false, [&](LLViewerObject* o)
        {
            gMessageSystem->addU32Fast(_PREHASH_LocalID, o->getLocalID());
            gMessageSystem->addU8Fast(_PREHASH_SaleType, type);
            gMessageSystem->addS32Fast(_PREHASH_SalePrice, sell ? price : 0);
        });
        waitUntil(1.f, [] { return false; });
        const LLSaleInfo now = propertiesOf(objectById(id)).sale;
        return llsd::map("for_sale", now.isForSale(), "price", now.getSalePrice());
    }

    LLSD deed_to_group(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID id = root->getID();
        const Properties p = propertiesOf(root);
        const LLUUID group = p.permissions.getGroup();
        if (p.permissions.getOwner() != gAgentID || !p.permissions.allowTransferTo(LLUUID::null))
        {
            fail("You must own the object and be allowed to transfer it.");
        }
        if (group.isNull() || !(p.permissions.getMaskGroup() & PERM_MOVE) || !gAgent.hasPowerInGroup(group, GP_OBJECT_DEED))
        {
            fail("Set the object's group, share it with the group, and have the group role that may deed objects.");
        }
        sendObjects("ObjectOwner", { objectById(id) }, false, add_local_id, [&group]
        {
            gMessageSystem->nextBlockFast(_PREHASH_HeaderData);
            gMessageSystem->addBOOLFast(_PREHASH_Override, false);
            gMessageSystem->addUUIDFast(_PREHASH_OwnerID, LLUUID::null);
            gMessageSystem->addUUIDFast(_PREHASH_GroupID, group);
        });
        return LLSD();
    }

    // ---- Features ----

    LLVOVolume* volume(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        LLVOVolume* result = object->getPCode() == LL_PCODE_VOLUME ? dynamic_cast<LLVOVolume*>(object) : nullptr;
        if (!result)
        {
            fail("This works on prims and mesh only.");
        }
        return result;
    }

    LLSD set_light(const LLSD& args)
    {
        LLVOVolume* v = volume(args);
        if (args.has("on"))
        {
            v->setIsLight(args["on"].asBoolean());
        }
        else if (!v->getIsLight())
        {
            v->setIsLight(true);
        }
        if (!v->getIsLight())
        {
            return LLSD();
        }
        auto number = [&args](const char* key) { return (F32)args[key].asReal(); };
        if (args.has("color"))     { v->setLightSRGBColor(LLColor3(vec3(args["color"]).mV)); }
        if (args.has("intensity")) { v->setLightIntensity(llclamp(number("intensity"), 0.f, 1.f)); }
        if (args.has("radius"))    { v->setLightRadius(number("radius")); }
        if (args.has("falloff"))   { v->setLightFalloff(number("falloff")); }
        if (args.has("texture_id")) { v->setLightTextureID(args["texture_id"].asUUID()); }
        if (args.has("fov") || args.has("focus") || args.has("ambiance"))
        {
            if (!v->getLightImageParams())
            {
                fail("Set texture_id first: field of view, focus and ambiance belong to a projector.");
            }
            LLVector3 p = v->getLightImageParams()->getParams();
            p.mV[VX] = args.has("fov") ? llclamp(number("fov"), 0.f, 3.f) : p.mV[VX];
            p.mV[VY] = args.has("focus") ? llclamp(number("focus"), -20.f, 20.f) : p.mV[VY];
            p.mV[VZ] = args.has("ambiance") ? llclamp(number("ambiance"), 0.f, 1.f) : p.mV[VZ];
            v->setSpotLightParams(p);
        }
        return LLSD();
    }

    LLSD set_flexi(const LLSD& args)
    {
        LLVOVolume* v = volume(args);
        const bool on = !args.has("on") || args["on"].asBoolean();
        if (on && !v->isFlexible() && !v->canBeFlexible())
        {
            fail("This part can't be flexible. Only boxes, prisms and cylinders can.");
        }
        if (on != v->isFlexible())
        {
            v->setIsFlexible(on);
        }
        const LLFlexibleObjectData* now = v->getFlexibleObjectData();
        if (!on || !now)
        {
            return LLSD();
        }
        LLFlexibleObjectData data = *now;
        auto number = [&args](const char* key) { return (F32)args[key].asReal(); };
        if (args.has("softness")) { data.setSimulateLOD(args["softness"].asInteger()); }
        if (args.has("gravity"))  { data.setGravity(number("gravity")); }
        if (args.has("drag"))     { data.setAirFriction(number("drag")); }
        if (args.has("wind"))     { data.setWindSensitivity(number("wind")); }
        if (args.has("tension"))  { data.setTension(number("tension")); }
        if (args.has("force"))
        {
            LLVector3 force = vec3(args["force"]);
            data.setUserForce(force);
        }
        v->setParameterEntry(LLNetworkData::PARAMS_FLEXIBLE, data, true);
        return LLSD();
    }

    LLSD set_object_physics(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        auto number = [&args](const char* key, F32 least, F32 most)
        {
            const F32 value = (F32)args[key].asReal();
            if (value < least || value > most)
            {
                fail(std::string(key) + llformat(" must be between %g and %g.", least, most));
            }
            return value;
        };
        if (args.has("shape"))
        {
            const std::string shape = args["shape"].asString();
            if (shape == "none" && object->isRootEdit())
            {
                fail("The root part can't have the physics shape none.");
            }
            object->setPhysicsShapeType(shape == "none" ? LLViewerObject::PHYSICS_SHAPE_NONE
                : shape == "convex" ? LLViewerObject::PHYSICS_SHAPE_CONVEX_HULL : LLViewerObject::PHYSICS_SHAPE_PRIM);
        }
        if (args.has("gravity"))     { object->setPhysicsGravity(number("gravity", -1.f, 28.f)); }
        if (args.has("friction"))    { object->setPhysicsFriction(number("friction", 0.f, 255.f)); }
        if (args.has("density"))     { object->setPhysicsDensity(number("density", 1.f, 22587.f)); }
        if (args.has("restitution")) { object->setPhysicsRestitution(number("restitution", 0.f, 1.f)); }
        object->updateFlags(true);
        return LLSD();
    }

    LLSD set_prim_material(const LLSD& args)
    {
        static const std::map<std::string, U8> materials = {
            { "stone", LL_MCODE_STONE }, { "metal", LL_MCODE_METAL }, { "glass", LL_MCODE_GLASS }, { "wood", LL_MCODE_WOOD },
            { "flesh", LL_MCODE_FLESH }, { "plastic", LL_MCODE_PLASTIC }, { "rubber", LL_MCODE_RUBBER } };
        LLViewerObject* object = part(args);
        requireModify(object);
        object->setMaterial(materials.at(args["material"].asString()));
        object->sendMaterialUpdate();
        return LLSD();
    }

    LLSD set_animated_mesh(const LLSD& args)
    {
        LLSD root = llsd::map("object_id", rootObject(args)->getID());
        LLVOVolume* v = volume(root);
        const bool on = args["on"].asBoolean();
        if (on && !v->canBeAnimatedObject())
        {
            fail("This object can't be an animated mesh. It needs rigged mesh within the triangle limit.");
        }
        const U32 flags = v->getExtendedMeshFlags();
        v->setExtendedMeshFlags(on ? flags | LLExtendedMeshParams::ANIMATED_MESH_ENABLED_FLAG
                                   : flags & ~LLExtendedMeshParams::ANIMATED_MESH_ENABLED_FLAG);
        return LLSD();
    }

    LLSD set_reflection_probe(const LLSD& args)
    {
        LLVOVolume* v = volume(args);
        const bool on = !args.has("on") || args["on"].asBoolean();
        if (on != v->isReflectionProbe())
        {
            v->setIsReflectionProbe(on);
            if (on)
            {
                v->setFlags(FLAGS_PHANTOM, true); // as the Build window does, so nobody bumps into it
            }
        }
        if (!on)
        {
            return LLSD();
        }
        if (args.has("shape"))     { v->setReflectionProbeIsBox(args["shape"].asString() == "box"); }
        if (args.has("ambiance"))  { v->setReflectionProbeAmbiance((F32)args["ambiance"].asReal()); }
        if (args.has("near_clip")) { v->setReflectionProbeNearClip((F32)args["near_clip"].asReal()); }
        if (args.has("dynamic"))   { v->setReflectionProbeIsDynamic(args["dynamic"].asBoolean()); }
        if (args.has("mirror"))    { v->setReflectionProbeIsMirror(args["mirror"].asBoolean()); }
        return LLSD();
    }

    LLSD copy_features(const LLSD& args)
    {
        LLVOVolume* from = volume(args);
        const LLUUID from_id = from->getID();
        for (const LLUUID& id : ids(args["target_ids"]))
        {
            LLVOVolume* to = volume(llsd::map("object_id", id));
            const std::pair<U16, const LLNetworkData*> entries[] = {
                { (U16)LLNetworkData::PARAMS_LIGHT, from->getLightParams() },
                { (U16)LLNetworkData::PARAMS_LIGHT_IMAGE, from->getLightImageParams() },
                { (U16)LLNetworkData::PARAMS_REFLECTION_PROBE, from->getReflectionProbeParams() } };
            for (const auto& [kind, data] : entries)
            {
                if (data)
                {
                    to->setParameterEntry(kind, *data, true);
                }
                else
                {
                    to->setParameterEntryInUse(kind, false, true);
                }
            }
            if (from->getFlexibleObjectData() && to->canBeFlexible())
            {
                to->setIsFlexible(true);
                to->setParameterEntry(LLNetworkData::PARAMS_FLEXIBLE, *from->getFlexibleObjectData(), true);
            }
            to->setPhysicsGravity(from->getPhysicsGravity());
            to->setPhysicsFriction(from->getPhysicsFriction());
            to->setPhysicsDensity(from->getPhysicsDensity());
            to->setPhysicsRestitution(from->getPhysicsRestitution());
            to->updateFlags(true);
        }
        return LLSD();
    }

    // ---- Checking ----

    LLSD get_land_impact(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID root_id = root->getID();
        for (LLViewerObject* object : linkset(root))
        {
            gObjectList.updateObjectCost(object);
        }
        waitUntil(3.f, [] { return false; });
        LLSD parts = LLSD::emptyArray();
        S32 number = 0;
        F32 streaming = 0.f;
        root = objectById(root_id);
        for (LLViewerObject* object : linkset(root))
        {
            const F32 cost = object->getStreamingCost();
            streaming += cost;
            parts.append(llsd::map("link", ++number, "streaming", cost, "physics", object->getPhysicsCost(),
                                   "land_impact", object->getObjectCost(), "triangles", (S32)object->getTriangleCount()));
        }
        return llsd::map("land_impact", root->getLinksetCost(), "physics", root->getLinksetPhysicsCost(), "streaming", streaming, "parts", parts);
    }

    LLSD check_build(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID root_id = root->getID();
        const LLSD impact = get_land_impact(llsd::map("object_id", root_id));
        const auto properties = getProperties(part_ids(objectById(root_id)));
        root = objectById(root_id);
        LLSD problems = LLSD::emptyArray();
        S32 number = 0, scripted = 0, unnamed = 0;
        for (LLViewerObject* object : linkset(root))
        {
            ++number;
            const std::string where = llformat("Link %d: ", number);
            const auto p = properties.find(object->getID());
            scripted += object->flagScripted() ? 1 : 0;
            if (p != properties.end())
            {
                unnamed += p->second.name.empty() || p->second.name == "Object" || p->second.name == "Primitive" ? 1 : 0;
                if (number == 1 && (p->second.permissions.getMaskNextOwner() & PERM_ITEM_UNRESTRICTED) == PERM_ITEM_UNRESTRICTED)
                {
                    problems.append(where + "the next owner gets full permissions.");
                }
                if (number == 1 && (p->second.permissions.getMaskEveryone() & (PERM_COPY | PERM_MOVE)))
                {
                    problems.append(where + "everyone may copy or move it.");
                }
            }
            const LLVector3 size = object->getScale();
            if (llmax(size.mV[VX], size.mV[VY], size.mV[VZ]) < 0.02f)
            {
                problems.append(where + "it is very small and may be a leftover.");
            }
            if (number > 1 && object->getPositionEdit().length() > 32.f)
            {
                problems.append(where + llformat("it is %.0f metres from the root.", object->getPositionEdit().length()));
            }
            S32 invisible = 0;
            for (S32 te = 0; te < object->getNumTEs(); ++te)
            {
                invisible += object->getTE(te)->getColor().mV[VW] < 0.01f ? 1 : 0;
            }
            if (number > 1 && object->getNumTEs() > 0 && invisible == object->getNumTEs())
            {
                problems.append(where + "every face is fully transparent.");
            }
        }
        if (unnamed > 0)
        {
            problems.append(llformat("%d parts still have a default name.", unnamed));
        }
        if (scripted > 5)
        {
            problems.append(llformat("%d parts contain scripts. One script can often drive them all.", scripted));
        }
        if (impact["physics"].asReal() > impact["streaming"].asReal() && impact["physics"].asReal() > 1.0)
        {
            problems.append("Physics drives the land impact. Try the convex shape, or none for decorative parts.");
        }
        return llsd::map("problems", problems, "land_impact", impact["land_impact"], "parts", number);
    }

    LLSD undo(const LLSD& args, const char* message)
    {
        LLViewerObject* root = rootObject(args);
        requireModify(root);
        const LLUUID id = root->getID();
        sendObjects(message, linkset(root), true, [](LLViewerObject* o) { gMessageSystem->addUUIDFast(_PREHASH_ObjectID, o->getID()); });
        waitUntil(1.f, [] { return false; });
        return transform_result(id);
    }

    // ---- Land ----

    LLSD edit_terrain(const LLSD& args)
    {
        static const std::map<std::string, U8> actions = {
            { "flatten", 0 }, { "raise", 1 }, { "lower", 2 }, { "smooth", 3 }, { "roughen", 4 }, { "revert", 5 } };
        const LLVector3 center = vec3(args["position"]);
        const F32 half = (F32)args["size"].asReal() * 0.5f;
        LLViewerRegion* here = region();
        const F32 width = here->getWidth();
        if (half < 0.5f || half > 64.f || center.mV[VX] < 0.f || center.mV[VY] < 0.f || center.mV[VX] > width || center.mV[VY] > width)
        {
            fail("The square must be 1 to 128 metres wide, with its centre inside the region.");
        }
        LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
        const bool manager = here->canManageEstate();
        if (!manager && (here->getRegionFlag(REGION_FLAGS_BLOCK_TERRAFORM) || !parcel || !parcel->allowTerraformBy(gAgentID)
            || !LLViewerParcelMgr::getInstance()->inAgentParcel(here->getPosGlobalFromRegion(center))))
        {
            fail("You can't change the land here. Stand on a parcel where you have that right.");
        }
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(_PREHASH_ModifyLand);
        msg->nextBlockFast(_PREHASH_AgentData);
        msg->addUUIDFast(_PREHASH_AgentID, gAgentID);
        msg->addUUIDFast(_PREHASH_SessionID, gAgentSessionID);
        msg->nextBlockFast(_PREHASH_ModifyBlock);
        msg->addU8Fast(_PREHASH_Action, actions.at(args["action"].asString()));
        msg->addU8Fast(_PREHASH_BrushSize, 2);
        msg->addF32Fast(_PREHASH_Seconds, args.has("strength") ? llclamp((F32)args["strength"].asReal(), 0.01f, 10.f) : 1.f);
        msg->addF32Fast(_PREHASH_Height, args.has("height") ? (F32)args["height"].asReal() : here->getLandHeightRegion(center));
        msg->nextBlockFast(_PREHASH_ParcelData);
        msg->addS32Fast(_PREHASH_LocalID, -1);
        msg->addF32Fast(_PREHASH_West, llclamp(center.mV[VX] - half, 0.f, width));
        msg->addF32Fast(_PREHASH_South, llclamp(center.mV[VY] - half, 0.f, width));
        msg->addF32Fast(_PREHASH_East, llclamp(center.mV[VX] + half, 0.f, width));
        msg->addF32Fast(_PREHASH_North, llclamp(center.mV[VY] + half, 0.f, width));
        msg->nextBlock("ModifyBlockExtended");
        msg->addF32("BrushSize", half);
        msg->sendReliable(here->getHost());
        waitUntil(2.f, [] { return false; });
        return llsd::map("ok", true, "height_at_centre", region()->getLandHeightRegion(center));
    }

    LLSD divide_or_join(const LLSD& args, const char* message)
    {
        const F32 west = (F32)args["west"].asReal(), south = (F32)args["south"].asReal();
        const F32 east = (F32)args["east"].asReal(), north = (F32)args["north"].asReal();
        const F32 width = region()->getWidth();
        if (west < 0.f || south < 0.f || east > width || north > width || west >= east || south >= north)
        {
            fail("Give a rectangle inside the region: west less than east, and south less than north.");
        }
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessage(message);
        msg->nextBlock("AgentData");
        msg->addUUID("AgentID", gAgentID);
        msg->addUUID("SessionID", gAgentSessionID);
        msg->nextBlock("ParcelData");
        msg->addF32("West", west);
        msg->addF32("South", south);
        msg->addF32("East", east);
        msg->addF32("North", north);
        msg->sendReliable(region()->getHost());
        return llsd::map("sent", true, "note", "The region checks your rights. Check the result with get_parcel_info.");
    }
}

LLSD FSMCPTools::transformObject(const LLSD& args)
{
    return transform(args);
}

void FSMCPTools::registerBuildTools(Registry& tools)
{
    tools["create_prim"] = create_prim;
    tools["create_plant"] = create_plant;
    tools["rez_object"] = rez_object;
    tools["duplicate_object"] = duplicate_object;
    tools["take_object"] = [](const LLSD& args) { return derez(args, DRD_TAKE_INTO_AGENT_INVENTORY); };
    tools["take_copy"] = [](const LLSD& args) { return derez(args, DRD_ACQUIRE_TO_AGENT_INVENTORY); };
    tools["return_to_trash"] = [](const LLSD& args) { return derez(args, DRD_TRASH); };

    tools["move_object"] = transform;
    tools["rotate_object"] = transform;
    tools["edit_linked_part"] = transform;
    tools["scale_object"] = scale_object;
    tools["align_objects"] = align_objects;
    tools["snap_to_grid"] = snap_to_grid;
    tools["set_grid_options"] = set_grid_options;
    tools["copy_transform"] = copy_transform;

    tools["link_objects"] = link_objects;
    tools["unlink_objects"] = [](const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const uuid_vec_t parts = part_ids(root);
        unlink(root->getID(), parts);
        return llsd::map("object_ids", toSD(parts));
    };
    tools["unlink_part"] = unlink_part;
    tools["add_to_linkset"] = [](const LLSD& args)
    {
        uuid_vec_t list = ids(args["object_ids"]);
        const LLUUID root = rootObject(args)->getID();
        list.insert(list.begin(), root);
        link(list);
        return linkset_result(root);
    };
    tools["set_root_part"] = set_root_part;
    tools["select_linked_part"] = select_linked_part;
    tools["rename_linked_part"] = rename_object;
    tools["find_linked_part"] = find_linked_part;

    tools["set_prim_type"] = set_prim_type;
    tools["set_prim_shape"] = set_prim_shape;
    tools["set_sculpt"] = set_sculpt;
    tools["copy_shape"] = copy_shape;

    tools["rename_object"] = rename_object;
    tools["set_object_description"] = set_object_description;
    tools["set_object_flags"] = set_object_flags;
    tools["set_object_permissions"] = set_object_permissions;
    tools["set_object_group"] = set_object_group;
    tools["share_with_group"] = [](const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        require_own(root, "share this object");
        send_permission(root, PERM_GROUP, args["share"].asBoolean(), PERM_MODIFY | PERM_MOVE | PERM_COPY);
        return LLSD();
    };
    tools["set_click_action"] = set_click_action;
    tools["set_for_sale"] = set_for_sale;
    tools["deed_to_group"] = deed_to_group;
    tools["set_show_in_search"] = [](const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        requireModify(root);
        const bool show = args["show"].asBoolean();
        sendObjects("ObjectIncludeInSearch", { root }, false, [show](LLViewerObject* o)
        {
            add_local_id(o);
            gMessageSystem->addBOOL("IncludeInSearch", show);
        });
        return LLSD();
    };

    tools["set_light"] = set_light;
    tools["set_flexi"] = set_flexi;
    tools["set_object_physics"] = set_object_physics;
    tools["set_prim_material"] = set_prim_material;
    tools["set_animated_mesh"] = set_animated_mesh;
    tools["set_reflection_probe"] = set_reflection_probe;
    tools["copy_features"] = copy_features;

    tools["get_land_impact"] = get_land_impact;
    tools["check_build"] = check_build;
    tools["undo_edit"] = [](const LLSD& args) { return undo(args, "Undo"); };
    tools["redo_edit"] = [](const LLSD& args) { return undo(args, "Redo"); };

    tools["edit_terrain"] = edit_terrain;
    tools["subdivide_land"] = [](const LLSD& args) { return divide_or_join(args, "ParcelDivide"); };
    tools["join_land"] = [](const LLSD& args) { return divide_or_join(args, "ParcelJoin"); };
}
