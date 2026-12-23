/**
 * @file fsmcpserver.h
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

#ifndef FS_MCPSERVER_H
#define FS_MCPSERVER_H

#include "lleventapi.h"

#include <deque>
#include <string>

class LLLeap;

// The MCP server is a separate program, started as a LEAP plugin. It sends every
// tool call to "authorize" here first, so the permissions and the confirmation
// dialog stay in the viewer, out of reach of agents.
class FSMCPServer : public LLEventAPI
{
    LOG_CLASS(FSMCPServer);

public:
    FSMCPServer();

    // Starts the server if it is enabled, and follows changes to its settings.
    static void init();
    static void cleanup();
    static FSMCPServer* get();

    bool isRunning() const;
    const std::string& getStatusText() const { return mStatusText; }
    const std::deque<std::string>& getRecentActions() const { return mRecentActions; }
    std::string getURL() const;

    // Adds this server to an AI app: claude, chatgpt or gemini. The server program does it, so it must be running.
    bool canInstall() const { return mInstallRequest.isDefined() && isRunning(); }
    void install(const std::string& app);
    // What came of the last install.
    const std::string& getInstallText() const { return mInstallText; }
    void clearInstallText() { mInstallText.clear(); }

    // Replaces the access token. Agents need the new one to connect again.
    static void regenerateToken();

private:
    void restart();
    void stop();

    void getConfig(const LLSD& request);
    void serverStatus(const LLSD& request);
    void authorize(const LLSD& request);
    void getPermissions(const LLSD& request);
    void call(const LLSD& request);
    void getStatus(const LLSD& request);
    void takeScreenshot(const LLSD& request);
    void nextInstall(const LLSD& request);
    void installDone(const LLSD& request);

    void onConfirm(const LLSD& request, const LLSD& notification, const LLSD& response);
    void finish(const LLSD& request, bool allowed, const std::string& reason);

    LLLeap* mLeap = nullptr; // deletes itself when the server exits; check with isRunning()
    std::string mStatusText;
    LLSD mInstallRequest; // the server's open "nextInstall" request, answered when the user presses Install
    std::string mInstallText;
    std::deque<std::string> mRecentActions;
};

#endif // FS_MCPSERVER_H
