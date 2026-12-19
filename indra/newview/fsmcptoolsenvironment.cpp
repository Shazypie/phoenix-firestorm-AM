/**
 * @file fsmcptoolsenvironment.cpp
 * @brief MCP tools for lighting and environment settings (EEP).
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
#include "lldir.h"
#include "llenvironment.h"
#include "llfloaterperms.h"
#include "llparcel.h"
#include "llsdserialize.h"
#include "llsdutil.h"
#include "llsettingsvo.h"
#include "lluri.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llvirtualtrackball.h"
#include "rlvactions.h"

#include <sstream>

using namespace FSMCPTools;

namespace
{
    constexpr size_t MAX_EEP_BYTES = 4 * 1024 * 1024;
    constexpr F32 EEP_TIMEOUT = 45.f;
    // The same scales as the Personal Lighting window, so colours mean the same in both.
    constexpr F32 SCALE_LIGHT = 3.f;
    constexpr F32 SCALE_BLUE = 2.f;
    constexpr F32 SCALE_GLOW_SIZE = 20.f;
    constexpr F32 SCALE_GLOW_FOCUS = -5.f;
    const char* HAZE = "legacy_haze";

    LLEnvironment& environment()
    {
        return LLEnvironment::instance();
    }

    void require_environment()
    {
        if (!RlvActions::canChangeEnvironment())
        {
            fail("RLV restrictions stop you from changing your environment.");
        }
    }

    // ---- Values ----

    LLSettingsBase::validation_list_t validations(const std::string& type)
    {
        return type == "sky" ? LLSettingsSky::validationList() : type == "water" ? LLSettingsWater::validationList() : LLSettingsDay::validationList();
    }

    // Takes the type that is stored now: JSON has no difference between 1 and 1.0, or between text and a UUID.
    LLSD converted(const std::string& name, const LLSD& now, const LLSD& value)
    {
        switch (now.type())
        {
            case LLSD::TypeReal:
                if (!value.isReal() && !value.isInteger())
                {
                    fail(name + " must be a number.");
                }
                return value.asReal();
            case LLSD::TypeInteger:
                return value.asInteger();
            case LLSD::TypeBoolean:
                return value.asBoolean();
            case LLSD::TypeUUID:
                if (!value.isUUID() && !LLUUID::validate(value.asString()))
                {
                    fail(name + " must be a UUID.");
                }
                return value.asUUID();
            case LLSD::TypeArray:
            {
                if (!value.isArray() || value.size() != now.size())
                {
                    fail(llformat("%s must be a list of %d values.", name.c_str(), (S32)now.size()));
                }
                LLSD list = LLSD::emptyArray();
                for (LLSD::Integer i = 0; i < (LLSD::Integer)now.size(); ++i)
                {
                    list.append(converted(name, now[i], value[i]));
                }
                return list;
            }
            default:
                return value;
        }
    }

    LLSD merged(const LLSD& settings, const LLSD& values)
    {
        LLSD result = llsd_clone(settings);
        const std::string type = result["type"].asString();
        for (const auto& [name, value] : llsd::inMap(values))
        {
            if (name == "type" || name == "asset_id" || name == "flags" || name == "hash" || name == "id")
            {
                fail(name + " can't be changed.");
            }
            if (type == "daycycle")
            {
                if (name != "name" && name != "tracks" && name != "frames")
                {
                    fail("A day cycle has name, tracks and frames.");
                }
                result[name] = value;
            }
            else if (name == HAZE)
            {
                for (const auto& [haze, amount] : llsd::inMap(value))
                {
                    if (!result[HAZE].has(haze))
                    {
                        fail("There is no setting named " + haze + ".");
                    }
                    result[HAZE][haze] = converted(haze, result[HAZE][haze], amount);
                }
            }
            else if (result.has(name))
            {
                result[name] = converted(name, result[name], value);
            }
            else if (result[HAZE].has(name))
            {
                result[HAZE][name] = converted(name, result[HAZE][name], value);
            }
            else
            {
                // Optional settings that this file doesn't have yet.
                bool known = name == "name";
                for (const auto& rule : validations(type))
                {
                    known = known || rule.getName() == name;
                }
                if (!known)
                {
                    fail("There is no setting named " + name + ".");
                }
                result[name] = value.isInteger() ? LLSD(value.asReal()) : value;
            }
        }
        return result;
    }

    // Firestorm corrects bad values silently, so say what it changed.
    LLSD check(LLSD settings, LLSD& corrected)
    {
        const std::string type = settings["type"].asString();
        if (type != "sky" && type != "water" && type != "daycycle")
        {
            return llsd::map("valid", false, "errors", llsd::array("This is not an EEP sky, water or day cycle."));
        }
        const LLSD before = llsd_clone(settings);
        LLSettingsBase::validation_list_t rules = validations(type);
        const LLSD outcome = LLSettingsBase::settingValidation(settings, rules);
        corrected = settings;
        LLSD changed = LLSD::emptyArray();
        for (const auto& [name, value] : llsd::inMap(settings))
        {
            if (!before.has(name))
            {
                changed.append(name + " was missing and gets its default value.");
            }
            else if (!llsd_equals(before[name], value, 12))
            {
                changed.append(name + " was out of range and gets corrected.");
            }
        }
        return llsd::map("valid", outcome["success"], "errors", outcome["errors"], "ignored", outcome["warnings"], "corrected", changed);
    }

    LLSettingsBase::ptr_t build(const LLSD& settings, const std::string& name = "")
    {
        LLSD good;
        const LLSD result = check(settings, good);
        if (!result["valid"].asBoolean())
        {
            std::string reasons;
            for (const LLSD& error : llsd::inArray(result["errors"]))
            {
                reasons += " " + error.asString();
            }
            fail("These settings are not valid." + reasons);
        }
        if (!name.empty())
        {
            good["name"] = name;
        }
        LLSettingsBase::ptr_t built = LLSettingsVOBase::createFromLLSD(good);
        if (!built)
        {
            fail("Firestorm could not read these settings.");
        }
        return built;
    }

    LLSD defaults(const std::string& kind, const std::string& name)
    {
        LLSD settings = kind == "sky" ? LLSettingsVOSky::buildDefaultSky()->getSettings()
                      : kind == "water" ? LLSettingsVOWater::buildDefaultWater()->getSettings()
                      : LLSettingsVODay::buildDefaultDayCycle()->getSettings();
        settings = llsd_clone(settings);
        settings["name"] = name;
        return settings;
    }

    // ---- Files ----

    LLSD read_xml(const std::string& given)
    {
        std::istringstream in(readFile(given, MAX_EEP_BYTES));
        LLSD settings;
        if (!LLSDSerialize::deserialize(settings, in, (S32)MAX_EEP_BYTES) || !settings.isMap())
        {
            fail("This file is not an EEP file.");
        }
        return settings;
    }

    std::string xml_path(const LLSD& path)
    {
        const std::string allowed = allowedPath(path.asString());
        if (gDirUtilp->getExtension(allowed) != "xml")
        {
            fail("The file name must end in .xml.");
        }
        return allowed;
    }

    LLSD write_xml(const std::string& path, const LLSettingsBase::ptr_t& settings)
    {
        std::ostringstream out;
        LLSDSerialize::toPrettyXML(settings->getSettings(), out);
        writeFile(path, out.str());
        return llsd::map("path", path, "values", settings->getSettings());
    }

    // ---- Inventory ----

    struct Loaded
    {
        LLPointer<LLViewerInventoryItem> item;
        LLSettingsBase::ptr_t settings;
    };

    Loaded load_item(const LLUUID& item_id)
    {
        LLPointer<LLViewerInventoryItem> item = inventoryItem(item_id);
        if (item->getType() != LLAssetType::AT_SETTINGS)
        {
            fail(item->getName() + " is not an environment item.");
        }
        auto loaded = std::make_shared<LLSettingsBase::ptr_t>();
        AnswerPtr answer = std::make_shared<Answer>();
        LLSettingsVOBase::getSettingsAsset(item->getAssetUUID(), [answer, loaded](LLUUID, LLSettingsBase::ptr_t settings, S32, LLExtStat)
        {
            *loaded = settings;
            answer->set(true);
        });
        waitFor(answer, EEP_TIMEOUT, "Loading " + item->getName());
        if (!*loaded)
        {
            fail(item->getName() + " could not be loaded.");
        }
        // Copies of these settings keep the limits of the item they came from.
        LLSettingsBase::ptr_t settings = (*loaded)->buildDerivedClone();
        const LLPermissions& perm = item->getPermissions();
        if (!perm.allowModifyBy(gAgentID))
        {
            settings->setFlag(LLSettingsBase::FLAG_NOMOD);
        }
        if (!perm.allowOperationBy(PERM_TRANSFER, gAgentID))
        {
            settings->setFlag(LLSettingsBase::FLAG_NOTRANS);
        }
        return { item, settings };
    }

    void require_copy(const Loaded& loaded)
    {
        if (!loaded.item->getPermissions().allowCopyBy(gAgentID))
        {
            fail(loaded.item->getName() + " is no-copy.");
        }
    }

    LLSD save_item(const LLSettingsBase::ptr_t& settings, const LLSD& args, const std::string& name)
    {
        if (!environment().isInventoryEnabled())
        {
            fail("This region can't save environment items.");
        }
        const LLUUID folder = inventoryFolder(args, "folder_id", LLAssetType::AT_SETTINGS);
        AnswerPtr answer = std::make_shared<Answer>();
        LLSettingsVOBase::createInventoryItem(settings, LLFloaterPerms::getNextOwnerPerms("Settings"), folder, name,
            [answer](LLUUID, LLUUID item_id, LLUUID, LLSD) { answer->set(item_id); });
        return itemToSD(inventoryItem(waitFor(answer, EEP_TIMEOUT, "Saving " + name).asUUID()));
    }

    // ---- Only for you ----

    // The sky and water you see, as your own copy that can be changed.
    std::pair<LLSettingsSky::ptr_t, LLSettingsWater::ptr_t> my_lighting()
    {
        require_environment();
        LLSettingsSky::ptr_t sky = environment().getCurrentSky();
        LLSettingsWater::ptr_t water = environment().getCurrentWater();
        if (!sky || !water)
        {
            fail("The environment has not loaded yet.");
        }
        return { sky->buildClone(), water->buildClone() };
    }

    void show(const LLSettingsSky::ptr_t& sky, const LLSettingsWater::ptr_t& water)
    {
        sky->update();
        water->update();
        environment().setEnvironment(LLEnvironment::ENV_LOCAL, sky, water);
        environment().setSelectedEnvironment(LLEnvironment::ENV_LOCAL, LLEnvironment::TRANSITION_INSTANT);
    }

    LLSD shared()
    {
        require_environment();
        environment().setSharedEnvironment();
        return LLSD();
    }

    LLQuaternion direction(F32 azimuth, F32 elevation)
    {
        elevation = is_approx_zero(elevation) ? F_APPROXIMATELY_ZERO : elevation * DEG_TO_RAD;
        LLQuaternion result, turn;
        result.setAngleAxis(-elevation, 0, 1, 0);
        turn.setAngleAxis(F_TWO_PI - azimuth * DEG_TO_RAD, 0, 0, 1);
        result *= turn;
        return result;
    }

    LLSD angles(const LLQuaternion& rotation)
    {
        F32 azimuth, elevation;
        LLVirtualTrackball::getAzimuthAndElevationDeg(rotation, azimuth, elevation);
        return llsd::map("azimuth", azimuth, "elevation", elevation);
    }

    LLColor3 scaled(const LLSD& color, F32 scale)
    {
        return LLColor3(colorFrom(color, 1.f)) * scale;
    }

    LLSD set_time_of_day(const LLSD& args)
    {
        if (args.has("time") == args.has("hour"))
        {
            fail("Give time or hour, one of them.");
        }
        auto [sky, water] = my_lighting();
        F64 position;
        if (args.has("hour"))
        {
            if (args["hour"].asReal() < 0.0 || args["hour"].asReal() > 24.0)
            {
                fail("hour must be from 0 to 24.");
            }
            position = args["hour"].asReal() / 24.0;
        }
        else
        {
            const std::string time = args["time"].asString();
            position = time == "sunrise" ? 0.25 : time == "midday" ? 0.5 : time == "sunset" ? 0.75 : 0.0;
        }
        position = position >= 1.0 ? 0.0 : position;
        LLSettingsDay::ptr_t day = environment().getEnvironmentDay(LLEnvironment::ENV_PARCEL);
        if (!day)
        {
            day = environment().getEnvironmentDay(LLEnvironment::ENV_REGION);
        }
        if (args.has("hour") && day && day->getCycleTrackConst(LLSettingsDay::TRACK_GROUND_LEVEL).size() > 1)
        {
            auto blender = std::make_shared<LLTrackBlenderLoopingManual>(sky, day, (S32)LLSettingsDay::TRACK_GROUND_LEVEL);
            blender->setPosition(LLSettingsBase::TrackPosition((F32)position));
        }
        else
        {
            sky = LLSettingsVOSky::buildSky(LLSettingsSky::defaults(LLSettingsBase::TrackPosition((F32)position)));
        }
        show(sky, water);
        return llsd::map("sun", angles(sky->getSunRotation()));
    }

    LLSD set_sun_and_moon(const LLSD& args)
    {
        auto [sky, water] = my_lighting();
        auto turned = [&args](const std::string& body, const LLQuaternion& now)
        {
            const LLSD old = angles(now);
            const F32 azimuth = (F32)(args.has(body + "_azimuth") ? args[body + "_azimuth"] : old["azimuth"]).asReal();
            const F32 elevation = (F32)(args.has(body + "_elevation") ? args[body + "_elevation"] : old["elevation"]).asReal();
            return direction(azimuth, llclamp(elevation, -90.f, 90.f));
        };
        if (args.has("sun_azimuth") || args.has("sun_elevation"))   { sky->setSunRotation(turned("sun", sky->getSunRotation())); }
        if (args.has("moon_azimuth") || args.has("moon_elevation")) { sky->setMoonRotation(turned("moon", sky->getMoonRotation())); }
        if (args.has("sun_scale"))       { sky->setSunScale((F32)args["sun_scale"].asReal()); }
        if (args.has("sun_color"))       { sky->setSunlightColor(scaled(args["sun_color"], SCALE_LIGHT)); }
        if (args.has("moon_scale"))      { sky->setMoonScale((F32)args["moon_scale"].asReal()); }
        if (args.has("moon_brightness")) { sky->setMoonBrightness((F32)args["moon_brightness"].asReal()); }
        LLColor3 glow = sky->getGlow();
        if (args.has("glow_size"))       { glow.mV[0] = (2.f - (F32)args["glow_size"].asReal()) * SCALE_GLOW_SIZE; }
        if (args.has("glow_focus"))      { glow.mV[2] = (F32)args["glow_focus"].asReal() * SCALE_GLOW_FOCUS; }
        sky->setGlow(glow);
        show(sky, water);
        return llsd::map("sun", angles(sky->getSunRotation()), "moon", angles(sky->getMoonRotation()));
    }

    LLSD set_sky(const LLSD& args)
    {
        auto [sky, water] = my_lighting();
        auto number = [&args](const char* key, const std::function<void(F32)>& set)
        {
            if (args.has(key))
            {
                set((F32)args[key].asReal());
            }
        };
        if (args.has("ambient"))      { sky->setAmbientColor(scaled(args["ambient"], SCALE_LIGHT)); }
        if (args.has("blue_density")) { sky->setBlueDensity(scaled(args["blue_density"], SCALE_BLUE)); }
        if (args.has("blue_horizon")) { sky->setBlueHorizon(scaled(args["blue_horizon"], SCALE_BLUE)); }
        if (args.has("cloud_color"))  { sky->setCloudColor(scaled(args["cloud_color"], 1.f)); }
        number("haze_density", [&](F32 v) { sky->setHazeDensity(v); });
        number("haze_horizon", [&](F32 v) { sky->setHazeHorizon(v); });
        number("cloud_coverage", [&](F32 v) { sky->setCloudShadow(v); });
        number("cloud_scale", [&](F32 v) { sky->setCloudScale(v); });
        number("gamma", [&](F32 v) { sky->setGamma(v); });
        number("star_brightness", [&](F32 v) { sky->setStarBrightness(v); });
        number("reflection_probe_ambiance", [&](F32 v) { sky->setReflectionProbeAmbiance(v); });
        number("max_altitude", [&](F32 v) { sky->setMaxY(v); });
        LLSD good;
        const LLSD result = check(sky->getSettings(), good);
        show(std::static_pointer_cast<LLSettingsSky>(build(good)), water);
        return llsd::map("corrected", result["corrected"]);
    }

    LLSD set_water(const LLSD& args)
    {
        auto [sky, water] = my_lighting();
        auto number = [&args](const char* key, const std::function<void(F32)>& set)
        {
            if (args.has(key))
            {
                set((F32)args[key].asReal());
            }
        };
        if (args.has("fog_color"))  { water->setWaterFogColor(scaled(args["fog_color"], 1.f)); }
        if (args.has("wave_scale")) { water->setNormalScale(vec3(args["wave_scale"])); }
        number("fog_density", [&](F32 v) { water->setWaterFogDensity(v); });
        number("underwater_fog", [&](F32 v) { water->setFogMod(v); });
        number("fresnel_scale", [&](F32 v) { water->setFresnelScale(v); });
        number("fresnel_offset", [&](F32 v) { water->setFresnelOffset(v); });
        number("refraction_above", [&](F32 v) { water->setScaleAbove(v); });
        number("refraction_below", [&](F32 v) { water->setScaleBelow(v); });
        number("blur", [&](F32 v) { water->setBlurMultiplier(v); });
        LLSD good;
        const LLSD result = check(water->getSettings(), good);
        show(sky, std::static_pointer_cast<LLSettingsWater>(build(good)));
        return llsd::map("corrected", result["corrected"]);
    }

    LLSD get_current_environment(const LLSD&)
    {
        static const std::map<LLEnvironment::EnvSelection_t, std::string> names = { { LLEnvironment::ENV_LOCAL, "only you" },
            { LLEnvironment::ENV_EDIT, "an open editor" }, { LLEnvironment::ENV_PUSH, "an experience" }, { LLEnvironment::ENV_PARCEL, "parcel" },
            { LLEnvironment::ENV_REGION, "region" } };
        LLSettingsSky::ptr_t sky = environment().getCurrentSky();
        LLSettingsWater::ptr_t water = environment().getCurrentWater();
        if (!sky || !water)
        {
            fail("The environment has not loaded yet.");
        }
        const auto name = names.find(environment().getSelectedEnvironment());
        const LLColor3 glow = sky->getGlow();
        auto color = [](const LLColor3& value, F32 scale) { return llsd::array(value.mV[0] / scale, value.mV[1] / scale, value.mV[2] / scale); };
        return llsd::map("from", name == names.end() ? std::string("default") : name->second,
            "sun", angles(sky->getSunRotation()), "moon", angles(sky->getMoonRotation()),
            "adjust", llsd::map("sun_color", color(sky->getSunlightColor(), SCALE_LIGHT), "ambient", color(sky->getAmbientColor(), SCALE_LIGHT),
                "blue_density", color(sky->getBlueDensity(), SCALE_BLUE), "blue_horizon", color(sky->getBlueHorizon(), SCALE_BLUE),
                "glow_size", 2.f - glow.mV[0] / SCALE_GLOW_SIZE, "glow_focus", glow.mV[2] / SCALE_GLOW_FOCUS,
                "haze_density", sky->getHazeDensity(), "haze_horizon", sky->getHazeHorizon(), "cloud_coverage", sky->getCloudShadow()),
            "sky", sky->getSettings(), "water", water->getSettings());
    }

    LLSD save_lighting_as_eep(const LLSD& args)
    {
        const bool sky = args["kind"].asString() == "sky";
        LLSettingsBase::ptr_t now = sky ? std::static_pointer_cast<LLSettingsBase>(environment().getCurrentSky())
                                        : std::static_pointer_cast<LLSettingsBase>(environment().getCurrentWater());
        if (!now)
        {
            fail("The environment has not loaded yet.");
        }
        // A creator's no-modify or no-save mark also covers what you see of it.
        if (now->getFlag(LLSettingsBase::FLAG_NOSAVE) || now->getFlag(LLSettingsBase::FLAG_NOMOD) || now->getFlag(LLSettingsBase::FLAG_NOCOPY))
        {
            fail("Its creator does not allow saving this environment.");
        }
        LLSettingsBase::ptr_t copy = now->buildDerivedClone();
        copy->setName(args["name"].asString());
        return save_item(copy, args, args["name"].asString());
    }

    // ---- Graphics ----

    std::map<std::string, LLSD> sGraphics; // how the settings were before set_graphics_for_photos

    LLSD restore_graphics()
    {
        for (const auto& [name, value] : sGraphics)
        {
            gSavedSettings.getControl(name)->setValue(value);
        }
        const S32 count = (S32)sGraphics.size();
        sGraphics.clear();
        return llsd::map("restored", count);
    }

    LLSD set_graphics_for_photos(const LLSD& args)
    {
        // Not saved to disk, so closing Firestorm also puts them back.
        auto change = [](const std::string& name, const LLSD& value)
        {
            LLControlVariable* control = gSavedSettings.getControl(name);
            if (!control)
            {
                fail("This Firestorm has no setting " + name + ".");
            }
            sGraphics.emplace(name, control->getValue());
            control->setValue(value, false);
        };
        if (args.has("shadows"))
        {
            const std::string shadows = args["shadows"].asString();
            change("RenderShadowDetail", shadows == "none" ? 0 : shadows == "sun" ? 1 : 2);
        }
        if (args.has("ambient_occlusion"))   { change("RenderDeferredSSAO", args["ambient_occlusion"].asBoolean()); }
        if (args.has("depth_of_field"))      { change("RenderDepthOfField", args["depth_of_field"].asBoolean()); }
        if (args.has("draw_distance"))       { change("RenderFarClip", llclamp(args["draw_distance"].asReal(), 32.0, 1024.0)); }
        if (args.has("lod"))                 { change("RenderVolumeLODFactor", llclamp(args["lod"].asReal(), 1.0, 8.0)); }
        if (args.has("max_texture_quality")) { change("TextureLoadFullRes", args["max_texture_quality"].asBoolean()); }
        LLSD now;
        for (const auto& [name, value] : sGraphics)
        {
            now[name] = gSavedSettings.getControl(name)->getValue();
        }
        return now;
    }

    // ---- EEP files and items ----

    LLSD create_eep(const LLSD& args)
    {
        const std::string name = args["name"].asString();
        return save_item(build(merged(defaults(args["kind"].asString(), name), args["values"]), name), args, name);
    }

    LLSD create_eep_xml(const LLSD& args)
    {
        const std::string path = xml_path(args["path"]);
        if (gDirUtilp->fileExists(path))
        {
            fail("This file exists already. edit_eep_xml changes it.");
        }
        const std::string name = args["name"].asString();
        return write_xml(path, build(merged(defaults(args["kind"].asString(), name), args["values"]), name));
    }

    LLSD edit_eep_xml(const LLSD& args)
    {
        const std::string path = xml_path(args.has("save_as") ? args["save_as"] : args["path"]);
        return write_xml(path, build(merged(read_xml(args["path"].asString()), args["values"])));
    }

    LLSD validate_eep_xml(const LLSD& args)
    {
        LLSD good;
        return check(read_xml(args["path"].asString()), good);
    }

    LLSD import_eep_xml(const LLSD& args)
    {
        const std::string path = args["path"].asString();
        const LLSD settings = read_xml(path);
        std::string name = args["name"].asString();
        if (name.empty())
        {
            name = gDirUtilp->getBaseFileName(path, true);
        }
        LLSettingsBase::ptr_t built = build(settings, name);
        return save_item(built, args, name);
    }

    LLSD export_eep_xml(const LLSD& args)
    {
        const std::string path = xml_path(args["path"]);
        const Loaded loaded = load_item(args["item_id"].asUUID());
        if (!fullPermission(loaded.item->getPermissions()))
        {
            fail("You need full permission on " + loaded.item->getName() + " to export it.");
        }
        return write_xml(path, loaded.settings);
    }

    LLSD convert_windlight_xml(const LLSD& args)
    {
        const std::string from = allowedPath(args["path"].asString());
        const std::string to = xml_path(args["save_as"]);
        LLSD messages;
        std::istringstream in(readFile(from, MAX_EEP_BYTES));
        LLSD old;
        if (LLSDSerialize::fromXML(old, in) == LLSDParser::PARSE_FAILURE || !old.isMap())
        {
            fail("This is not a Windlight file.");
        }
        const std::string name = LLURI::unescape(gDirUtilp->getBaseFileName(from, true));
        LLSettingsBase::ptr_t settings;
        if (args["kind"].asString() == "sky")
        {
            settings = LLSettingsVOSky::buildFromLegacyPreset(name, old, messages);
        }
        else
        {
            settings = LLSettingsVOWater::buildFromLegacyPreset(name, old, messages);
        }
        if (!settings)
        {
            fail("Firestorm could not convert this file.");
        }
        return write_xml(to, settings);
    }

    LLSD read_eep(const LLSD& args)
    {
        const Loaded loaded = load_item(args["item_id"].asUUID());
        return llsd::map("item", itemToSD(loaded.item), "values", loaded.settings->getSettings());
    }

    LLSD edit_eep(const LLSD& args)
    {
        const Loaded loaded = load_item(args["item_id"].asUUID());
        if (!loaded.item->getPermissions().allowModifyBy(gAgentID))
        {
            fail(loaded.item->getName() + " is no-modify.");
        }
        // Keep the old version, as for scripts and notecards.
        std::ostringstream old;
        LLSDSerialize::toPrettyXML(loaded.settings->getSettings(), old);
        const std::string backup = backUp(loaded.item, "xml", old.str());
        LLSettingsBase::ptr_t changed = build(merged(loaded.settings->getSettings(), args["values"]));
        const bool renamed = args["values"].has("name");
        AnswerPtr answer = std::make_shared<Answer>();
        LLSettingsVOBase::updateInventoryItem(changed, loaded.item->getUUID(), [answer](LLUUID, LLUUID, LLUUID, LLSD) { answer->set(true); }, renamed);
        waitFor(answer, EEP_TIMEOUT, "Saving " + loaded.item->getName());
        return llsd::map("backup", backup, "values", changed->getSettings());
    }

    LLSD build_day_cycle(const LLSD& args)
    {
        const std::string name = args["name"].asString();
        LLSettingsDay::ptr_t day = LLSettingsVODay::buildDefaultDayCycle()->buildClone();
        for (S32 track = 0; track < (S32)LLSettingsDay::TRACK_MAX; ++track)
        {
            day->clearCycleTrack(track);
        }
        if (args["frames"].size() > LLSettingsDay::FRAME_MAX)
        {
            fail(llformat("A day cycle can have %d frames.", (S32)LLSettingsDay::FRAME_MAX));
        }
        bool sky = false, water = false;
        std::map<LLUUID, LLSettingsBase::ptr_t> cache;
        for (const LLSD& frame : llsd::inArray(args["frames"]))
        {
            const F64 time = frame["time"].asReal();
            const LLUUID id = frame["item_id"].asUUID();
            if (!frame.has("time") || time < 0.0 || time > 1.0 || id.isNull())
            {
                fail("Each frame needs a time from 0 to 1 and an item_id.");
            }
            if (!cache.count(id))
            {
                const Loaded loaded = load_item(id);
                require_copy(loaded);
                cache[id] = loaded.settings;
            }
            const LLSettingsBase::ptr_t& settings = cache[id];
            const std::string type = settings->getSettingsType();
            const S32 track = frame.has("track") ? frame["track"].asInteger() : type == "water" ? 0 : 1;
            if (track < 0 || track >= (S32)LLSettingsDay::TRACK_MAX || type == "daycycle" || (type == "water") != (track == 0))
            {
                fail("Track 0 takes water items. Tracks 1 to 4 take sky items.");
            }
            for (const U32 flag : { LLSettingsBase::FLAG_NOTRANS, LLSettingsBase::FLAG_NOMOD })
            {
                if (settings->getFlag(flag))
                {
                    day->setFlag(flag);
                }
            }
            day->setSettingsAtKeyframe(settings->buildDerivedClone(), LLSettingsBase::TrackPosition((F32)time), track);
            sky = sky || track == 1;
            water = water || track == 0;
        }
        if (!sky)
        {
            fail("A day cycle needs at least one sky on track 1.");
        }
        if (!water)
        {
            day->setWaterAtKeyframe(LLSettingsVOWater::buildDefaultWater(), LLSettingsBase::TrackPosition(0.f));
        }
        day->setName(name);
        return save_item(day, args, name);
    }

    LLSD preview_eep(const LLSD& args)
    {
        require_environment();
        const Loaded loaded = load_item(args["item_id"].asUUID());
        environment().setEnvironment(LLEnvironment::ENV_LOCAL, loaded.item->getAssetUUID());
        environment().setSelectedEnvironment(LLEnvironment::ENV_LOCAL);
        return llsd::map("showing", loaded.item->getName(), "seen_by", "only you");
    }

    LLSD apply_to_land(const LLSD& args, bool whole_region)
    {
        LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
        if (whole_region ? !environment().canAgentUpdateRegionEnvironment() : !environment().canAgentUpdateParcelEnvironment(parcel))
        {
            fail(whole_region ? "You can't change this region's environment." : "You can't change this parcel's environment.");
        }
        const S32 parcel_id = parcel ? parcel->getLocalID() : -1;
        const LLUUID region_id = region()->getRegionID();
        S32 length = -1, offset = -1;
        if (args.has("day_length_hours"))
        {
            const F64 hours = args["day_length_hours"].asReal();
            if (hours < 4.0 || hours > 168.0)
            {
                fail("day_length_hours must be from 4 to 168.");
            }
            length = (S32)ll_round(hours * 3600.0);
        }
        if (args.has("day_offset_hours"))
        {
            const F64 hours = args["day_offset_hours"].asReal();
            if (hours < -12.0 || hours > 24.0)
            {
                fail("day_offset_hours must be from -12 to 24.");
            }
            offset = (S32)ll_round((hours <= 0.0 ? hours + 24.0 : hours) * 3600.0);
        }
        const Loaded loaded = load_item(args["item_id"].asUUID());
        require_copy(loaded);
        if (region()->getRegionID() != region_id || (!whole_region && LLViewerParcelMgr::getInstance()->getAgentParcel()->getLocalID() != parcel_id))
        {
            fail("You moved to other land. Nothing was changed.");
        }
        AnswerPtr answer = std::make_shared<Answer>();
        auto applied = [answer](S32, LLEnvironment::EnvironmentInfo::ptr_t) { answer->set(true); };
        const std::string name = loaded.item->getName();
        const U32 flags = loaded.settings->getFlags();
        if (whole_region)
        {
            environment().updateRegion(loaded.item->getAssetUUID(), name, LLEnvironment::NO_TRACK, length, offset, flags, {}, applied);
        }
        else
        {
            environment().updateParcel(parcel_id, loaded.item->getAssetUUID(), name, LLEnvironment::NO_TRACK, length, offset, flags, {}, applied);
        }
        waitFor(answer, EEP_TIMEOUT, "Changing the environment");
        if (RlvActions::canChangeEnvironment())
        {
            environment().setSharedEnvironment();
        }
        return llsd::map("applied", name, "to", whole_region ? "region" : "parcel");
    }
}

void FSMCPTools::registerEnvironmentTools(Registry& tools)
{
    tools["set_time_of_day"] = set_time_of_day;
    tools["set_sun_and_moon"] = set_sun_and_moon;
    tools["set_sky"] = set_sky;
    tools["set_water"] = set_water;
    tools["use_shared_environment"] = [](const LLSD&) { return shared(); };
    tools["reset_preview"] = [](const LLSD&) { return shared(); };
    tools["get_current_environment"] = get_current_environment;
    tools["save_lighting_as_eep"] = save_lighting_as_eep;
    tools["set_graphics_for_photos"] = set_graphics_for_photos;
    tools["restore_graphics"] = [](const LLSD&) { return restore_graphics(); };
    tools["create_eep_xml"] = create_eep_xml;
    tools["read_eep_xml"] = [](const LLSD& args) { return read_xml(args["path"].asString()); };
    tools["edit_eep_xml"] = edit_eep_xml;
    tools["validate_eep_xml"] = validate_eep_xml;
    tools["import_eep_xml"] = import_eep_xml;
    tools["export_eep_xml"] = export_eep_xml;
    tools["convert_windlight_xml"] = convert_windlight_xml;
    tools["create_eep"] = create_eep;
    tools["read_eep"] = read_eep;
    tools["edit_eep"] = edit_eep;
    tools["build_day_cycle"] = build_day_cycle;
    tools["preview_eep"] = preview_eep;
    tools["apply_eep_to_parcel"] = [](const LLSD& args) { return apply_to_land(args, false); };
    tools["apply_eep_to_region"] = [](const LLSD& args) { return apply_to_land(args, true); };
}
