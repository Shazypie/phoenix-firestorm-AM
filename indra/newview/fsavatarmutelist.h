/**
 * @file fsavatarmutelist.h
 * @brief Quiet mute: silences IMs, calls, teleport offers/requests and conference
 *        invites from chosen avatars without blocking them in world
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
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
 *
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#ifndef FS_AVATARMUTELIST_H
#define FS_AVATARMUTELIST_H

#include "llsingleton.h"
#include "lluuid.h"

#include <set>

// A per-account list of avatars whose IMs, voice calls, teleport offers,
// teleport requests and conference invites are silently dropped. Unlike
// Block (LLMuteList) the avatar stays visible and audible in world, and an
// IM conversation the user opens with them still works normally.
class FSAvatarMuteList : public LLSingleton<FSAvatarMuteList>
{
    LLSINGLETON(FSAvatarMuteList);

public:
    bool isMuted(const LLUUID& avatar_id);
    void setMuted(const LLUUID& avatar_id, bool muted);
    const std::set<LLUUID>& getMuted();

    // Helpers shaped for menu callbacks (boost::bind with an avatar ID)
    static bool isMutedAgent(const LLUUID& avatar_id);
    static void toggle(const LLUUID& avatar_id);
    static bool canMute(const LLUUID& avatar_id);

    // Writes a dropped IM to the "Muted IMs" transcript so nothing is lost
    static void logDroppedIM(const LLUUID& from_id, const std::string& from_name, const std::string& message);

private:
    void load();
    void save() const;
    std::string getFilePath() const;

    std::set<LLUUID> mMuted;
    bool mLoaded;
};

#endif // FS_AVATARMUTELIST_H
