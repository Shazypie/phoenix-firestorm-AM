/**
 * @file fsfloaterinventoryorganizer.h
 * @brief Inventory Organizer: finds duplicate, demo and keyword-matching items and folders so they can be deleted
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
#include "llinventorymodel.h"
#include "llscrolllistcolumn.h"

#include <map>
#include <set>

class LLButton;
class LLCheckBoxCtrl;
class LLComboBox;
class LLLineEditor;
class LLScrollListCtrl;
class LLTextBox;
class LLTextEditor;

// Three tabs:
// - Duplicates: items that look like copies of each other (same name and type, or the
//   same contents) and folders that are copies of each other (same name next to each
//   other, or the same name and the same contents anywhere). Each set lists the copy to
//   keep first (its oldest or its newest, as chosen) and compares every other copy with
//   it. No-copy and full permission items can be excluded. The results can be narrowed
//   by type, keyword and acquired date, and the columns after Type can be rearranged by
//   dragging their headers.
// - Demos: items and folders with the word "demo" or "demos" in their name.
// - Keyword: items and folders whose name contains a given text.
// Every tab can show only one type of entry. Selected entries are deleted permanently,
// after a single confirmation.
class FSFloaterInventoryOrganizer : public LLFloater
{
    LOG_CLASS(FSFloaterInventoryOrganizer);

public:
    FSFloaterInventoryOrganizer(const LLSD& key);
    ~FSFloaterInventoryOrganizer();

    bool postBuild() override;
    void onOpen(const LLSD& key) override;

    // True if the name contains the word "demo" or "demos", as the Demos tab looks for it.
    static bool nameHasDemoWord(const std::string& name);

    // Facts about a folder, gathered from everything inside it.
    struct FolderInfo
    {
        std::string signature;      // the same for folders with the same contents
        S32         items = 0;
        S32         folders = 0;
        time_t      oldest = 0;     // acquired date of the oldest item inside
        time_t      newest = 0;     // acquired date of the newest item inside
        bool        all_known = true; // false if any item inside hides its asset
        bool        has_no_copy = false;    // true if any item inside is no-copy
        bool        has_full_perm = false;  // true if any item inside is full permission
        bool        has_own = false;        // true if any item inside was created by you
        bool        has_others = false;     // true if any item inside was created by someone else
    };

private:
    // A tab with a plain list of results: Demos and Keyword.
    struct ResultList
    {
        LLScrollListCtrl*   list = nullptr;
        LLComboBox*         type_combo = nullptr;
        LLTextBox*          status = nullptr;
        LLButton*           show_btn = nullptr;
        LLButton*           delete_btn = nullptr;
        std::vector<LLUUID> ids;        // everything found, before the type filter
        std::map<LLUUID, LLSD> rows;    // the list row of each entry found
        std::string         found_status;
    };

    // Duplicates tab
    void findDuplicates();
    void refreshDupList();
    bool dupRowPasses(const LLUUID& id, const std::string& type_filter, time_t from, time_t to) const;
    time_t dupFolderDate(const FolderInfo& info) const;
    void onDupSelectionChanged();
    void selectExtras();
    void onDeleteExtras();
    void updateDupDetails();
    void clearDupFilters();
    void onDupColumnDragged(const std::string& dragged, const std::string& target);
    void rebuildDupColumns();

    // Demos and Keyword tabs
    void setupResultList(ResultList& results, const std::string& prefix);
    void refreshResultList(ResultList& results);
    void onResultSelectionChanged(ResultList& results);
    void findDemos();
    void findKeyword();

    // Shared
    bool collectInventory(LLInventoryModel::cat_array_t& cats, LLInventoryModel::item_array_t& items, bool& fully_loaded);
    void showSelected(LLScrollListCtrl* list);
    void confirmAndDelete(LLScrollListCtrl* list);
    void deleteEntries(const uuid_vec_t& ids);
    bool isPendingDelete(const LLUUID& id) const;
    bool isExcluded(const LLUUID& id, const uuid_vec_t& skipped_roots) const;
    uuid_vec_t excludedRoots() const;
    time_t acquiredDate(const LLUUID& id);
    std::string addStatusNotes(const std::string& status, bool fully_loaded) const;

    const FolderInfo& getFolderInfo(const LLUUID& folder_id);
    std::string formatDate(time_t date) const;
    std::string creatorLabel(const LLUUID& creator_id);
    void onAvatarNameReady(const LLUUID& id, const LLAvatarName& av_name);
    LLSD makeRow(const LLUUID& id, const std::string& sort_key);

    LLScrollListCtrl*   mDupList = nullptr;
    LLComboBox*         mMatchCombo = nullptr;
    LLCheckBoxCtrl*     mSameFolderCheck = nullptr;
    LLCheckBoxCtrl*     mIdenticalOnlyCheck = nullptr;
    LLComboBox*         mKeepCombo = nullptr;
    LLCheckBoxCtrl*     mExcludeNoCopyCheck = nullptr;
    LLCheckBoxCtrl*     mExcludeFullPermCheck = nullptr;
    LLCheckBoxCtrl*     mCreatedByMeCheck = nullptr;
    LLComboBox*         mDupTypeCombo = nullptr;
    LLLineEditor*       mDupKeyword = nullptr;
    LLLineEditor*       mDupDateFrom = nullptr;
    LLLineEditor*       mDupDateTo = nullptr;
    LLTextBox*          mDupStatus = nullptr;
    LLTextEditor*       mDupDetails = nullptr;
    LLButton*           mDupShowBtn = nullptr;
    LLButton*           mDupDeleteBtn = nullptr;

    ResultList          mDemos;
    ResultList          mKeyword;
    LLLineEditor*       mKeywordInput = nullptr;
    LLCheckBoxCtrl*     mKeywordRegex = nullptr;
    std::string         mKeywordText;   // the keyword of the last search

    // Each set of duplicates, with the copy to keep first: "Select extra copies" never
    // picks that one.
    std::vector<std::vector<LLUUID>> mGroups;
    std::map<LLUUID, S32>            mGroupOf;      // entry -> index in mGroups
    std::map<LLUUID, std::string>    mMatchOf;      // entry -> match_* string name
    std::map<LLUUID, std::vector<std::string>> mDifferencesOf; // entry -> what differs from the kept copy
    std::map<LLUUID, LLSD>           mDupRows;      // entry -> its list row
    S32                              mDupExtras = 0;
    bool                             mKeepNewest = false; // as chosen for the last search
    bool                             mDupFullyLoaded = true;

    // Columns of the duplicates list. Set, Name and Type stay first; the others can be
    // dragged into any order, which is kept between sessions.
    std::map<std::string, LLScrollListColumn::Params> mDupColumnParams;
    std::vector<std::string>         mDupColumnOrder; // the movable columns, in order

    std::map<LLUUID, FolderInfo>     mFolderInfo;   // cleared on each duplicates search
    std::map<LLUUID, LLUUID>         mCreatorOf;    // entry -> creator, to fill in names as they arrive
    std::map<LLUUID, LLAvatarNameCache::callback_connection_t> mNameRequests;
    std::set<LLUUID>                 mPendingDelete;
    std::string                      mLastDeleteStatus;
};

#endif // FS_FLOATERINVENTORYORGANIZER_H
