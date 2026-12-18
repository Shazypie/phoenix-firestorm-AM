/**
 * @file fsfloaterinventoryorganizer.h
 * @brief Inventory Organizer: finds duplicate and demo items and folders so they can be deleted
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

#ifndef FS_FLOATERINVENTORYORGANIZER_H
#define FS_FLOATERINVENTORYORGANIZER_H

#include "llavatarnamecache.h"
#include "llfloater.h"

#include <map>
#include <set>

class LLButton;
class LLCheckBoxCtrl;
class LLComboBox;
class LLScrollListCtrl;
class LLTextBox;
class LLTextEditor;

// Two tabs:
// - Duplicates: items that look like copies of each other (same name and type, or the
//   same contents) and folders that are copies of each other (same name next to each
//   other, or the same name and the same contents anywhere). Each set lists its oldest
//   copy first and compares every other copy with it.
// - Demos: items and folders with the word "demo" or "demos" in their name.
// Selected entries are deleted permanently, after a single confirmation.
class FSFloaterInventoryOrganizer : public LLFloater
{
    LOG_CLASS(FSFloaterInventoryOrganizer);

public:
    FSFloaterInventoryOrganizer(const LLSD& key);
    ~FSFloaterInventoryOrganizer();

    bool postBuild() override;
    void onOpen(const LLSD& key) override;

    // Facts about a folder, gathered from everything inside it.
    struct FolderInfo
    {
        std::string signature;      // the same for folders with the same contents
        S32         items = 0;
        S32         folders = 0;
        time_t      oldest = 0;     // creation date of the oldest item inside
        bool        all_known = true; // false if any item inside hides its asset
    };

private:
    // Duplicates tab
    void findDuplicates();
    void onDupSelectionChanged();
    void selectExtras();
    void onDeleteExtras();
    void updateDupDetails();

    // Demos tab
    void findDemos();
    void onDemoSelectionChanged();

    // Shared
    void showSelected(LLScrollListCtrl* list);
    void confirmAndDelete(LLScrollListCtrl* list);
    void deleteEntries(const uuid_vec_t& ids);
    bool isPendingDelete(const LLUUID& id) const;
    bool isExcluded(const LLUUID& id, const uuid_vec_t& skipped_roots) const;
    uuid_vec_t excludedRoots() const;

    const FolderInfo& getFolderInfo(const LLUUID& folder_id);
    std::string formatDate(time_t date) const;
    std::string creatorLabel(const LLUUID& creator_id);
    void onAvatarNameReady(const LLUUID& id, const LLAvatarName& av_name);
    LLSD makeRow(const LLUUID& id, const std::string& sort_key);

    LLScrollListCtrl*   mDupList = nullptr;
    LLComboBox*         mMatchCombo = nullptr;
    LLCheckBoxCtrl*     mSameFolderCheck = nullptr;
    LLCheckBoxCtrl*     mIdenticalOnlyCheck = nullptr;
    LLTextBox*          mDupStatus = nullptr;
    LLTextEditor*       mDupDetails = nullptr;
    LLButton*           mDupShowBtn = nullptr;
    LLButton*           mDupDeleteBtn = nullptr;

    LLScrollListCtrl*   mDemoList = nullptr;
    LLTextBox*          mDemoStatus = nullptr;
    LLButton*           mDemoShowBtn = nullptr;
    LLButton*           mDemoDeleteBtn = nullptr;

    // Each set of duplicates, oldest first, so "Select extra copies" keeps the oldest.
    std::vector<std::vector<LLUUID>> mGroups;
    std::map<LLUUID, S32>            mGroupOf;      // entry -> index in mGroups
    std::map<LLUUID, std::string>    mMatchOf;      // entry -> match_* string name
    std::map<LLUUID, std::vector<std::string>> mDifferencesOf; // entry -> what differs from the oldest copy

    std::map<LLUUID, FolderInfo>     mFolderInfo;   // cleared on each search
    std::map<LLUUID, LLUUID>         mCreatorOf;    // entry -> creator, to fill in names as they arrive
    std::map<LLUUID, LLAvatarNameCache::callback_connection_t> mNameRequests;
    std::set<LLUUID>                 mPendingDelete;
    std::string                      mLastDeleteStatus;
};

#endif // FS_FLOATERINVENTORYORGANIZER_H
