/**
 * @file fsmcptoolsobjects.cpp
 * @brief MCP tools for finding and inspecting objects.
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

#include "llagent.h"
#include "llagentcamera.h"
#include "llcontrolavatar.h"
#include "lldate.h"
#include "llfile.h"
#include "llgltfmaterial.h"
#include "llimagepng.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llmaterial.h"
#include "llsdutil.h"
#include "llsdutil_math.h"
#include "llselectmgr.h"
#include "lltextureentry.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llviewerwindow.h"
#include "llvovolume.h"

#include <algorithm>
#include <set>

using namespace FSMCPTools;

namespace
{
    constexpr size_t MAX_SEARCHED = 1500;
    constexpr F32 CAMERA_SETTLE = 1.5f; // seconds for the camera to arrive and textures to appear

    const char* path_name(const LLVolumeParams& params)
    {
        const U8 path = params.getPathParams().getCurveType();
        const bool line = path == LL_PCODE_PATH_LINE || path == LL_PCODE_PATH_FLEXIBLE;
        switch (params.getProfileParams().getCurveType() & LL_PCODE_PROFILE_MASK)
        {
        case LL_PCODE_PROFILE_CIRCLE:      return line ? "cylinder" : "torus";
        case LL_PCODE_PROFILE_SQUARE:      return line ? "box" : "tube";
        case LL_PCODE_PROFILE_EQUALTRI:    return line ? "prism" : "ring";
        case LL_PCODE_PROFILE_CIRCLE_HALF: return line ? "half cylinder" : "sphere";
        default:                           return "other";
        }
    }

    LLSD shape_to_sd(LLViewerObject* object)
    {
        if (object->getPCode() != LL_PCODE_VOLUME || !object->getVolume())
        {
            return LLSD(object->getPCode() == LL_PCODE_LEGACY_GRASS ? "grass" : "tree or other");
        }
        const LLVolumeParams& p = object->getVolume()->getParams();
        LLSD shape;
        shape["kind"] = object->isMesh() ? "mesh" : object->isSculpted() ? "sculpt" : path_name(p);
        if (!object->isMesh())
        {
            const U8 path = p.getPathParams().getCurveType();
            const bool line = path == LL_PCODE_PATH_LINE || path == LL_PCODE_PATH_FLEXIBLE;
            const F32 twist = line ? 180.f : 360.f;
            const LLSD s = llsd::array(p.getBeginS(), p.getEndS());
            const LLSD t = llsd::array(p.getBeginT(), p.getEndT());
            shape["path_cut"] = line ? s : t;
            shape["slice"] = line ? t : s;
            shape["hollow"] = p.getHollow() * 100.f;
            shape["twist"] = llsd::array(p.getTwistBegin() * twist, p.getTwist() * twist);
            shape["shear"] = llsd::array(p.getShearX(), p.getShearY());
            if (line)
            {
                shape["taper"] = llsd::array(1.f - p.getRatioX(), 1.f - p.getRatioY());
            }
            else
            {
                shape["hole_size"] = llsd::array(p.getRatioX(), p.getRatioY());
                shape["taper"] = llsd::array(p.getTaperX(), p.getTaperY());
                shape["radius_offset"] = p.getRadiusOffset();
                shape["revolutions"] = p.getRevolutions();
                shape["skew"] = p.getSkew();
            }
        }
        return shape;
    }

    LLSD features_to_sd(LLViewerObject* object)
    {
        LLSD f;
        if (const LLLightParams* light = object->getLightParams())
        {
            const LLColor4 color = light->getSRGBColor();
            f["light"] = llsd::map("color", llsd::array(color.mV[0], color.mV[1], color.mV[2]), "intensity", color.mV[3],
                                   "radius", light->getRadius(), "falloff", light->getFalloff());
            if (const LLLightImageParams* image = object->getLightImageParams())
            {
                const LLVector3 params = image->getParams();
                f["projector"] = llsd::map("fov", params.mV[VX], "focus", params.mV[VY], "ambiance", params.mV[VZ]);
            }
        }
        if (const LLFlexibleObjectData* flexi = object->getFlexibleObjectData())
        {
            f["flexi"] = llsd::map("softness", flexi->getSimulateLOD(), "gravity", flexi->getGravity(), "drag", flexi->getAirFriction(),
                                   "wind", flexi->getWindSensitivity(), "tension", flexi->getTension(),
                                   "force", ll_sd_from_vector3(flexi->getUserForce()));
        }
        if (object->isReflectionProbe())
        {
            f["reflection_probe"] = llsd::map("shape", object->getReflectionProbeIsBox() ? "box" : "sphere",
                "ambiance", object->getReflectionProbeAmbiance(), "near_clip", object->getReflectionProbeNearClip(),
                "dynamic", object->getReflectionProbeIsDynamic(), "mirror", object->getReflectionProbeIsMirror());
        }
        f["animated_mesh"] = object->isAnimatedObject();
        static const char* shapes[] = { "prim", "none", "convex" };
        f["physics"] = llsd::map("shape", shapes[llmin((S32)object->getPhysicsShapeType(), 2)], "gravity", object->getPhysicsGravity(),
            "friction", object->getPhysicsFriction(), "density", object->getPhysicsDensity(), "restitution", object->getPhysicsRestitution());
        return f;
    }

    LLSD place_to_sd(LLViewerObject* object)
    {
        LLSD result;
        result["object_id"] = object->getID();
        result["position"] = ll_sd_from_vector3(object->getPositionEdit());
        result["rotation"] = ll_sd_from_vector3(toDegrees(object->getRotationEdit()));
        result["size"] = ll_sd_from_vector3(object->getScale());
        if (object != object->getRootEdit())
        {
            result["region_position"] = ll_sd_from_vector3(object->getPositionRegion());
        }
        return result;
    }

    void add_properties(LLSD& result, const std::map<LLUUID, Properties>& all, const LLUUID& id)
    {
        const auto found = all.find(id);
        if (found == all.end())
        {
            result["details"] = "The region did not answer about this object.";
            return;
        }
        const Properties& p = found->second;
        result["name"] = p.name;
        result["description"] = p.description;
        result["permissions"] = permissionsToSD(p.permissions);
        if (p.sale.isForSale())
        {
            static const char* kinds[] = { "not for sale", "original", "copy", "contents" };
            result["for_sale"] = llsd::map("price", p.sale.getSalePrice(), "kind", kinds[llclamp((S32)p.sale.getSaleType(), 0, 3)]);
        }
        result["created"] = LLDate((F64)p.created / 1000000.0).asString();
    }

    LLSD get_object(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        const LLUUID id = object->getID();
        const auto properties = getProperties({ id });
        object = objectById(id);
        LLSD result = place_to_sd(object);
        add_properties(result, properties, id);
        result["link"] = linkNumber(object);
        result["parts"] = (S32)linkset(object->getRootEdit()).size();
        result["root_id"] = object->getRootEdit()->getID();
        result["faces"] = object->getNumTEs();
        result["shape"] = shape_to_sd(object);
        result["features"] = features_to_sd(object);
        result["flags"] = llsd::map("physical", object->flagUsePhysics(), "temporary", object->flagTemporaryOnRez(),
            "phantom", object->flagPhantom(), "scripted", object->flagScripted(), "touchable", object->flagHandleTouch(),
            "takes_money", object->flagTakesMoney(), "show_in_search", object->getIncludeInSearch());
        result["you_can_modify"] = object->permModify();
        static const char* materials[] = { "stone", "metal", "glass", "wood", "flesh", "plastic", "rubber", "light" };
        result["prim_material"] = materials[llmin((S32)(object->getMaterial() & LL_MCODE_MASK), 7)];
        result["land_impact"] = object->getRootEdit()->getLinksetCost();
        return result;
    }

    LLSD find_objects(const LLSD& args)
    {
        const F32 distance = args.has("distance") ? llclamp((F32)args["distance"].asReal(), 1.f, 512.f) : 64.f;
        const LLVector3d here = gAgent.getPositionGlobal();
        std::vector<std::pair<F64, LLUUID>> nearby;
        for (S32 i = 0; i < gObjectList.getNumObjects(); ++i)
        {
            LLViewerObject* object = gObjectList.getObject(i);
            if (!object || object->isDead() || object->isAvatar() || !object->getRegion() || !object->isRootEdit()
                || object->isOrphaned() || object->getPCode() == LL_PCODE_LEGACY_PART_SYS
                || (object->isAttachment() && !args["attachments"].asBoolean())
                || (object->isHUDAttachment())
                || (args["mine"].asBoolean() && !object->permYouOwner())
                || (args.has("scripted") && object->flagScripted() != args["scripted"].asBoolean()))
            {
                continue;
            }
            const F64 d = (object->getPositionGlobal() - here).length();
            if (d <= distance)
            {
                nearby.emplace_back(d, object->getID());
            }
        }
        std::sort(nearby.begin(), nearby.end());
        const size_t total = nearby.size();
        nearby.resize(llmin(nearby.size(), MAX_SEARCHED));

        uuid_vec_t wanted;
        for (const auto& [d, id] : nearby)
        {
            wanted.push_back(id);
        }
        const auto properties = getProperties(wanted, 20.f);

        auto contains = [](std::string text, std::string part)
        {
            LLStringUtil::toLower(text);
            LLStringUtil::toLower(part);
            return text.find(part) != std::string::npos;
        };
        const S32 most = limit(args, 50, 500);
        LLSD objects = LLSD::emptyArray();
        S32 matches = 0, unanswered = 0;
        for (const auto& [d, id] : nearby)
        {
            const auto found = properties.find(id);
            LLViewerObject* object = gObjectList.findObject(id);
            if (found == properties.end() || !object)
            {
                ++unanswered;
                continue;
            }
            const Properties& p = found->second;
            if ((args.has("name") && !contains(p.name, args["name"].asString()))
                || (args.has("description") && !contains(p.description, args["description"].asString()))
                || (args.has("owner_id") && p.permissions.getOwner() != args["owner_id"].asUUID())
                || ++matches > most)
            {
                continue;
            }
            objects.append(llsd::map("object_id", id, "name", p.name, "description", p.description,
                "owner_id", p.permissions.getOwner(), "distance", d, "position", ll_sd_from_vector3(object->getPositionRegion()),
                "parts", (S32)linkset(object).size(), "scripted", object->flagScripted()));
        }
        return llsd::map("objects", objects, "matches", matches, "nearby", (S32)total, "searched", (S32)nearby.size(),
                         "did_not_answer", unanswered);
    }

    LLSD get_selected_objects(const LLSD&)
    {
        LLSD objects = LLSD::emptyArray();
        LLObjectSelectionHandle selection = LLSelectMgr::getInstance()->getSelection();
        for (LLObjectSelection::iterator it = selection->begin(); it != selection->end(); ++it)
        {
            LLSelectNode* node = *it;
            LLViewerObject* object = node->getObject();
            if (!object)
            {
                continue;
            }
            LLSD faces = LLSD::emptyArray();
            for (S32 te = 0; te < object->getNumTEs(); ++te)
            {
                if (node->isTESelected(te))
                {
                    faces.append(te);
                }
            }
            objects.append(llsd::map("object_id", object->getID(), "name", node->mName, "link", linkNumber(object),
                                     "root_id", object->getRootEdit()->getID(), "selected_faces", faces));
        }
        return llsd::map("selected", objects);
    }

    LLSD select_object(const LLSD& args)
    {
        LLSelectMgr* mgr = LLSelectMgr::getInstance();
        std::vector<LLViewerObject*> wanted;
        for (const LLUUID& id : ids(args["object_ids"]))
        {
            LLViewerObject* object = objectById(id);
            wanted.push_back(args.has("link") ? partByLink(object->getRootEdit(), args["link"].asInteger()) : object);
        }
        mgr->deselectAll();
        for (LLViewerObject* object : wanted)
        {
            args.has("link") ? mgr->selectObjectOnly(object) : mgr->selectObjectAndFamily(object);
            if (!object->isSelected())
            {
                fail("Firestorm can't select " + object->getID().asString() + ".");
            }
        }
        return LLSD();
    }

    LLSD list_linkset(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID root_id = root->getID();
        uuid_vec_t part_ids;
        for (LLViewerObject* object : linkset(root))
        {
            part_ids.push_back(object->getID());
        }
        const auto properties = getProperties(part_ids);
        LLSD parts = LLSD::emptyArray();
        S32 link = 0;
        for (LLViewerObject* object : linkset(objectById(root_id)))
        {
            LLSD entry = place_to_sd(object);
            const auto found = properties.find(object->getID());
            entry["link"] = ++link;
            entry["name"] = found == properties.end() ? std::string() : found->second.name;
            entry["description"] = found == properties.end() ? std::string() : found->second.description;
            entry["faces"] = object->getNumTEs();
            entry["scripted"] = object->flagScripted();
            entry["kind"] = object->isMesh() ? "mesh" : object->isSculpted() ? "sculpt" : "prim";
            parts.append(entry);
        }
        return llsd::map("object_id", root_id, "parts", parts);
    }

    LLSD face_to_sd(LLViewerObject* object, S32 te, bool show_ids)
    {
        const LLTextureEntry* entry = object->getTE(te);
        LLSD face;
        face["face"] = te;
        if (!entry)
        {
            return face;
        }
        const LLColor4 color = entry->getColor();
        face["color"] = llsd::array(color.mV[0], color.mV[1], color.mV[2]);
        face["transparency"] = (1.f - color.mV[3]) * 100.f;
        face["glow"] = entry->getGlow();
        face["fullbright"] = entry->getFullbright() != 0;
        static const char* shine[] = { "none", "low", "medium", "high" };
        face["shine"] = shine[entry->getShiny() & 3];
        face["bumpiness"] = entry->getBumpmap();
        face["mapping"] = entry->getTexGen() == LLTextureEntry::TEX_GEN_PLANAR ? "planar" : "default";
        F32 s, t;
        entry->getScale(&s, &t);
        face["repeats"] = llsd::array(s, t);
        entry->getOffset(&s, &t);
        face["offset"] = llsd::array(s, t);
        face["rotation_degrees"] = entry->getRotation() * RAD_TO_DEG;
        if (const LLMaterialPtr material = entry->getMaterialParams())
        {
            static const char* modes[] = { "none", "blending", "masking", "emissive" };
            face["alpha_mode"] = modes[material->getDiffuseAlphaMode() & 3];
            face["alpha_cutoff"] = material->getAlphaMaskCutoff();
            face["has_normal_map"] = material->getNormalID().notNull();
            face["has_specular_map"] = material->getSpecularID().notNull();
            if (show_ids)
            {
                face["normal_id"] = material->getNormalID();
                face["specular_id"] = material->getSpecularID();
            }
        }
        const LLUUID pbr = object->getRenderMaterialID((U8)te);
        face["has_pbr"] = pbr.notNull();
        if (const LLGLTFMaterial* look = entry->getGLTFRenderMaterial() ? entry->getGLTFRenderMaterial() : entry->getGLTFMaterial())
        {
            const LLColor4 base = srgbColor4(look->mBaseColor); // materials store linear colours
            const LLColor3 glow = srgbColor3(look->mEmissiveColor);
            face["pbr"] = llsd::map("color", llsd::array(base.mV[0], base.mV[1], base.mV[2]), "transparency", (1.f - base.mV[3]) * 100.f,
                "metallic", look->mMetallicFactor, "roughness", look->mRoughnessFactor,
                "emissive", llsd::array(glow.mV[0], glow.mV[1], glow.mV[2]),
                "double_sided", look->mDoubleSided);
        }
        if (show_ids)
        {
            face["texture_id"] = entry->getID();
            face["pbr_id"] = pbr;
        }
        face["has_media"] = entry->hasMedia();
        return face;
    }

    LLSD faces_of(LLViewerObject* object, const LLSD& faces, bool show_ids)
    {
        LLSD result = LLSD::emptyArray();
        for (S32 te = 0; te < object->getNumTEs(); ++te)
        {
            const bool wanted = !faces.isArray() || std::any_of(faces.beginArray(), faces.endArray(),
                [te](const LLSD& f) { return f.asInteger() == te; });
            if (wanted)
            {
                result.append(face_to_sd(object, te, show_ids));
            }
        }
        return result;
    }

    LLSD list_faces(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        const LLUUID id = object->getID();
        const bool show_ids = fullPermission(propertiesOf(object).permissions);
        return llsd::map("object_id", id, "faces", faces_of(objectById(id), args["faces"], show_ids));
    }

    LLSD get_face_uuids(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID root_id = root->getID();
        uuid_vec_t part_ids;
        for (LLViewerObject* object : linkset(root))
        {
            part_ids.push_back(object->getID());
        }
        const auto properties = getProperties(part_ids);
        LLSD parts = LLSD::emptyArray();
        S32 link = 0, hidden = 0;
        for (LLViewerObject* object : linkset(objectById(root_id)))
        {
            ++link;
            const auto found = properties.find(object->getID());
            if (found == properties.end() || !fullPermission(found->second.permissions))
            {
                ++hidden;
                continue;
            }
            LLSD faces = LLSD::emptyArray();
            for (S32 te = 0; te < object->getNumTEs(); ++te)
            {
                const LLSD face = face_to_sd(object, te, true);
                faces.append(llsd::map("face", te, "texture_id", face["texture_id"], "normal_id", face["normal_id"],
                                       "specular_id", face["specular_id"], "pbr_id", face["pbr_id"]));
            }
            parts.append(llsd::map("link", link, "object_id", object->getID(), "faces", faces));
        }
        return llsd::map("parts", parts, "parts_without_full_permission", hidden);
    }

    // ---- Pictures ----

    std::string snapshot(S32 width, S32 height, bool show_ui)
    {
        const std::string path = temporaryFile(".png");
        if (!gViewerWindow->saveSnapshot(path, width, height, show_ui, show_ui, false, show_ui,
                LLSnapshotModel::SNAPSHOT_TYPE_COLOR, LLSnapshotModel::SNAPSHOT_FORMAT_PNG))
        {
            fail("Firestorm could not take a picture. Is the window minimised, or world drawing off?");
        }
        return path;
    }

    // Puts the camera back when done, even after an error.
    class CameraKeeper
    {
    public:
        CameraKeeper()
        :   mOnAvatar(gAgentCamera.getFocusOnAvatar()),
            mPosition(gAgentCamera.getCameraPositionGlobal()),
            mFocus(gAgentCamera.getFocusTargetGlobal())
        {
        }
        ~CameraKeeper()
        {
            if (mOnAvatar)
            {
                gAgentCamera.resetView();
            }
            else
            {
                gAgentCamera.setCameraPosAndFocusGlobal(mPosition, mFocus, LLUUID::null);
            }
        }

    private:
        bool mOnAvatar;
        LLVector3d mPosition;
        LLVector3d mFocus;
    };

    void view_object(const LLUUID& id, F32 angle, F32 distance)
    {
        LLViewerObject* object = objectById(id);
        const LLBBox box = object->getBoundingBoxAgent();
        const F32 radius = llmax(0.25f, box.getExtentLocal().length() * 0.5f);
        const F32 away = distance > 0.f ? distance : radius * 2.5f + 0.3f;
        const LLVector3d center = gAgent.getPosGlobalFromAgent(box.getCenterAgent());
        const LLVector3d offset(cosf(angle) * away, sinf(angle) * away, away * 0.4f);
        gAgentCamera.setCameraPosAndFocusGlobal(center + offset, center, id);
        waitUntil(CAMERA_SETTLE, [] { return false; });
    }

    LLSD capture_object(const LLSD& args)
    {
        LLViewerObject* object = rootObject(args);
        if (object->isAttachment())
        {
            fail("This works on objects in the world, not attachments. Use take_screenshot.");
        }
        const LLUUID id = object->getID();
        const S32 views = args.has("views") ? llclamp(args["views"].asInteger(), 1, 8) : 4;
        CameraKeeper keeper;
        LLSD images = LLSD::emptyArray();
        for (S32 i = 0; i < views; ++i)
        {
            view_object(id, F_TWO_PI * i / views, (F32)args["distance"].asReal());
            images.append(snapshot(1024, 768, false));
        }
        return llsd::map("images", images, "views", views);
    }

    LLSD identify_face(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        const LLUUID id = object->getID();
        const S32 face = args["face"].asInteger();
        if (face < 0 || face >= object->getNumTEs())
        {
            fail(llformat("There is no face %d. This part has %d faces.", face, (S32)object->getNumTEs()));
        }
        LLSD images = LLSD::emptyArray();
        {
            Selecting selecting({ id }, true, false);
            LLSelectMgr::getInstance()->deselectAll();
            LLSelectMgr::getInstance()->selectObjectOnly(objectById(id), face);
            CameraKeeper keeper;
            for (S32 i = 0; i < 2; ++i)
            {
                view_object(id, F_PI * i + F_PI_BY_TWO * 0.5f, 0.f);
                images.append(snapshot(1024, 768, false));
            }
        }
        return llsd::map("images", images, "face", face_to_sd(objectById(id), face, false),
                         "note", "The outlined face is the one you asked about, seen from two opposite sides.");
    }

    LLSD compare_screenshots(const LLSD& args)
    {
        static std::string marked;
        const S32 width = 1024, height = 768;
        if (args["action"].asString() == "mark")
        {
            if (!marked.empty())
            {
                LLFile::remove(marked);
            }
            marked = snapshot(width, height, false);
            return llsd::map("ok", true, "note", "Keep the camera still, then call this again with compare.");
        }
        if (marked.empty())
        {
            fail("Use action mark first.");
        }
        const std::string now = snapshot(width, height, false);
        LLPointer<LLImagePNG> a = new LLImagePNG, b = new LLImagePNG;
        LLPointer<LLImageRaw> raw_a = new LLImageRaw, raw_b = new LLImageRaw;
        if (!a->load(marked) || !b->load(now) || !a->decode(raw_a, 0.f) || !b->decode(raw_b, 0.f)
            || raw_a->getDataSize() != raw_b->getDataSize())
        {
            fail("The pictures could not be compared. The window may have changed size.");
        }
        const S32 step = raw_a->getComponents();
        const S32 pixels = raw_a->getWidth() * raw_a->getHeight();
        S32 changed = 0;
        for (S32 i = 0; i < pixels; ++i)
        {
            S32 difference = 0;
            for (S32 c = 0; c < llmin(step, 3); ++c)
            {
                difference += abs((S32)raw_a->getData()[i * step + c] - (S32)raw_b->getData()[i * step + c]);
            }
            changed += difference > 48 ? 1 : 0; // small shifts in light don't count
        }
        const LLSD images = llsd::array(marked, now);
        marked.clear();
        return llsd::map("images", images, "changed_percent", 100.f * changed / llmax(pixels, 1));
    }

    // ---- UUIDs ----

    LLSD get_object_uuids(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        const LLUUID root_id = root->getID();
        const Properties p = propertiesOf(root);
        LLSD parts = LLSD::emptyArray();
        for (LLViewerObject* object : linkset(objectById(root_id)))
        {
            parts.append(object->getID());
        }
        return llsd::map("object_id", root_id, "name", p.name, "parts_in_link_order", parts, "owner_id", p.permissions.getOwner(),
            "last_owner_id", p.permissions.getLastOwner(), "creator_id", p.permissions.getCreator(), "group_id", p.permissions.getGroup());
    }

    LLSD get_content_uuids(const LLSD& args)
    {
        LLSD items = LLSD::emptyArray();
        const LLUUID id = part(args)->getID();
        for (const auto& item : objectContents(id))
        {
            LLSD entry = llsd::map("item_id", item->getUUID(), "name", item->getName(), "type", LLAssetType::lookup(item->getType()));
            if (visibleAsset(item).notNull())
            {
                entry["asset_id"] = visibleAsset(item);
            }
            items.append(entry);
        }
        return llsd::map("object_id", id, "items", items);
    }

    LLSD find_asset_uses(const LLSD& args)
    {
        const LLUUID asset = args["asset_id"].asUUID();
        const S32 most = limit(args, 100, 500);
        loadFolder(gInventory.getRootFolderID());
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        gInventory.collectDescendents(gInventory.getRootFolderID(), folders, items, LLInventoryModel::EXCLUDE_TRASH);
        LLSD in_inventory = LLSD::emptyArray();
        for (const auto& item : items)
        {
            if ((S32)in_inventory.size() < most && visibleAsset(item) == asset)
            {
                in_inventory.append(llsd::map("item_id", item->getUUID(), "path", make_inventory_path(item->getUUID())));
            }
        }
        LLSD on_objects = LLSD::emptyArray();
        for (S32 i = 0; i < gObjectList.getNumObjects() && (S32)on_objects.size() < most; ++i)
        {
            LLViewerObject* object = gObjectList.getObject(i);
            // Only your own objects you can edit, so this can't reveal other people's textures.
            if (!object || object->isDead() || object->isAvatar() || !object->getRegion() || !object->permYouOwner()
                || !object->permModify() || !object->permCopy() || !object->permTransfer())
            {
                continue;
            }
            LLSD faces = LLSD::emptyArray();
            for (S32 te = 0; te < object->getNumTEs(); ++te)
            {
                const LLTextureEntry* entry = object->getTE(te);
                const LLMaterialPtr material = entry ? entry->getMaterialParams() : LLMaterialPtr();
                if (entry && (entry->getID() == asset || object->getRenderMaterialID((U8)te) == asset
                    || (material && (material->getNormalID() == asset || material->getSpecularID() == asset))))
                {
                    faces.append(te);
                }
            }
            if (faces.size() > 0)
            {
                on_objects.append(llsd::map("object_id", object->getRootEdit()->getID(), "link", linkNumber(object), "faces", faces));
            }
        }
        return llsd::map("inventory", in_inventory, "objects", on_objects);
    }

    LLSD get_script_usage(const LLSD& args)
    {
        LLViewerObject* root = rootObject(args);
        uuid_vec_t part_ids;
        for (LLViewerObject* object : linkset(root))
        {
            if (object->flagScripted())
            {
                part_ids.push_back(object->getID());
            }
        }
        LLSD parts = LLSD::emptyArray();
        S32 total = 0;
        for (const LLUUID& id : part_ids)
        {
            S32 count = 0;
            for (const auto& item : objectContents(id))
            {
                count += item->getType() == LLAssetType::AT_LSL_TEXT ? 1 : 0;
            }
            total += count;
            parts.append(llsd::map("object_id", id, "link", linkNumber(objectById(id)), "scripts", count));
        }
        return llsd::map("scripts", total, "parts_with_scripts", parts, "most_memory_kb", total * 64,
                         "note", "Memory is the most these scripts could use. Second Life reports real use only for your own attachments; see get_attachment_usage.");
    }
}

void FSMCPTools::registerObjectTools(Registry& tools)
{
    tools["find_objects"] = find_objects;
    tools["get_selected_objects"] = get_selected_objects;
    tools["select_object"] = select_object;
    tools["get_object"] = get_object;
    tools["find_object_by_uuid"] = [](const LLSD& args) { return get_object(llsd::map("object_id", args["id"])); };
    tools["list_linkset"] = list_linkset;
    tools["list_faces"] = list_faces;
    tools["get_face_uuids"] = get_face_uuids;
    tools["identify_face"] = identify_face;
    tools["capture_object"] = capture_object;
    tools["compare_screenshots"] = compare_screenshots;
    tools["get_object_uuids"] = get_object_uuids;
    tools["get_content_uuids"] = get_content_uuids;
    tools["find_asset_uses"] = find_asset_uses;
    tools["get_script_usage"] = get_script_usage;
}
