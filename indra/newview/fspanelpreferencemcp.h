/**
 * @file fspanelpreferencemcp.h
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

#ifndef FS_PANELPREFERENCEMCP_H
#define FS_PANELPREFERENCEMCP_H

#include "llfloaterpreference.h"
#include "llframetimer.h"

class FSPanelPreferenceMCP : public LLPanelPreference
{
public:
    bool postBuild() override;
    void draw() override;
    void saveSettings() override;

private:
    void refresh() override;
    void copyText(const std::string& text);
    std::string fillIn(const std::string& string_name, bool show_token) const;

    LLFrameTimer mRefreshTimer;
    std::string mLastActions;
    boost::signals2::scoped_connection mEnabledConnection;
};

#endif // FS_PANELPREFERENCEMCP_H
