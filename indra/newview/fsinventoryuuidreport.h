/**
 * @file fsinventoryuuidreport.h
 * @brief Writes the UUIDs of selected inventory items into a "UUID Fetch Report" notecard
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

#ifndef FS_INVENTORYUUIDREPORT_H
#define FS_INVENTORYUUIDREPORT_H

#include "lluuid.h"

namespace FSInventoryUUIDReport
{
    // Builds a CSV report (name, description, type, asset UUID, creation date, creator, ...)
    // of the given items and of every item inside the given folders, and saves it as a
    // notecard in the Notecards folder. Only items that are full permission (copy, modify
    // and transfer) for the agent are listed; the rest are counted as skipped. Selected
    // folders with no items in them are named in a warning and left out.
    void create(const uuid_vec_t& ids);
}

#endif // FS_INVENTORYUUIDREPORT_H
