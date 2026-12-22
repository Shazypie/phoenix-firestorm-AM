/**
 * @file fsmcptoolssearch.cpp
 * @brief MCP tools that search Second Life for places, groups and events.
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

#include "indra_constants.h"
#include "llagent.h"
#include "lldate.h"
#include "lleventflags.h"
#include "lleventnotifier.h"
#include "llframetimer.h"
#include "llparcel.h"
#include "llqueryflags.h"
#include "llremoteparcelrequest.h"
#include "llsdutil.h"
#include "message.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>

using namespace FSMCPTools;

namespace
{
    constexpr F32 SEARCH_TIMEOUT = 20.f;
    constexpr F64 SEARCH_QUIET = 1.0; // one search is answered with several messages
    constexpr F32 DETAILS_TIMEOUT = 10.f;
    constexpr size_t MIN_WORD = 3;
    constexpr size_t MAX_TEXT = 200;

    struct Search
    {
        std::vector<LLSD> rows; // undefined for results that can't be shown, so that paging still counts them
        U32 status = 0;
        F64 answered = 0.0;     // when the last message arrived
    };
    std::map<LLUUID, Search> sSearches; // by query ID, while a tool waits

    // Makes a query ID, and forgets the search when the tool ends.
    class Searching
    {
    public:
        Searching() { mID.generate(); sSearches[mID]; }
        ~Searching() { sSearches.erase(mID); }
        Searching(const Searching&) = delete;
        Searching& operator=(const Searching&) = delete;
        const LLUUID& id() const { return mID; }

        const Search& wait() const
        {
            const Search& search = sSearches[mID];
            const bool answered = waitUntil(SEARCH_TIMEOUT, [&search]
            {
                return search.answered > 0.0 && LLFrameTimer::getElapsedSeconds() - search.answered > SEARCH_QUIET;
            });
            if (!answered && search.answered == 0.0)
            {
                fail("Second Life did not answer this search.");
            }
            return search;
        }

    private:
        LLUUID mID;
    };

    // Second Life refuses searches with very short words, so the search window leaves them out too.
    std::string search_text(const LLSD& args, bool required)
    {
        std::istringstream words(args["text"].asString());
        std::string text;
        for (std::string word; words >> word;)
        {
            if (word.size() >= MIN_WORD)
            {
                text += (text.empty() ? "" : " ") + word;
            }
        }
        if (text.empty() && (required || !args["text"].asString().empty()))
        {
            fail("Search for at least one word of three letters or more.");
        }
        if (text.size() > MAX_TEXT)
        {
            fail("The search text is too long.");
        }
        return text;
    }

    // Only what the user's own maturity preference allows.
    U32 maturity_flags()
    {
        return DFQ_INC_PG | (gAgent.wantsPGOnly() ? DFQ_PG_SIMS_ONLY : 0) | (gAgent.canAccessMature() ? DFQ_INC_MATURE : 0)
            | (gAgent.canAccessAdult() ? DFQ_INC_ADULT : 0);
    }

    S32 first_result(const LLSD& args)
    {
        return llmax(0, args["start"].asInteger());
    }

    void begin_query(const char* message, const LLUUID& query, const std::string& text, U32 flags)
    {
        region(); // fails when not connected
        gMessageSystem->newMessage(message);
        gMessageSystem->nextBlock("AgentData");
        gMessageSystem->addUUID("AgentID", gAgentID);
        gMessageSystem->addUUID("SessionID", gAgentSessionID);
        gMessageSystem->nextBlock("QueryData");
        gMessageSystem->addUUID("QueryID", query);
        gMessageSystem->addString("QueryText", text);
        gMessageSystem->addU32("QueryFlags", flags);
    }

    void send_find(const LLUUID& query, const std::string& text, U32 flags, S32 start)
    {
        begin_query("DirFindQuery", query, text, flags);
        gMessageSystem->addS32("QueryStart", start);
        gAgent.sendReliableMessage();
    }

    // The first results, with "next_start" when there are more.
    LLSD page(const Search& search, const std::string& key, S32 start, S32 most)
    {
        const S32 count = llmin(most, (S32)search.rows.size());
        LLSD found = LLSD::emptyArray();
        for (S32 i = 0; i < count; ++i)
        {
            if (search.rows[i].isDefined())
            {
                found.append(search.rows[i]);
            }
        }
        LLSD result = llsd::map(key, found);
        if (count < (S32)search.rows.size())
        {
            result["next_start"] = start + count;
        }
        return result;
    }

    // ---- Places ----

    class ParcelObserver : public LLRemoteParcelInfoObserver
    {
    public:
        explicit ParcelObserver(const uuid_vec_t& ids)
        {
            for (const LLUUID& id : ids)
            {
                setParcelID(id);
            }
        }
        ~ParcelObserver()
        {
            for (const LLUUID& id : mIDs)
            {
                LLRemoteParcelInfoProcessor::getInstance()->removeObserver(id, this);
            }
        }
        void setParcelID(const LLUUID& id) override
        {
            mIDs.push_back(id);
            LLRemoteParcelInfoProcessor::getInstance()->addObserver(id, this);
            LLRemoteParcelInfoProcessor::getInstance()->sendParcelInfoRequest(id);
        }
        void setErrorStatus(S32, const std::string&) override {}
        void processParcelInfo(const LLParcelData& data) override
        {
            mFound[data.parcel_id] = llsd::map("region", data.sim_name, "description", data.desc, "area", data.actual_area,
                "position", llsd::array(std::fmod(data.global_x, REGION_WIDTH_METERS), std::fmod(data.global_y, REGION_WIDTH_METERS), data.global_z),
                "maturity", (data.flags & 0x2) ? "adult" : (data.flags & 0x1) ? "moderate" : "general");
        }
        bool complete() const { return mFound.size() >= mIDs.size(); }

        std::map<LLUUID, LLSD> mFound;

    private:
        uuid_vec_t mIDs;
    };

    LLSD search_places(const LLSD& args)
    {
        const std::string text = search_text(args, true);
        const S32 start = first_result(args);
        const S8 category = (S8)(args.has("category") ? LLParcel::getCategoryFromString(args["category"].asString()) : LLParcel::C_ANY);
        Searching searching;
        begin_query("DirPlacesQuery", searching.id(), text, maturity_flags() | DFQ_DWELL_SORT);
        gMessageSystem->addS8("Category", category);
        gMessageSystem->addString("SimName", "");
        gMessageSystem->addS32("QueryStart", start);
        gAgent.sendReliableMessage();
        const Search& search = searching.wait();
        if (search.status & STATUS_SEARCH_PLACES_BANNEDWORD)
        {
            fail("Second Life does not allow a word in this search.");
        }
        if (search.status & (STATUS_SEARCH_PLACES_SEARCHDISABLED | STATUS_SEARCH_PLACES_ESTATEEMPTY))
        {
            fail("Search is turned off here.");
        }
        if (search.status & STATUS_SEARCH_PLACES_SHORTSTRING)
        {
            fail("The search text is too short.");
        }

        LLSD result = page(search, "places", start, limit(args, 10, 30));
        // The results hold no location, so ask for each place, as the search window does for the chosen one.
        uuid_vec_t parcels;
        for (const LLSD& place : llsd::inArray(result["places"]))
        {
            parcels.push_back(place["parcel_id"].asUUID());
        }
        ParcelObserver observer(parcels);
        waitUntil(DETAILS_TIMEOUT, [&observer] { return observer.complete(); });
        LLSD& places = result["places"];
        for (S32 i = 0; i < (S32)places.size(); ++i)
        {
            LLSD& place = places[i];
            const auto details = observer.mFound.find(place["parcel_id"].asUUID());
            if (details != observer.mFound.end())
            {
                for (const auto& [key, value] : llsd::inMap(details->second))
                {
                    place[key] = value;
                }
            }
        }
        return result;
    }

    // ---- Groups ----

    LLSD search_groups(const LLSD& args)
    {
        const std::string text = search_text(args, true);
        const S32 start = first_result(args);
        Searching searching;
        send_find(searching.id(), text, maturity_flags() | DFQ_GROUPS, start);
        return page(searching.wait(), "groups", start, limit(args, 20, 100));
    }

    // ---- Events ----

    std::string event_maturity(U32 flags)
    {
        return (flags & EVENT_FLAG_ADULT) ? "adult" : (flags & EVENT_FLAG_MATURE) ? "moderate" : "general";
    }

    LLSD search_events(const LLSD& args)
    {
        // The numbers of the search window's event categories.
        static const std::map<std::string, S32> CATEGORIES = {
            { "discussion", 18 }, { "sports", 19 }, { "live_music", 20 }, { "commercial", 22 }, { "nightlife", 23 }, { "games", 24 },
            { "pageants", 25 }, { "education", 26 }, { "arts", 27 }, { "charity", 28 }, { "misc", 29 }, { "live_dj", 30 },
        };
        const auto category = CATEGORIES.find(args["category"].asString());
        const S32 start = first_result(args);
        // "u" means running now or coming up; a number is a day, counted from today.
        const std::string query = (args.has("day") ? llformat("%d", args["day"].asInteger()) : std::string("u")) + "|"
            + llformat("%d", category == CATEGORIES.end() ? 0 : category->second) + "|" + search_text(args, false);
        Searching searching;
        send_find(searching.id(), query, maturity_flags() | DFQ_DATE_EVENTS, start);
        const Search& search = searching.wait();
        if (search.status & STATUS_SEARCH_EVENTS_BANNEDWORD)
        {
            fail("Second Life does not allow a word in this search.");
        }
        if (search.status & STATUS_SEARCH_EVENTS_SEARCHDISABLED)
        {
            fail("Search is turned off here.");
        }
        if (search.status & (STATUS_SEARCH_EVENTS_SHORTSTRING | STATUS_SEARCH_EVENTS_NODATEOFFSET | STATUS_SEARCH_EVENTS_NOCATEGORY | STATUS_SEARCH_EVENTS_NOQUERY))
        {
            fail("Second Life did not accept this search. Try other words or another day.");
        }
        return page(search, "events", start, limit(args, 20, 100));
    }

    LLSD get_event_info(const LLSD& args)
    {
        const S32 id = args["event_id"].asInteger();
        if (id < 1)
        {
            fail("Give an event_id from search_events.");
        }
        region();
        AnswerPtr answer = std::make_shared<Answer>();
        // While this is connected, the viewer does not take the answer for a reminder the user asked for.
        boost::signals2::scoped_connection connection(gEventNotifier.setEventInfoCallback([answer, id](LLEventInfo event)
        {
            if (event.mID == (U32)id)
            {
                answer->set(llsd::map("event_id", id, "name", event.mName, "description", event.mDesc, "category", event.mCategoryStr,
                    "starts", LLDate(event.mUnixTime), "second_life_time", event.mTimeStr, "minutes", (S32)event.mDuration,
                    "cover_charge", event.mHasCover ? (S32)event.mCover : 0, "host_id", event.mRunByID, "region", event.mSimName,
                    "position", llsd::array(std::fmod(event.mPosGlobal.mdV[VX], (F64)REGION_WIDTH_METERS),
                                            std::fmod(event.mPosGlobal.mdV[VY], (F64)REGION_WIDTH_METERS), event.mPosGlobal.mdV[VZ]),
                    "maturity", event_maturity(event.mEventFlags)));
            }
            return true;
        }));
        gEventNotifier.add((U32)id); // only asks for the event
        return waitFor(answer, SEARCH_TIMEOUT, "Loading the event");
    }
}

void FSMCPTools::onSearchReply(LLMessageSystem* msg, ESearchKind kind)
{
    LLUUID query;
    msg->getUUID("QueryData", "QueryID", query);
    const auto found = sSearches.find(query);
    if (found == sSearches.end())
    {
        return; // the user's own search, or a tool that stopped waiting
    }
    Search& search = found->second;
    search.answered = LLFrameTimer::getElapsedSeconds();
    if (kind != SEARCH_GROUPS && msg->getNumberOfBlocks("StatusData") > 0)
    {
        U32 status = 0;
        msg->getU32("StatusData", "Status", status);
        search.status |= status;
    }

    const S32 count = msg->getNumberOfBlocks("QueryReplies");
    for (S32 i = 0; i < count; ++i)
    {
        LLUUID id;
        std::string name;
        LLSD row;
        if (kind == SEARCH_PLACES)
        {
            F32 traffic = 0.f;
            bool for_sale = false;
            msg->getUUID("QueryReplies", "ParcelID", id, i);
            msg->getString("QueryReplies", "Name", name, i);
            msg->getBOOL("QueryReplies", "ForSale", for_sale, i);
            msg->getF32("QueryReplies", "Dwell", traffic, i);
            row = llsd::map("parcel_id", id, "name", name, "traffic", ll_round(traffic), "for_sale", for_sale);
        }
        else if (kind == SEARCH_GROUPS)
        {
            S32 members = 0;
            msg->getUUID("QueryReplies", "GroupID", id, i);
            msg->getString("QueryReplies", "GroupName", name, i);
            msg->getS32("QueryReplies", "Members", members, i);
            row = llsd::map("group_id", id, "name", name, "members", members);
        }
        else
        {
            std::string date;
            U32 event_id = 0, unix_time = 0, flags = 0;
            msg->getUUID("QueryReplies", "OwnerID", id, i);
            msg->getString("QueryReplies", "Name", name, i);
            msg->getU32("QueryReplies", "EventID", event_id, i);
            msg->getString("QueryReplies", "Date", date, i);
            msg->getU32("QueryReplies", "UnixTime", unix_time, i);
            msg->getU32("QueryReplies", "EventFlags", flags, i);
            row = llsd::map("event_id", (S32)event_id, "name", name, "starts", LLDate((F64)unix_time), "second_life_time", date,
                            "maturity", event_maturity(flags));
        }
        search.rows.push_back(id.isNull() ? LLSD() : row);
    }
}

void FSMCPTools::registerSearchTools(Registry& tools)
{
    tools["search_places"] = search_places;
    tools["search_groups"] = search_groups;
    tools["search_events"] = search_events;
    tools["get_event_info"] = get_event_info;
}
