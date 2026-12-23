/**
 * @file fspanelpreferencemcp.cpp
 * @brief The MCP tab in Preferences.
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

#include "fspanelpreferencemcp.h"

#include "fsmcpserver.h"
#include "llclipboard.h"
#include "llviewercontrol.h"

static LLPanelInjector<FSPanelPreferenceMCP> t_pref_mcp("panel_preference_mcp");

bool FSPanelPreferenceMCP::postBuild()
{
    getChild<LLUICtrl>("copy_token")->setCommitCallback(
        [this](LLUICtrl*, const LLSD&) { copyText(gSavedSettings.getString("FSMCPToken")); });
    getChild<LLUICtrl>("new_token")->setCommitCallback(
        [this](LLUICtrl*, const LLSD&) { FSMCPServer::regenerateToken(); refresh(); });
    getChild<LLUICtrl>("copy_claude")->setCommitCallback(
        [this](LLUICtrl*, const LLSD&) { copyText(fillIn("claude_command", true)); });
    getChild<LLUICtrl>("copy_codex")->setCommitCallback(
        [this](LLUICtrl*, const LLSD&) { copyText(fillIn("codex_config", true)); });
    LLUICtrl* install_app = getChild<LLUICtrl>("install_app");
    install_app->setValue("claude");
    install_app->setCommitCallback([this](LLUICtrl*, const LLSD&)
        {
            if (FSMCPServer::get())
            {
                FSMCPServer::get()->clearInstallText();
            }
            refresh();
        });
    getChild<LLUICtrl>("install")->setCommitCallback([this, install_app](LLUICtrl*, const LLSD&)
        {
            const std::string app = install_app->getValue().asString();
            if (FSMCPServer* server = FSMCPServer::get())
            {
                if (app == "claude")
                {
                    copyText(gSavedSettings.getString("FSMCPToken")); // Claude asks for it
                }
                server->install(app);
            }
            refresh();
        });
    // Not control_name: a drop-down can't show a Boolean setting that is false, because its text is empty.
    LLUICtrl* enabled = getChild<LLUICtrl>("enabled");
    auto show_enabled = [enabled]() { enabled->setValue(gSavedSettings.getBOOL("FSMCPEnabled") ? "on" : "off"); };
    show_enabled();
    enabled->setCommitCallback([](LLUICtrl* ctrl, const LLSD&) { gSavedSettings.setBOOL("FSMCPEnabled", ctrl->getValue().asString() == "on"); });
    mEnabledConnection = gSavedSettings.getControl("FSMCPEnabled")->getSignal()->connect(
        [show_enabled](LLControlVariable*, const LLSD&, const LLSD&) { show_enabled(); });
    LLUICtrl* folders = getChild<LLUICtrl>("folders");
    folders->setValue(gSavedSettings.getString("FSMCPFolders"));
    folders->setCommitCallback([](LLUICtrl* folders, const LLSD&) { gSavedSettings.setString("FSMCPFolders", folders->getValue().asString()); });
    refresh();
    return LLPanelPreference::postBuild();
}

void FSPanelPreferenceMCP::draw()
{
    if (mRefreshTimer.getElapsedTimeF32() > 1.f)
    {
        refresh();
    }
    LLPanelPreference::draw();
}

void FSPanelPreferenceMCP::saveSettings()
{
    LLPanelPreference::saveSettings();
    // Its drop-down has no control_name, so Cancel would not know about it.
    LLControlVariable* enabled = gSavedSettings.getControl("FSMCPEnabled");
    mSavedValues[enabled] = enabled->getValue();
}

void FSPanelPreferenceMCP::refresh()
{
    mRefreshTimer.reset();
    const FSMCPServer* server = FSMCPServer::get();

    std::string status = server ? server->getStatusText() : std::string();
    if (server && gSavedSettings.getBOOL("FSMCPEnabled") && !server->isRunning() && status.find("Running") == 0)
    {
        status = getString("stopped");
    }
    getChild<LLUICtrl>("status")->setValue(status);

    const bool has_token = !gSavedSettings.getString("FSMCPToken").empty();
    for (const char* name : { "copy_token", "copy_claude", "copy_codex" })
    {
        getChildView(name)->setEnabled(has_token);
    }
    getChild<LLUICtrl>("claude_text")->setValue(fillIn("claude_command", false));
    getChild<LLUICtrl>("codex_text")->setValue(fillIn("codex_config", false));

    const bool can_install = server && server->canInstall();
    getChildView("install")->setEnabled(can_install);
    std::string install_text = server ? server->getInstallText() : std::string();
    if (install_text.empty())
    {
        install_text = getString(can_install ? "install_" + getChild<LLUICtrl>("install_app")->getValue().asString() : std::string("install_off"));
    }
    getChild<LLUICtrl>("install_text")->setValue(install_text);

    std::string actions;
    if (server)
    {
        for (const std::string& action : server->getRecentActions())
        {
            actions += action + "\n";
        }
    }
    if (actions != mLastActions) // setting the text resets its scroll position
    {
        mLastActions = actions;
        getChild<LLUICtrl>("recent_actions")->setValue(actions);
    }
}

std::string FSPanelPreferenceMCP::fillIn(const std::string& string_name, bool show_token) const
{
    LLStringUtil::format_map_t args;
    args["[URL]"] = FSMCPServer::get() ? FSMCPServer::get()->getURL() : std::string();
    args["[TOKEN]"] = show_token ? gSavedSettings.getString("FSMCPToken") : std::string("********");
    return getString(string_name, args);
}

void FSPanelPreferenceMCP::copyText(const std::string& text)
{
    const LLWString wide = utf8str_to_wstring(text);
    LLClipboard::instance().copyToClipboard(wide, 0, (S32)wide.size());
}
