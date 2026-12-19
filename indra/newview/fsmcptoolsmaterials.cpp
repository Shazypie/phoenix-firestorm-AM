/**
 * @file fsmcptoolsmaterials.cpp
 * @brief MCP tools for textures, materials and media.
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

#include "indra_constants.h"
#include "llagent.h"
#include "lldrawable.h"
#include "llface.h"
#include "llfile.h"
#include "llgltfmateriallist.h"
#include "llimagepng.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "lllocalbitmaps.h"
#include "lllocalgltfmaterials.h"
#include "llmaterialmgr.h"
#include "llmediaentry.h"
#include "llpluginclassmedia.h"
#include "llsdserialize.h"
#include "llsdutil.h"
#include "llselectmgr.h"
#include "lltooldraganddrop.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewermedia.h"
#include "llviewerobject.h"
#include "llviewertexture.h"
#include "llviewertexturelist.h"
#include "llvovolume.h"

#include <algorithm>

using namespace FSMCPTools;

namespace
{
    constexpr S32 EVERY_PART = -1;
    constexpr F32 TEXTURE_TIMEOUT = 60.f;

    typedef std::function<void(LLViewerObject*, S32)> FaceEdit;

    std::vector<LLViewerObject*> parts_for(const LLSD& args)
    {
        if (args["link"].asInteger() == EVERY_PART)
        {
            return linkset(rootObject(args));
        }
        return { part(args) };
    }

    std::vector<S32> faces_for(LLViewerObject* object, const LLSD& args)
    {
        std::vector<S32> faces;
        if (!args.has("faces"))
        {
            for (S32 te = 0; te < object->getNumTEs(); ++te)
            {
                faces.push_back(te);
            }
            return faces;
        }
        for (const LLSD& face : llsd::inArray(args["faces"]))
        {
            if (face.asInteger() < 0 || face.asInteger() >= object->getNumTEs())
            {
                fail(llformat("There is no face %d. This part has %d faces.", (S32)face.asInteger(), (S32)object->getNumTEs()));
            }
            faces.push_back(face.asInteger());
        }
        return faces;
    }

    S32 one_face(LLViewerObject* object, const LLSD& args)
    {
        const S32 face = args["face"].asInteger();
        if (face < 0 || face >= object->getNumTEs())
        {
            fail(llformat("There is no face %d. This part has %d faces.", face, (S32)object->getNumTEs()));
        }
        return face;
    }

    // Changes the faces in args, then sends each part once. edit must not wait.
    LLSD edit_faces(const LLSD& args, const FaceEdit& edit)
    {
        const std::vector<LLViewerObject*> parts = parts_for(args);
        for (LLViewerObject* object : parts)
        {
            requireModify(object);
            faces_for(object, args); // refuse before changing anything
        }
        S32 count = 0;
        for (LLViewerObject* object : parts)
        {
            for (S32 te : faces_for(object, args))
            {
                edit(object, te);
                ++count;
            }
            object->sendTEUpdate();
        }
        return llsd::map("ok", true, "faces_changed", count);
    }

    // ---- Classic materials ----

    // Follows the rules of the Build window for alpha, and for when a face needs no material.
    void edit_material(LLViewerObject* object, S32 te, const std::function<void(LLMaterial&)>& edit)
    {
        const LLTextureEntry* entry = object->getTE((U8)te);
        const LLMaterialPtr now = entry->getMaterialParams();
        const bool has_alpha = object->isImageAlphaBlended((U8)te);
        const U8 usual = has_alpha ? LLMaterial::DIFFUSE_ALPHA_MODE_BLEND : LLMaterial::DIFFUSE_ALPHA_MODE_NONE;
        LLMaterialPtr material = now.notNull() ? new LLMaterial(now->asLLSD()) : new LLMaterial();
        material->setDiffuseAlphaMode(now.notNull() ? now->getDiffuseAlphaMode() : usual);
        edit(*material);
        if (material->getDiffuseAlphaMode() == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND && !has_alpha)
        {
            material->setDiffuseAlphaMode(LLMaterial::DIFFUSE_ALPHA_MODE_NONE);
        }
        if (material->getDiffuseAlphaMode() == usual && material->getNormalID().isNull() && material->getSpecularID().isNull())
        {
            LLMaterialMgr::getInstance()->remove(object->getID(), (U8)te);
            material = nullptr;
        }
        else
        {
            LLMaterialMgr::getInstance()->put(object->getID(), (U8)te, *material);
        }
        object->setTEMaterialParams((U8)te, material);
    }

    // ---- Textures ----

    struct Source
    {
        LLUUID asset;
        LLPointer<LLViewerInventoryItem> item;
    };

    Source source_from(const LLSD& args, LLAssetType::EType type)
    {
        if (args.has("item_id") == args.has("asset_id"))
        {
            fail("Give either item_id or asset_id.");
        }
        Source source;
        if (args.has("asset_id"))
        {
            source.asset = args["asset_id"].asUUID();
            return source;
        }
        source.item = inventoryItem(args["item_id"].asUUID());
        if (source.item->getType() != type)
        {
            fail(source.item->getName() + (type == LLAssetType::AT_TEXTURE ? " is not a texture." : " is not a PBR material."));
        }
        source.asset = source.item->getAssetUUID();
        if (source.asset.isNull() && type == LLAssetType::AT_MATERIAL)
        {
            source.asset = BLANK_MATERIAL_ASSET_ID;
        }
        return source;
    }

    // Puts a restricted item into the object first, as dragging it there does.
    void allow_source(const Source& source, const std::vector<LLViewerObject*>& parts)
    {
        if (source.item.isNull())
        {
            return;
        }
        const LLPermissions& perm = source.item->getPermissions();
        const bool unrestricted = (perm.getMaskBase() & PERM_ITEM_UNRESTRICTED) == PERM_ITEM_UNRESTRICTED;
        const bool library = gInventory.isObjectDescendentOf(source.item->getUUID(), gInventory.getLibraryRootFolderID());
        if (!perm.allowCopyBy(gAgentID) && parts.size() > 1)
        {
            fail(source.item->getName() + " can't be copied, so it can go on one part only.");
        }
        for (LLViewerObject* object : parts)
        {
            requireModify(object);
            if (!library && !unrestricted && object->isAttachment())
            {
                fail(source.item->getName() + " has restricted permissions, so it can't go on something you are wearing.");
            }
            if (!LLToolDragAndDrop::handleDropMaterialProtections(object, source.item,
                    library ? LLToolDragAndDrop::SOURCE_LIBRARY : LLToolDragAndDrop::SOURCE_AGENT, LLUUID::null))
            {
                fail("This object won't accept " + source.item->getName() + ". Try again in a few seconds.");
            }
        }
    }

    LLSD set_face_texture(const LLSD& args)
    {
        const Source source = source_from(args, LLAssetType::AT_TEXTURE);
        allow_source(source, parts_for(args));
        S32 pbr = 0;
        LLSD result = edit_faces(args, [&](LLViewerObject* object, S32 te)
        {
            object->setTETexture((U8)te, source.asset);
            pbr += object->getRenderMaterialID((U8)te).notNull() ? 1 : 0;
        });
        if (pbr > 0)
        {
            result["note"] = llformat("%d of these faces have a PBR material, which hides this texture. Use remove_pbr_material or set_pbr_textures.", pbr);
        }
        return result;
    }

    LLSD set_normal_map(const LLSD& args)
    {
        const bool builtin = args.has("bumpiness");
        const bool remove = args["remove"].asBoolean();
        Source source;
        if (!builtin && !remove)
        {
            source = source_from(args, LLAssetType::AT_TEXTURE);
            allow_source(source, parts_for(args));
        }
        if (builtin && (args["bumpiness"].asInteger() < 0 || args["bumpiness"].asInteger() > 17))
        {
            fail("bumpiness must be from 0 to 17. 0 is none, 1 brightness, 2 darkness.");
        }
        return edit_faces(args, [&](LLViewerObject* object, S32 te)
        {
            object->setTEBumpmap((U8)te, builtin ? (U8)args["bumpiness"].asInteger() : 0);
            edit_material(object, te, [&source](LLMaterial& m) { m.setNormalID(source.asset); });
        });
    }

    LLSD set_specular_map(const LLSD& args)
    {
        static const std::map<std::string, U8> shines = { { "none", 0 }, { "low", 1 }, { "medium", 2 }, { "high", 3 } };
        const bool builtin = args.has("shine");
        const bool remove = args["remove"].asBoolean();
        const bool texture = args.has("item_id") || args.has("asset_id");
        Source source;
        if (texture && !builtin && !remove)
        {
            source = source_from(args, LLAssetType::AT_TEXTURE);
            allow_source(source, parts_for(args));
        }
        auto byte = [&args](const char* key) { return (U8)llclamp((S32)args[key].asInteger(), 0, 255); };
        return edit_faces(args, [&](LLViewerObject* object, S32 te)
        {
            if (builtin || remove || texture)
            {
                object->setTEShiny((U8)te, builtin ? shines.at(args["shine"].asString()) : 0);
            }
            const LLMaterialPtr now = object->getTE((U8)te)->getMaterialParams();
            if (!builtin && !remove && !texture && (now.isNull() || now->getSpecularID().isNull()))
            {
                fail("Face " + std::to_string(te) + " has no shine texture. Give item_id or asset_id too.");
            }
            edit_material(object, te, [&](LLMaterial& m)
            {
                if (builtin || remove || texture) { m.setSpecularID(source.asset); }
                if (args.has("color"))            { m.setSpecularLightColor(LLColor4U(colorFrom(args["color"], 1.f))); }
                if (args.has("glossiness"))       { m.setSpecularLightExponent(byte("glossiness")); }
                if (args.has("environment"))      { m.setEnvironmentIntensity(byte("environment")); }
            });
        });
    }

    LLSD set_face_alpha(const LLSD& args)
    {
        static const std::map<std::string, U8> modes = { { "none", 0 }, { "blending", 1 }, { "masking", 2 }, { "emissive", 3 } };
        return edit_faces(args, [&](LLViewerObject* object, S32 te)
        {
            if (args.has("transparency"))
            {
                LLColor4 color = object->getTE((U8)te)->getColor();
                color.mV[VW] = 1.f - llclamp((F32)args["transparency"].asReal(), 0.f, 100.f) / 100.f;
                object->setTEColor((U8)te, color);
            }
            if (args.has("mode") || args.has("cutoff"))
            {
                edit_material(object, te, [&args](LLMaterial& m)
                {
                    if (args.has("mode"))   { m.setDiffuseAlphaMode(modes.at(args["mode"].asString())); }
                    if (args.has("cutoff")) { m.setAlphaMaskCutoff((U8)llclamp((S32)args["cutoff"].asInteger(), 0, 255)); }
                });
            }
        });
    }

    LLSD set_face_effects(const LLSD& args)
    {
        return edit_faces(args, [&args](LLViewerObject* object, S32 te)
        {
            if (args.has("glow"))       { object->setTEGlow((U8)te, llclamp((F32)args["glow"].asReal(), 0.f, 1.f)); }
            if (args.has("fullbright")) { object->setTEFullbright((U8)te, args["fullbright"].asBoolean() ? 1 : 0); }
            if (args.has("hide_water") && args["hide_water"].asBoolean())
            {
                // The same settings as Hide Water in the Build window.
                object->setTEBumpmap((U8)te, 0);
                object->setTEShiny((U8)te, 0);
                LLColor4 color = object->getTE((U8)te)->getColor();
                color.mV[VW] = 1.f;
                object->setTEColor((U8)te, color);
                object->setTETexture((U8)te, IMG_ALPHA_GRAD);
                edit_material(object, te, [](LLMaterial& m)
                {
                    m.setNormalID(LLUUID::null);
                    m.setSpecularID(LLUUID::null);
                    m.setDiffuseAlphaMode(LLMaterial::DIFFUSE_ALPHA_MODE_BLEND);
                });
            }
            else if (args.has("hide_water"))
            {
                object->clearTEWaterExclusion((U8)te);
            }
        });
    }

    LLSD clear_face(const LLSD& args)
    {
        return edit_faces(args, [](LLViewerObject* object, S32 te)
        {
            const U8 face = (U8)te;
            if (object->getRenderMaterialID(face).notNull())
            {
                object->setRenderMaterialID(face, LLUUID::null);
            }
            object->setTETexture(face, IMG_WHITE);
            object->setTEColor(face, LLColor4::white);
            object->setTEGlow(face, 0.f);
            object->setTEFullbright(face, 0);
            object->setTEBumpmap(face, 0);
            object->setTEShiny(face, 0);
            object->setTETexGen(face, LLTextureEntry::TEX_GEN_DEFAULT);
            object->setTEScale(face, 1.f, 1.f);
            object->setTEOffset(face, 0.f, 0.f);
            object->setTERotation(face, 0.f);
            edit_material(object, te, [object, face](LLMaterial& m)
            {
                m = LLMaterial();
                m.setDiffuseAlphaMode(object->isImageAlphaBlended(face) ? LLMaterial::DIFFUSE_ALPHA_MODE_BLEND : LLMaterial::DIFFUSE_ALPHA_MODE_NONE);
            });
        });
    }

    LLSD set_texture_mapping(const LLSD& args)
    {
        const std::string map = args.has("map") ? args["map"].asString() : "texture";
        return edit_faces(args, [&](LLViewerObject* object, S32 te)
        {
            const U8 face = (U8)te;
            if (args.has("mapping"))
            {
                object->setTETexGen(face, args["mapping"].asString() == "planar" ? LLTextureEntry::TEX_GEN_PLANAR : LLTextureEntry::TEX_GEN_DEFAULT);
            }
            LLSD repeats = args["repeats"];
            if (args.has("repeats_per_metre"))
            {
                U32 s = 0, t = 0;
                if (!LLPrimitive::getTESTAxes(face, &s, &t))
                {
                    fail("repeats_per_metre doesn't work on this face. Use repeats.");
                }
                const F32 density = (F32)args["repeats_per_metre"].asReal();
                repeats = llsd::array(object->getScale().mV[s] * density, object->getScale().mV[t] * density);
            }
            const LLSD& offset = args["offset"];
            const F32 rotation = (F32)args["rotation_degrees"].asReal() * DEG_TO_RAD;
            if (map == "texture")
            {
                if (repeats.isDefined())          { object->setTEScale(face, (F32)repeats[0].asReal(), (F32)repeats[1].asReal()); }
                if (offset.isDefined())           { object->setTEOffset(face, (F32)offset[0].asReal(), (F32)offset[1].asReal()); }
                if (args.has("rotation_degrees")) { object->setTERotation(face, rotation); }
                return;
            }
            const bool normal = map == "normal";
            const LLMaterialPtr now = object->getTE(face)->getMaterialParams();
            if (now.isNull() || (normal ? now->getNormalID() : now->getSpecularID()).isNull())
            {
                fail("Face " + std::to_string(te) + " has no " + map + " map.");
            }
            edit_material(object, te, [&](LLMaterial& m)
            {
                if (repeats.isDefined())
                {
                    normal ? m.setNormalRepeat((F32)repeats[0].asReal(), (F32)repeats[1].asReal())
                           : m.setSpecularRepeat((F32)repeats[0].asReal(), (F32)repeats[1].asReal());
                }
                if (offset.isDefined())
                {
                    normal ? m.setNormalOffset((F32)offset[0].asReal(), (F32)offset[1].asReal())
                           : m.setSpecularOffset((F32)offset[0].asReal(), (F32)offset[1].asReal());
                }
                if (args.has("rotation_degrees"))
                {
                    normal ? m.setNormalRotation(rotation) : m.setSpecularRotation(rotation);
                }
            });
        });
    }

    // Gives the normal and shine maps the placement of the main texture.
    void sync_maps(LLViewerObject* object, S32 te)
    {
        const LLTextureEntry* entry = object->getTE((U8)te);
        if (entry->getMaterialParams().isNull())
        {
            return;
        }
        F32 s, t, u, v;
        entry->getScale(&s, &t);
        entry->getOffset(&u, &v);
        const F32 rotation = entry->getRotation();
        edit_material(object, te, [=](LLMaterial& m)
        {
            m.setNormalRepeat(s, t);
            m.setNormalOffset(u, v);
            m.setNormalRotation(rotation);
            m.setSpecularRepeat(s, t);
            m.setSpecularOffset(u, v);
            m.setSpecularRotation(rotation);
        });
    }

    LLFace* drawn_face(LLViewerObject* object, S32 te)
    {
        LLFace* face = object->mDrawable.notNull() && te < object->mDrawable->getNumFaces() ? object->mDrawable->getFace(te) : nullptr;
        return face && object->getVolume() && te < object->getVolume()->getNumVolumeFaces() ? face : nullptr;
    }

    LLSD align_planar_faces(const LLSD& args)
    {
        LLViewerObject* from = part(args);
        const S32 from_te = one_face(from, args);
        const LLFace* center = drawn_face(from, from_te);
        if (!center || from->getTE((U8)from_te)->getTexGen() != LLTextureEntry::TEX_GEN_PLANAR)
        {
            fail("That face must use planar mapping and be in view. Use set_texture_mapping first.");
        }
        std::vector<LLViewerObject*> targets;
        for (const LLUUID& id : ids(args["target_ids"]))
        {
            targets.push_back(objectById(id));
        }
        if (targets.empty())
        {
            targets = linkset(from->getRootEdit());
        }
        for (LLViewerObject* object : targets)
        {
            requireModify(object);
        }
        S32 aligned = 0;
        for (LLViewerObject* object : targets)
        {
            for (S32 te = 0; te < object->getNumTEs(); ++te)
            {
                LLFace* face = drawn_face(object, te);
                LLVector2 offset, scale;
                F32 rotation = 0.f;
                if (!face || face == center || !face->calcAlignedPlanarTE(center, &offset, &scale, &rotation))
                {
                    continue;
                }
                object->setTEOffset((U8)te, offset.mV[VX], offset.mV[VY]);
                object->setTEScale((U8)te, scale.mV[VX], scale.mV[VY]);
                object->setTERotation((U8)te, rotation);
                sync_maps(object, te);
                if (object->getRenderMaterialID((U8)te).notNull())
                {
                    LLGLTFMaterial* now = object->getTE((U8)te)->getGLTFMaterialOverride();
                    LLPointer<LLGLTFMaterial> look = now ? new LLGLTFMaterial(*now) : new LLGLTFMaterial();
                    for (U32 i = 0; i < LLGLTFMaterial::GLTF_TEXTURE_INFO_COUNT; ++i)
                    {
                        if (face->calcAlignedPlanarGLTF(center, &offset, &scale, &rotation, i))
                        {
                            look->mTextureTransform[i].mOffset = offset;
                            look->mTextureTransform[i].mScale = scale;
                            look->mTextureTransform[i].mRotation = rotation;
                        }
                    }
                    LLGLTFMaterialList::queueModify(object, te, look);
                }
                ++aligned;
            }
            object->sendTEUpdate();
        }
        return llsd::map("ok", true, "faces_aligned", aligned,
                         "note", aligned ? "" : "No other face uses planar mapping.");
    }

    // ---- PBR materials ----

    // Puts a PBR material on a face, keeping the repeats, offset and rotation it had.
    void put_pbr(LLViewerObject* object, S32 te, const LLUUID& asset)
    {
        LLTextureEntry* entry = object->getTE((U8)te);
        const LLGLTFMaterial::TextureTransform plain;
        LLPointer<LLGLTFMaterial> keep = new LLGLTFMaterial();
        bool needed = false;
        if (const LLGLTFMaterial* now = entry->getGLTFMaterialOverride())
        {
            keep->mTextureTransform = now->mTextureTransform;
            needed = std::any_of(keep->mTextureTransform.begin(), keep->mTextureTransform.end(), [&plain](const auto& t) { return t != plain; });
        }
        else if (object->getRenderMaterialID((U8)te).isNull())
        {
            F32 s, t, u, v;
            entry->getScale(&s, &t);
            entry->getOffset(&u, &v);
            LLGLTFMaterial::TextureTransform moved;
            LLGLTFMaterial::convertTextureTransformToPBR(s, t, u, v, entry->getRotation(), moved.mScale, moved.mOffset, moved.mRotation);
            keep->mTextureTransform.fill(moved);
            needed = moved != plain;
        }
        if (needed)
        {
            LLGLTFMaterialList::queueApply(object, te, asset, keep);
            object->setRenderMaterialID(te, asset, false, true);
            entry->setGLTFMaterialOverride(keep);
        }
        else
        {
            object->setRenderMaterialID(te, asset);
        }
    }

    LLSD apply_pbr_material(const LLSD& args)
    {
        const Source source = source_from(args, LLAssetType::AT_MATERIAL);
        allow_source(source, parts_for(args));
        return edit_faces(args, [&source](LLViewerObject* object, S32 te) { put_pbr(object, te, source.asset); });
    }

    // Refuses when a face shows a material that the object's contents say can't be modified.
    void require_pbr_edit(const LLSD& args)
    {
        uuid_vec_t part_ids;
        for (LLViewerObject* object : parts_for(args))
        {
            requireModify(object);
            part_ids.push_back(object->getID());
        }
        for (const LLUUID& id : part_ids)
        {
            const auto contents = objectContents(id);
            LLViewerObject* object = objectById(id);
            for (S32 te : faces_for(object, args))
            {
                const LLUUID material = object->getRenderMaterialID((U8)te);
                if (material.isNull())
                {
                    fail("Face " + std::to_string(te) + " has no PBR material. Use apply_pbr_material first.");
                }
                for (const auto& item : contents)
                {
                    if (item->getAssetUUID() == material && !item->getPermissions().allowModifyBy(gAgentID))
                    {
                        fail("The PBR material on face " + std::to_string(te) + " can't be modified.");
                    }
                }
            }
        }
    }

    LLSD edit_pbr(const LLSD& args, const std::function<void(LLGLTFMaterial& look, const LLGLTFMaterial* now)>& edit)
    {
        require_pbr_edit(args);
        return edit_faces(args, [&edit](LLViewerObject* object, S32 te)
        {
            LLTextureEntry* entry = object->getTE((U8)te);
            const LLGLTFMaterial* before = entry->getGLTFMaterialOverride();
            const LLGLTFMaterial* now = entry->getGLTFRenderMaterial() ? entry->getGLTFRenderMaterial() : entry->getGLTFMaterial();
            LLPointer<LLGLTFMaterial> look = before ? new LLGLTFMaterial(*before) : new LLGLTFMaterial();
            edit(*look, now);
            object->setTEGLTFMaterialOverride((U8)te, look);
            LLGLTFMaterialList::queueModify(object, te, look);
        });
    }

    void set_pbr_values(LLGLTFMaterial& look, const LLGLTFMaterial* now, const LLSD& args, bool for_override)
    {
        auto number = [&args](const char* key) { return llclamp((F32)args[key].asReal(), 0.f, 1.f); };
        if (args.has("color") || args.has("transparency"))
        {
            LLColor4 base = now ? now->mBaseColor : look.mBaseColor;
            if (args.has("color"))
            {
                base = linearColor4(colorFrom(args["color"], base.mV[VW]));
            }
            if (args.has("transparency"))
            {
                base.mV[VW] = 1.f - llclamp((F32)args["transparency"].asReal(), 0.f, 100.f) / 100.f;
            }
            look.setBaseColorFactor(base, for_override);
        }
        if (args.has("metallic"))     { look.setMetallicFactor(number("metallic"), for_override); }
        if (args.has("roughness"))    { look.setRoughnessFactor(number("roughness"), for_override); }
        if (args.has("emissive"))     { look.setEmissiveColorFactor(LLColor3(linearColor4(colorFrom(args["emissive"], 1.f))), for_override); }
        if (args.has("cutoff"))       { look.setAlphaCutoff(number("cutoff"), for_override); }
        if (args.has("double_sided")) { look.setDoubleSided(args["double_sided"].asBoolean(), for_override); }
        if (args.has("alpha_mode"))
        {
            const std::string mode = args["alpha_mode"].asString();
            look.setAlphaMode(mode == "blend" ? LLGLTFMaterial::ALPHA_MODE_BLEND : mode == "mask" ? LLGLTFMaterial::ALPHA_MODE_MASK
                                                                                                  : LLGLTFMaterial::ALPHA_MODE_OPAQUE, for_override);
        }
    }

    // Takes an inventory item or an asset UUID. Textures in a PBR look must be free to copy and give away.
    LLUUID pbr_texture(const LLUUID& id)
    {
        const LLViewerInventoryItem* item = gInventory.getItem(gInventory.getLinkedItemID(id));
        if (!item)
        {
            return id;
        }
        if (item->getType() != LLAssetType::AT_TEXTURE)
        {
            fail(item->getName() + " is not a texture.");
        }
        if (!item->getPermissions().allowOperationBy(PERM_COPY, gAgentID) || !item->getPermissions().allowOperationBy(PERM_TRANSFER, gAgentID))
        {
            fail(item->getName() + " must allow copy and transfer to be used in a PBR material.");
        }
        return item->getAssetUUID();
    }

    void set_pbr_texture_ids(LLGLTFMaterial& look, const LLSD& args, bool for_override)
    {
        static const std::pair<const char*, LLGLTFMaterial::TextureInfo> textures[] = {
            { "base_color_id", LLGLTFMaterial::GLTF_TEXTURE_INFO_BASE_COLOR }, { "normal_id", LLGLTFMaterial::GLTF_TEXTURE_INFO_NORMAL },
            { "metallic_roughness_id", LLGLTFMaterial::GLTF_TEXTURE_INFO_METALLIC_ROUGHNESS }, { "emissive_id", LLGLTFMaterial::GLTF_TEXTURE_INFO_EMISSIVE } };
        for (const auto& [key, info] : textures)
        {
            if (args.has(key))
            {
                look.setTextureId(info, pbr_texture(args[key].asUUID()), for_override);
            }
        }
    }

    LLSD set_pbr_mapping(const LLSD& args)
    {
        static const std::map<std::string, U32> maps = { { "base_color", 0 }, { "normal", 1 }, { "metallic_roughness", 2 }, { "emissive", 3 } };
        const std::string map = args.has("map") ? args["map"].asString() : "all";
        return edit_pbr(args, [&](LLGLTFMaterial& look, const LLGLTFMaterial*)
        {
            for (U32 i = 0; i < LLGLTFMaterial::GLTF_TEXTURE_INFO_COUNT; ++i)
            {
                if (map != "all" && maps.at(map) != i)
                {
                    continue;
                }
                LLGLTFMaterial::TextureTransform& t = look.mTextureTransform[i];
                if (args.has("repeats"))          { t.mScale.set((F32)args["repeats"][0].asReal(), (F32)args["repeats"][1].asReal()); }
                if (args.has("offset"))           { t.mOffset.set((F32)args["offset"][0].asReal(), (F32)args["offset"][1].asReal()); }
                if (args.has("rotation_degrees")) { t.mRotation = (F32)args["rotation_degrees"].asReal() * DEG_TO_RAD; }
            }
        });
    }

    LLSD save_pbr_item(const LLGLTFMaterial& material, const LLSD& args)
    {
        for (const LLUUID& texture : material.mTextureId)
        {
            if (LLLocalBitmapMgr::getInstance()->isLocal(texture))
            {
                fail("This look uses a local preview texture. Upload the texture first.");
            }
        }
        LLGLTFMaterial asset = material;
        asset.sanitizeAssetMaterial();
        const LLSD data = llsd::map("version", LLGLTFMaterial::ASSET_VERSION, "type", LLGLTFMaterial::ASSET_TYPE, "data", asset.asJSON());
        std::ostringstream text;
        LLSDSerialize::serialize(data, text, LLSDSerialize::LLSD_BINARY);
        const LLUUID item_id = createAssetItem(inventoryFolder(args, "folder_id", LLAssetType::AT_MATERIAL), LLAssetType::AT_MATERIAL,
            LLInventoryType::IT_MATERIAL, NO_INV_SUBTYPE, args["name"].asString(), text.str(), "UpdateMaterialAgentInventory", "Materials");
        return llsd::map("item_id", item_id);
    }

    LLSD create_pbr_material(const LLSD& args)
    {
        LLGLTFMaterial material;
        set_pbr_values(material, nullptr, args, false);
        set_pbr_texture_ids(material, args, false);
        return save_pbr_item(material, args);
    }

    LLSD save_face_as_material(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        const LLUUID id = object->getID();
        const S32 te = one_face(object, args);
        if (!fullPermission(propertiesOf(object).permissions))
        {
            fail("You need full permission on this object to save its materials.");
        }
        for (const auto& item : objectContents(id))
        {
            if (item->getAssetUUID() == objectById(id)->getRenderMaterialID((U8)te) && !fullPermission(item->getPermissions()))
            {
                fail("You don't have full permission on this face's material.");
            }
        }
        const LLTextureEntry* entry = objectById(id)->getTE((U8)te);
        const LLGLTFMaterial* look = entry ? (entry->getGLTFRenderMaterial() ? entry->getGLTFRenderMaterial() : entry->getGLTFMaterial()) : nullptr;
        if (!look)
        {
            fail("This face has no PBR material, or it is still loading.");
        }
        const LLGLTFMaterial copy = *look;
        return save_pbr_item(copy, args);
    }

    // ---- Copying and finding ----

    LLSD copy_face_style(const LLSD& args)
    {
        LLViewerObject* from = part(args);
        const LLUUID from_id = from->getID();
        const LLUUID root_id = from->getRootEdit()->getID();
        const S32 te = one_face(from, args);
        LLSD to = llsd::map("object_id", args.has("target_id") ? args["target_id"].asUUID() : from_id);
        if (args.has("target_link")) { to["link"] = args["target_link"]; }
        if (args.has("faces"))       { to["faces"] = args["faces"]; }
        for (LLViewerObject* object : parts_for(to))
        {
            requireModify(object);
            if (object->getRootEdit()->getID() != root_id)
            {
                // Otherwise this could copy textures the user may not copy.
                if (!fullPermission(propertiesOf(objectById(root_id)).permissions) || !fullPermission(propertiesOf(objectById(from_id)).permissions))
                {
                    fail("You need full permission on the first object to copy its look to another object.");
                }
                break;
            }
        }
        from = objectById(from_id);
        const LLTextureEntry style = *from->getTE((U8)te);
        const LLUUID pbr = from->getRenderMaterialID((U8)te);
        const LLPointer<LLGLTFMaterial> look = style.getGLTFMaterialOverride() ? new LLGLTFMaterial(*style.getGLTFMaterialOverride()) : nullptr;
        return edit_faces(to, [&](LLViewerObject* object, S32 target)
        {
            const U8 face = (U8)target;
            if (object == from && target == te)
            {
                return;
            }
            F32 s, t, u, v;
            style.getScale(&s, &t);
            style.getOffset(&u, &v);
            object->setTETexture(face, style.getID());
            object->setTEColor(face, style.getColor());
            object->setTEScale(face, s, t);
            object->setTEOffset(face, u, v);
            object->setTERotation(face, style.getRotation());
            object->setTEGlow(face, style.getGlow());
            object->setTEFullbright(face, style.getFullbright());
            object->setTEBumpmap(face, style.getBumpmap());
            object->setTEShiny(face, style.getShiny());
            object->setTETexGen(face, style.getTexGen());
            edit_material(object, target, [&style](LLMaterial& m)
            {
                const LLMaterialPtr other = style.getMaterialParams();
                m = other.notNull() ? LLMaterial(other->asLLSD()) : LLMaterial();
                if (other.isNull())
                {
                    m.setDiffuseAlphaMode(LLMaterial::DIFFUSE_ALPHA_MODE_BLEND);
                }
            });
            if (pbr.notNull() && look.notNull())
            {
                LLGLTFMaterialList::queueApply(object, target, pbr, look);
                object->setRenderMaterialID(target, pbr, false, true);
                object->getTE(face)->setGLTFMaterialOverride(new LLGLTFMaterial(*look));
            }
            else if (pbr.notNull() || object->getRenderMaterialID(face).notNull())
            {
                object->setRenderMaterialID(target, pbr);
            }
        });
    }

    LLSD find_matching_faces(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        LLUUID texture = args["asset_id"].asUUID(), pbr = texture;
        if (!args.has("asset_id"))
        {
            if (!args.has("face"))
            {
                fail("Give face or asset_id.");
            }
            const S32 te = one_face(object, args);
            pbr = object->getRenderMaterialID((U8)te);
            texture = pbr.isNull() ? object->getTE((U8)te)->getID() : LLUUID::null;
        }
        const std::vector<LLViewerObject*> parts = linkset(object->getRootEdit());
        LLSelectMgr* mgr = LLSelectMgr::getInstance();
        const bool select = args["select"].asBoolean();
        if (select)
        {
            gSavedSettings.setBOOL("EditLinkedParts", true);
            mgr->deselectAll();
        }
        LLSD found = LLSD::emptyArray();
        for (size_t i = 0; i < parts.size(); ++i)
        {
            LLSD faces = LLSD::emptyArray();
            for (S32 te = 0; te < parts[i]->getNumTEs(); ++te)
            {
                if ((pbr.notNull() && parts[i]->getRenderMaterialID((U8)te) == pbr)
                    || (texture.notNull() && parts[i]->getTE((U8)te)->getID() == texture))
                {
                    faces.append(te);
                    if (select)
                    {
                        mgr->addAsIndividual(parts[i], te);
                    }
                }
            }
            if (faces.size() > 0)
            {
                found.append(llsd::map("link", (S32)i + 1, "object_id", parts[i]->getID(), "faces", faces));
            }
        }
        return llsd::map("parts", found);
    }

    LLSD replace_asset_uuid(const LLSD& args)
    {
        const LLUUID before = args["asset_id"].asUUID(), after = args["new_asset_id"].asUUID();
        S32 count = 0;
        edit_faces(llsd::map("object_id", args["object_id"], "link", EVERY_PART), [&](LLViewerObject* object, S32 te)
        {
            if (object->getTE((U8)te)->getID() == before)
            {
                object->setTETexture((U8)te, after);
                ++count;
            }
            const LLMaterialPtr now = object->getTE((U8)te)->getMaterialParams();
            if (now.notNull() && (now->getNormalID() == before || now->getSpecularID() == before))
            {
                edit_material(object, te, [&](LLMaterial& m)
                {
                    if (m.getNormalID() == before)   { m.setNormalID(after); }
                    if (m.getSpecularID() == before) { m.setSpecularID(after); }
                });
                ++count;
            }
            if (object->getRenderMaterialID((U8)te) == before)
            {
                put_pbr(object, te, after);
                ++count;
            }
        });
        return llsd::map("replaced", count);
    }

    // ---- Media ----

    LLVOVolume* media_part(const LLSD& args)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        LLVOVolume* volume = dynamic_cast<LLVOVolume*>(object);
        if (!volume)
        {
            fail("Media works on prims and mesh only.");
        }
        return volume;
    }

    LLSD set_face_media(const LLSD& args)
    {
        LLVOVolume* volume = media_part(args);
        const std::string url = args["url"].asString();
        if (url.compare(0, 7, "http://") != 0 && url.compare(0, 8, "https://") != 0)
        {
            fail("The address must start with http:// or https://.");
        }
        if (url.size() > (size_t)LLMediaEntry::MAX_URL_LENGTH)
        {
            fail("The address is too long.");
        }
        LLSD media;
        media[LLMediaEntry::HOME_URL_KEY] = url;
        media[LLMediaEntry::CURRENT_URL_KEY] = url;
        static const std::pair<const char*, const char*> options[] = {
            { "auto_play", LLMediaEntry::AUTO_PLAY_KEY }, { "auto_loop", LLMediaEntry::AUTO_LOOP_KEY }, { "auto_scale", LLMediaEntry::AUTO_SCALE_KEY },
            { "width", LLMediaEntry::WIDTH_PIXELS_KEY }, { "height", LLMediaEntry::HEIGHT_PIXELS_KEY } };
        for (const auto& [from, to] : options)
        {
            if (args.has(from))
            {
                media[to] = args[from];
            }
        }
        const std::vector<S32> faces = faces_for(volume, args);
        for (S32 te : faces)
        {
            volume->clearTEWaterExclusion((U8)te);
            volume->setTEMediaFlags((U8)te, LLTextureEntry::MF_HAS_MEDIA);
            volume->syncMediaData(te, media, true, true);
        }
        volume->sendTEUpdate();
        if (volume->hasMedia())
        {
            volume->sendMediaDataUpdate();
        }
        return llsd::map("ok", true, "faces_changed", (S32)faces.size());
    }

    LLSD remove_face_media(const LLSD& args)
    {
        LLVOVolume* volume = media_part(args);
        for (S32 te : faces_for(volume, args))
        {
            volume->setTEMediaFlags((U8)te, 0);
        }
        volume->sendTEUpdate();
        if (volume->hasMedia())
        {
            volume->sendMediaDataUpdate();
        }
        return LLSD();
    }

    LLSD align_media(const LLSD& args)
    {
        S32 fitted = 0;
        edit_faces(args, [&fitted](LLViewerObject* object, S32 te)
        {
            const LLTextureEntry* entry = object->getTE((U8)te);
            const LLMediaEntry* data = entry->hasMedia() ? entry->getMediaData() : nullptr;
            viewer_media_t media = LLViewerMedia::getInstance()->getMediaImplFromTextureID(data ? data->getMediaID() : entry->getID());
            LLPluginClassMedia* plugin = media.notNull() ? media->getMediaPlugin() : nullptr;
            if (!plugin || plugin->getTextureWidth() <= 0 || plugin->getTextureHeight() <= 0)
            {
                return;
            }
            const F32 s = (F32)plugin->getWidth() / (F32)plugin->getTextureWidth();
            const F32 t = (F32)plugin->getHeight() / (F32)plugin->getTextureHeight();
            object->setTEScale((U8)te, s, t);
            object->setTEOffset((U8)te, -(1.f - s) / 2.f, -(1.f - t) / 2.f);
            ++fitted;
        });
        if (fitted == 0)
        {
            fail("No media is playing on these faces, so there is nothing to fit.");
        }
        return llsd::map("ok", true, "faces_changed", fitted);
    }

    // ---- Pictures of textures, and local previews ----

    void texture_loaded(bool success, LLViewerFetchedTexture*, LLImageRaw* raw, LLImageRaw*, S32, bool final, void* data)
    {
        if (!final && success)
        {
            return;
        }
        // The callback owns this copy, so it stays valid if the tool stopped waiting.
        std::pair<AnswerPtr, std::string>* request = static_cast<std::pair<AnswerPtr, std::string>*>(data);
        bool ok = false;
        if (success && raw)
        {
            LLPointer<LLImagePNG> png = new LLImagePNG;
            ok = png->encode(raw, 0.f) && png->save(request->second);
        }
        request->first->set(ok);
        delete request;
    }

    // Shown only in this viewer: the faces are not sent to the region.
    LLSD preview_locally(const LLSD& args, const std::function<void(LLViewerObject*, S32)>& show)
    {
        LLViewerObject* object = part(args);
        requireModify(object);
        for (S32 te : faces_for(object, args))
        {
            show(object, te);
        }
        return llsd::map("ok", true, "note", "Only you see this. It goes away when the object updates, or when you log out. Other face edits on this object may send it, so finish those first.");
    }
}

void FSMCPTools::saveTexture(const LLUUID& asset_id, const std::string& path)
{
    LLPointer<LLViewerFetchedTexture> texture = LLViewerTextureManager::getFetchedTexture(asset_id, FTT_DEFAULT, MIPMAP_TRUE,
                                                                                         LLGLTexture::BOOST_PREVIEW, LLViewerTexture::LOD_TEXTURE);
    AnswerPtr answer = std::make_shared<Answer>();
    texture->forceToSaveRawImage(0);
    texture->setLoadedCallback(texture_loaded, 0, true, false, new std::pair<AnswerPtr, std::string>(answer, path), nullptr);
    if (!waitFor(answer, TEXTURE_TIMEOUT, "Loading the texture").asBoolean())
    {
        fail("The texture could not be loaded or saved.");
    }
}

void FSMCPTools::registerMaterialTools(Registry& tools)
{
    tools["set_face_color"] = [](const LLSD& args)
    {
        return edit_faces(args, [&args](LLViewerObject* object, S32 te)
        {
            object->setTEColor((U8)te, colorFrom(args["color"], object->getTE((U8)te)->getColor().mV[VW]));
        });
    };
    tools["set_face_alpha"] = set_face_alpha;
    tools["set_face_effects"] = set_face_effects;
    tools["copy_face_style"] = copy_face_style;
    tools["find_matching_faces"] = find_matching_faces;
    tools["clear_face"] = clear_face;
    tools["set_face_texture"] = set_face_texture;
    tools["set_normal_map"] = set_normal_map;
    tools["set_specular_map"] = set_specular_map;
    tools["set_texture_mapping"] = set_texture_mapping;
    tools["align_planar_faces"] = align_planar_faces;
    tools["sync_texture_maps"] = [](const LLSD& args) { return edit_faces(args, sync_maps); };
    tools["apply_pbr_material"] = apply_pbr_material;
    tools["remove_pbr_material"] = [](const LLSD& args)
    {
        return edit_faces(args, [](LLViewerObject* object, S32 te) { object->setRenderMaterialID(te, LLUUID::null); });
    };
    tools["edit_pbr_material"] = [](const LLSD& args)
    {
        return edit_pbr(args, [&args](LLGLTFMaterial& look, const LLGLTFMaterial* now) { set_pbr_values(look, now, args, true); });
    };
    tools["set_pbr_textures"] = [](const LLSD& args)
    {
        return edit_pbr(args, [&args](LLGLTFMaterial& look, const LLGLTFMaterial*) { set_pbr_texture_ids(look, args, true); });
    };
    tools["set_pbr_mapping"] = set_pbr_mapping;
    tools["create_pbr_material"] = create_pbr_material;
    tools["save_face_as_material"] = save_face_as_material;
    tools["set_face_media"] = set_face_media;
    tools["remove_face_media"] = remove_face_media;
    tools["align_media"] = align_media;
    tools["replace_asset_uuid"] = replace_asset_uuid;
    tools["preview_texture"] = [](const LLSD& args)
    {
        const LLUUID asset = args["asset_id"].asUUID();
        LLInventoryModel::cat_array_t folders;
        LLInventoryModel::item_array_t items;
        LLAssetIDMatches same(asset);
        gInventory.collectDescendentsIf(LLUUID::null, folders, items, LLInventoryModel::INCLUDE_TRASH, same);
        const bool allowed = asset == IMG_WHITE || std::any_of(items.begin(), items.end(), [](const auto& item)
        {
            return fullPermission(item->getPermissions()) || gInventory.isObjectDescendentOf(item->getUUID(), gInventory.getLibraryRootFolderID());
        });
        if (!allowed)
        {
            fail("You can preview textures from the Library, and textures in your inventory that you have full permission on.");
        }
        const std::string path = temporaryFile(".png");
        saveTexture(asset, path);
        return llsd::map("images", llsd::array(path));
    };
    tools["preview_local_texture"] = [](const LLSD& args)
    {
        const std::string path = allowedPath(args["path"].asString());
        LLLocalBitmapMgr* local = LLLocalBitmapMgr::getInstance();
        const LLUUID world = local->getWorldID(local->addUnit(path));
        if (world.isNull())
        {
            fail("Firestorm can't read this picture. Use PNG, JPEG, TGA or BMP, up to 2048 by 2048.");
        }
        return preview_locally(args, [&world](LLViewerObject* object, S32 te) { object->setTETexture((U8)te, world); });
    };
    tools["preview_local_material"] = [](const LLSD& args)
    {
        const std::string path = allowedPath(args["path"].asString());
        LLLocalGLTFMaterialMgr* local = LLLocalGLTFMaterialMgr::getInstance();
        if (local->findWorldID(path).isNull())
        {
            local->addUnit(path);
        }
        const LLUUID world = local->findWorldID(path);
        if (world.isNull())
        {
            fail("Firestorm can't read a material from this file.");
        }
        return preview_locally(args, [&world](LLViewerObject* object, S32 te) { object->setRenderMaterialID(te, world, false, true); });
    };
}
