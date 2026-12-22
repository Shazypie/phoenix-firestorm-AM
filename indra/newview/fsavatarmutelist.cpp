/**
 * @file fsavatarmutelist.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsavatarmutelist.h"

#include "fscommon.h"
#include "llagent.h"
#include "lldir.h"
#include "llfile.h"
#include "llimview.h"
#include "llsdserialize.h"
#include "llslurl.h"
#include "lltrans.h"

static const std::string MUTED_IM_LOG_NAME = "Muted IMs";

FSAvatarMuteList::FSAvatarMuteList()
:   mLoaded(false)
{
}

std::string FSAvatarMuteList::getFilePath() const
{
    if (gDirUtilp->getLindenUserDir().empty())
    {
        return std::string();
    }
    return gDirUtilp->getExpandedFilename(LL_PATH_PER_SL_ACCOUNT, "fs_quiet_muted_avatars.xml");
}

void FSAvatarMuteList::load()
{
    const std::string path = getFilePath();
    if (path.empty())
    {
        // Not logged in yet: nothing to load, and try again later
        return;
    }

    mLoaded = true;
    mMuted.clear();

    if (!LLFile::isfile(path))
    {
        return;
    }

    llifstream file(path.c_str());
    if (!file.is_open())
    {
        LL_WARNS("QuietMute") << "Unable to open " << path << LL_ENDL;
        return;
    }

    LLSD data;
    LLSDSerialize::fromXMLDocument(data, file);
    file.close();

    for (LLSD::array_const_iterator it = data.beginArray(); it != data.endArray(); ++it)
    {
        const LLUUID id = it->asUUID();
        if (id.notNull())
        {
            mMuted.insert(id);
        }
    }
    LL_INFOS("QuietMute") << "Loaded " << mMuted.size() << " quietly muted avatars" << LL_ENDL;
}

void FSAvatarMuteList::save() const
{
    const std::string path = getFilePath();
    if (path.empty())
    {
        return;
    }

    LLSD data = LLSD::emptyArray();
    for (const LLUUID& id : mMuted)
    {
        data.append(id);
    }

    llofstream file(path.c_str());
    if (!file.is_open())
    {
        LL_WARNS("QuietMute") << "Unable to save " << path << LL_ENDL;
        return;
    }
    LLSDSerialize::toPrettyXML(data, file);
    file.close();
}

bool FSAvatarMuteList::isMuted(const LLUUID& avatar_id)
{
    if (avatar_id.isNull() || avatar_id == gAgentID)
    {
        return false;
    }
    if (!mLoaded)
    {
        load();
    }
    return mMuted.find(avatar_id) != mMuted.end();
}

const std::set<LLUUID>& FSAvatarMuteList::getMuted()
{
    if (!mLoaded)
    {
        load();
    }
    return mMuted;
}

void FSAvatarMuteList::setMuted(const LLUUID& avatar_id, bool muted)
{
    if (!canMute(avatar_id))
    {
        return;
    }
    if (!mLoaded)
    {
        load();
    }

    const bool changed = muted ? mMuted.insert(avatar_id).second : (mMuted.erase(avatar_id) > 0);
    if (!changed)
    {
        return;
    }
    save();

    LLStringUtil::format_map_t args;
    args["NAME"] = LLSLURL("agent", avatar_id, "completename").getSLURLString();
    FSCommon::report_to_nearby_chat(LLTrans::getString(muted ? "FSQuietMuteOn" : "FSQuietMuteOff", args));
}

// static
bool FSAvatarMuteList::isMutedAgent(const LLUUID& avatar_id)
{
    return instance().isMuted(avatar_id);
}

// static
void FSAvatarMuteList::toggle(const LLUUID& avatar_id)
{
    if (!canMute(avatar_id))
    {
        return;
    }
    FSAvatarMuteList& list = instance();
    list.setMuted(avatar_id, !list.isMuted(avatar_id));
}

// static
bool FSAvatarMuteList::canMute(const LLUUID& avatar_id)
{
    return avatar_id.notNull() && avatar_id != gAgentID;
}

// static
void FSAvatarMuteList::logDroppedIM(const LLUUID& from_id, const std::string& from_name, const std::string& message)
{
    LL_INFOS("QuietMute") << "Dropped IM from quietly muted avatar " << from_id << LL_ENDL;
    if (message.empty())
    {
        return;
    }
    // logToFile honours the user's "save transcripts" preference
    LLIMModel::instance().logToFile(MUTED_IM_LOG_NAME, from_name, from_id, message);
}
