/**
 * @file fsmcpserver.cpp
 * @brief Runs the MCP server that lets AI agents use the viewer, and decides what they may do.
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

#include "fsmcpserver.h"

#include "fsmcptools.h"
#include "llagent.h"
#include "llagentui.h"
#include "lldate.h"
#include "lldir.h"
#include "llcoros.h"
#include "llerrorcontrol.h"
#include "llimview.h"
#include "llleap.h"
#include "llnotificationsutil.h"
#include "llsdutil.h"
#include "llsdutil_math.h"
#include "llstartup.h"
#include "lltrace.h"
#include "lltracerecording.h"
#include "llviewercontrol.h"
#include "llviewernetwork.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llviewerstats.h"
#include "llviewerwindow.h"

#include <map>
#include <memory>

namespace
{
    constexpr size_t MAX_RECENT_ACTIONS = 50;
    constexpr S32 MAX_SUMMARY_BYTES = 1500;

    std::unique_ptr<FSMCPServer> sServer;

    // Category sent by the server -> the setting holding its permission.
    const std::map<std::string, std::string> CATEGORY_SETTINGS = {
        { "session",     "FSMCPAccessSession" },
        { "scripts",     "FSMCPAccessScripts" },
        { "contents",    "FSMCPAccessContents" },
        { "inventory",   "FSMCPAccessInventory" },
        { "objects",     "FSMCPAccessObjects" },
        { "building",    "FSMCPAccessBuilding" },
        { "materials",   "FSMCPAccessMaterials" },
        { "uploads",     "FSMCPAccessUploads" },
        { "social",      "FSMCPAccessSocial" },
        { "avatar",      "FSMCPAccessAvatar" },
        { "money",       "FSMCPAccessMoney" },
        { "lookup",      "FSMCPAccessLookup" },
        { "environment", "FSMCPAccessEnvironment" },
        { "transfer",    "FSMCPAccessTransfer" },
        { "display",     "FSMCPAccessDisplay" },
    };
}

FSMCPServer::FSMCPServer()
:   LLEventAPI("FSMCP", "Firestorm MCP server: permissions and viewer features for AI agents")
{
    const LLSD need_reply = llsd::map("reply", LLSD());
    add("getConfig", "Reply with the [\"port\"], [\"token\"] and [\"log_path\"] the MCP server should use",
        &FSMCPServer::getConfig, need_reply);
    add("serverStatus", "Report whether the MCP server is [\"running\"], with a [\"message\"]",
        &FSMCPServer::serverStatus, llsd::map("running", LLSD()));
    add("authorize", "Ask whether [\"tool\"] in [\"category\"] may run with [\"access\"] read, change or always.\n"
        "[\"price\"] is the most L$ it can cost, for tools that refuse to cost more.\n"
        "Replies with [\"allowed\"] and [\"reason\"], after asking the user when needed",
        &FSMCPServer::authorize, llsd::map("tool", LLSD(), "category", LLSD(), "access", LLSD(), "reply", LLSD()));
    add("getPermissions", "Reply with the permission of every category: off, read, ask or allow",
        &FSMCPServer::getPermissions, need_reply);
    add("call", "Run [\"tool\"] with [\"args\"], after \"authorize\" allowed it.\n"
        "Replies with its result, or with [\"error\"]",
        &FSMCPServer::call, llsd::map("tool", LLSD(), "reply", LLSD()));
    add("getStatus", "Reply with login state, grid, region, parcel, position and FPS",
        &FSMCPServer::getStatus, need_reply);
    add("takeScreenshot", "Save a PNG of the window to [\"filename\"], with the interface if [\"show_ui\"]",
        &FSMCPServer::takeScreenshot, llsd::map("filename", LLSD(), "reply", LLSD()));
    add("nextInstall", "Reply with the [\"app\"] to install this server in, once the user asks for it",
        &FSMCPServer::nextInstall, need_reply);
    add("installDone", "Show the user the [\"message\"] about an install",
        &FSMCPServer::installDone, llsd::map("message", LLSD(), "reply", LLSD()));
}

// static
void FSMCPServer::init()
{
    if (sServer)
    {
        return;
    }
    sServer = std::make_unique<FSMCPServer>();

    for (const char* name : { "FSMCPEnabled", "FSMCPPort", "FSMCPToken" })
    {
        gSavedSettings.getControl(name)->getSignal()->connect(
            [](LLControlVariable*, const LLSD&, const LLSD&)
            {
                if (sServer)
                {
                    sServer->restart();
                }
            });
    }
    LLIMModel::getInstance()->addNewMsgCallback([](const LLSD& message) { FSMCPTools::onInstantMessage(message); });
    sServer->restart();
}

// static
void FSMCPServer::cleanup()
{
    if (sServer)
    {
        sServer->stop();
        sServer.reset();
    }
}

// static
FSMCPServer* FSMCPServer::get()
{
    return sServer.get();
}

// static
void FSMCPServer::regenerateToken()
{
    // Two random UUIDs give 244 random bits.
    gSavedSettings.setString("FSMCPToken", LLUUID::generateNewID().asString() + LLUUID::generateNewID().asString());
}

bool FSMCPServer::isRunning() const
{
    if (mLeap)
    {
        for (auto& leap : LLLeap::instance_snapshot())
        {
            if (&leap == mLeap)
            {
                return true;
            }
        }
    }
    return false;
}

std::string FSMCPServer::getURL() const
{
    return llformat("http://127.0.0.1:%d/mcp", gSavedSettings.getS32("FSMCPPort"));
}

void FSMCPServer::stop()
{
    if (isRunning())
    {
        delete mLeap; // also ends the server process
    }
    mLeap = nullptr;
    mInstallRequest = LLSD();
    mInstallText.clear();
    FSMCPTools::watchPeople(false);
    mStatusText = "Off";
}

void FSMCPServer::restart()
{
    stop();
    if (!gSavedSettings.getBOOL("FSMCPEnabled"))
    {
        return;
    }
    if (gSavedSettings.getString("FSMCPToken").empty())
    {
        regenerateToken(); // its change signal calls restart() again
        return;
    }

    std::string program = gSavedSettings.getString("FSMCPServerPath");
    if (program.empty())
    {
#if LL_WINDOWS
        program = gDirUtilp->add(gDirUtilp->getAppRODataDir(), "mcp", "FirestormMcp.exe");
#elif LL_DARWIN && defined(__aarch64__)
        program = gDirUtilp->add(gDirUtilp->getAppRODataDir(), "mcp", "arm64", "FirestormMcp");
#elif LL_DARWIN
        program = gDirUtilp->add(gDirUtilp->getAppRODataDir(), "mcp", "x86_64", "FirestormMcp");
#else
        program = gDirUtilp->add(gDirUtilp->getAppRODataDir(), "mcp", "FirestormMcp");
#endif
    }
    if (!gDirUtilp->fileExists(program))
    {
        mStatusText = "The MCP server program was not found: " + program;
        LL_WARNS("MCP") << mStatusText << LL_ENDL;
        return;
    }

    mStatusText = "Starting...";
    mLeap = LLLeap::create("Firestorm MCP", std::vector<std::string>{ program }, false);
    if (!mLeap)
    {
        mStatusText = "The MCP server could not be started. See the Firestorm log.";
        return;
    }
    FSMCPTools::watchPeople(true);
}

void FSMCPServer::getConfig(const LLSD& request)
{
    Response response(LLSD(), request);
    response["port"] = gSavedSettings.getS32("FSMCPPort");
    response["token"] = gSavedSettings.getString("FSMCPToken");
    response["log_path"] = LLError::logFileName();
}

void FSMCPServer::serverStatus(const LLSD& request)
{
    Response response(LLSD(), request);
    const std::string message = request["message"].asString();
    mStatusText = request["running"].asBoolean() ? "Running at " + message : "Could not start: " + message;
    LL_INFOS("MCP") << mStatusText << LL_ENDL;
}

void FSMCPServer::authorize(const LLSD& request)
{
    const std::string category = request["category"].asString();
    const std::string access = request["access"].asString();

    const auto found = CATEGORY_SETTINGS.find(category);
    if (found == CATEGORY_SETTINGS.end() || (access != "read" && access != "change" && access != "always"))
    {
        return finish(request, false, "This tool has no valid permission category.");
    }
    if (category != "session" && LLStartUp::getStartupState() != STATE_STARTED)
    {
        return finish(request, false, "You are not logged in to Second Life.");
    }

    const std::string permission = gSavedSettings.getString(found->second);
    if (permission != "read" && permission != "ask" && permission != "allow")
    {
        return finish(request, false, "The " + category + " category is off in Preferences > MCP.");
    }
    if (access == "read")
    {
        return finish(request, true, "");
    }
    if (permission == "read")
    {
        return finish(request, false, "The " + category + " category is read only in Preferences > MCP.");
    }
    // The user chose an amount that is not worth a question. The daily limit still applies.
    const S32 ask_above = gSavedSettings.getS32("FSMCPAskAbove");
    if (ask_above > 0 && request.has("price") && request["price"].asInteger() >= 0 && request["price"].asInteger() <= ask_above)
    {
        return finish(request, true, "");
    }
    if (access == "change" && permission == "allow")
    {
        return finish(request, true, "");
    }

    std::string details = request["summary"].asString();
    if (details.size() > MAX_SUMMARY_BYTES)
    {
        const size_t full_size = details.size();
        details = utf8str_truncate(details, MAX_SUMMARY_BYTES);
        details += llformat("\n[%d more bytes not shown]", (S32)(full_size - details.size()));
    }
    LLNotificationsUtil::add("FSMCPConfirmAction",
        LLSD().with("TOOL", request["tool"]).with("CATEGORY", category).with("DETAILS", details),
        LLSD(),
        [request](const LLSD& notification, const LLSD& response)
        {
            if (sServer)
            {
                sServer->onConfirm(request, notification, response);
            }
        });
}

void FSMCPServer::onConfirm(const LLSD& request, const LLSD& notification, const LLSD& response)
{
    const bool allowed = LLNotificationsUtil::getSelectedOption(notification, response) == 0;
    finish(request, allowed, allowed ? "" : "You declined it.");
}

void FSMCPServer::finish(const LLSD& request, bool allowed, const std::string& reason)
{
    const std::string tool = request["tool"].asString();
    // Arguments may hold private text, so only the tool name is logged.
    LL_INFOS("MCP") << tool << (allowed ? " allowed" : " refused: " + reason) << LL_ENDL;
    mRecentActions.push_front(LLDate::now().toLocalDateString("%H:%M:%S") + "  " + tool
        + (request.has("price") ? llformat("  (up to L$%d)", request["price"].asInteger()) : "") + (allowed ? "" : "  (refused)"));
    if (mRecentActions.size() > MAX_RECENT_ACTIONS)
    {
        mRecentActions.pop_back();
    }
    sendReply(llsd::map("allowed", allowed, "reason", reason), request);
}

void FSMCPServer::getPermissions(const LLSD& request)
{
    Response response(LLSD(), request);
    for (const auto& [category, setting] : CATEGORY_SETTINGS)
    {
        response[category] = gSavedSettings.getString(setting);
    }
}

void FSMCPServer::call(const LLSD& request)
{
    // Tools wait for Second Life, so each one gets its own coroutine.
    LLCoros::instance().launch("FSMCPServer::call", [request]()
    {
        const LLSD result = FSMCPTools::run(request["tool"].asString(), request["args"]);
        if (sServer)
        {
            sendReply(result, request);
        }
    });
}

void FSMCPServer::getStatus(const LLSD& request)
{
    Response response(LLSD(), request);
    const bool logged_in = LLStartUp::getStartupState() == STATE_STARTED;
    response["logged_in"] = logged_in;
    response["fps"] = LLTrace::get_frame_recording().getPeriodMedianPerSec(LLStatViewer::FPS, 50);
    response["world_rendering"] = !gSavedSettings.getBOOL("FSDisableWorldRendering");
    if (logged_in)
    {
        std::string name;
        LLAgentUI::buildFullname(name);
        response["name"] = name;
        response["agent_id"] = gAgentID;
        response["grid"] = LLGridManager::getInstance()->getGridLabel();
        response["parcel"] = LLViewerParcelMgr::getInstance()->getAgentParcelName();
        response["position"] = ll_sd_from_vector3(gAgent.getPositionAgent());
        if (LLViewerRegion* region = gAgent.getRegion())
        {
            response["region"] = region->getName();
        }
    }
}

void FSMCPServer::takeScreenshot(const LLSD& request)
{
    Response response(LLSD(), request);
    const bool show_ui = request["show_ui"].asBoolean();
    response["ok"] = gViewerWindow->saveSnapshot(request["filename"].asString(),
        gViewerWindow->getWindowWidthRaw(), gViewerWindow->getWindowHeightRaw(),
        show_ui, show_ui, false, show_ui,
        LLSnapshotModel::SNAPSHOT_TYPE_COLOR, LLSnapshotModel::SNAPSHOT_FORMAT_PNG);
}

void FSMCPServer::nextInstall(const LLSD& request)
{
    mInstallRequest = request;
}

void FSMCPServer::installDone(const LLSD& request)
{
    Response response(LLSD(), request);
    mInstallText = request["message"].asString();
}

void FSMCPServer::install(const std::string& app)
{
    if (canInstall())
    {
        const LLSD request = mInstallRequest;
        mInstallRequest = LLSD();
        mInstallText = "Installing...";
        sendReply(llsd::map("app", app), request);
    }
}
