/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef KICAD_API_ROUTER_H
#define KICAD_API_ROUTER_H

#include <chrono>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include <import_export.h>
#include <kiid.h>
#include <layer_ids.h>
#include <lset.h>
#include <tl/expected.hpp>

#include <api/board/board_routing.pb.h>
#include <api/net_copper.h>
#include <api/plane_check.h>
#include <api/route_search.h>
#include <router/pns_node.h>
#include <router/pns_sizes_settings.h>

class API_ROUTER_IFACE;
class BOARD;
class BOARD_COMMIT;
class BOARD_CONNECTED_ITEM;
class BOARD_ITEM;
class NETINFO_ITEM;
class PCB_SHAPE;

namespace PNS
{
class ROUTER;
}

/**
 * The push-and-shove router for one API request.
 *
 * It works on a world of its own, made from the board as the client's commit leaves it, and needs no view, tool or
 * window.  The user's routing settings and the router of the editor's tools are left alone.  The commit is touched only
 * when a request has succeeded.
 */
class API_ROUTER
{
public:
    /// Where a connection begins or ends.  At least one of the two is given.
    struct END
    {
        BOARD_ITEM*             item = nullptr;
        std::optional<VECTOR2I> position;
    };

    struct WAYPOINT
    {
        VECTOR2I     position;
        PCB_LAYER_ID layer = UNDEFINED_LAYER;   ///< change to it here
    };

    struct CONNECTION
    {
        END                   start;
        std::optional<END>    end;              ///< none: the rest of the net
        NETINFO_ITEM*         net = nullptr;    ///< of points without copper
        PCB_LAYER_ID          startLayer = UNDEFINED_LAYER;
        LSET                  layers;
        std::optional<int>    trackWidth;
        std::optional<int>    viaDiameter;
        std::optional<int>    viaDrill;
        std::vector<WAYPOINT> waypoints;
        bool                  vias = true;
        bool                  ripUp = false;    ///< others' tracks may be taken up, to be laid anew elsewhere
        double                maxSeconds = 20;  ///< then it is given up
    };

    /// A connection that was taken up
    struct RIPPED
    {
        NETINFO_ITEM*     net;
        std::vector<KIID> items;
    };

    struct RESULT
    {
        kiapi::board::commands::RouteStatus status = kiapi::board::commands::RTS_UNKNOWN;
        wxString                            message;    ///< why it failed, or what to know though it worked

        // If it worked.  The items are the commit's.
        NETINFO_ITEM*            net = nullptr; ///< the one routed
        std::vector<BOARD_ITEM*> created;
        std::vector<BOARD_ITEM*> updated;       ///< of any net, footprints too
        std::vector<KIID>        removed;
        std::vector<RIPPED>      ripped;        ///< and laid anew: all of it is in the lists above
        double                   length = 0;    ///< of the net's tracks: how much more there is than before
        int                      vias = 0;      ///< likewise

        // If it did not
        VECTOR2I     reached;
        VECTOR2I     wanted;                    ///< the point on the path it could not get to
        PCB_LAYER_ID reachedLayer = UNDEFINED_LAYER;
        double       remaining = 0;

        std::vector<KIID> obstacles;
    };

    /// @param aOthers are the open commits of other clients: what they add is in the way, what they hold stays as it is.
    API_ROUTER( BOARD* aBoard, BOARD_COMMIT* aCommit, const std::vector<const BOARD_COMMIT*>& aOthers,
                PNS::PNS_MODE aMode );
    ~API_ROUTER();

    /// An error is a request that makes no sense.  That there is no way is a result.
    tl::expected<RESULT, wxString> Route( const CONNECTION& aConnection );

    /// @param aItems are footprints, tracks, arcs and vias.
    tl::expected<RESULT, wxString> Drag( const std::vector<BOARD_ITEM*>& aItems, const VECTOR2I& aOffset );

    /**
     * Lay the connections of some nets anew, each by itself, where that makes them shorter.
     *
     * @return what came of it; length and vias are how much more there are than before, of all nets.
     */
    tl::expected<RESULT, wxString> Shorten( const std::vector<NETINFO_ITEM*>& aNets, const LSET& aLayers );

private:
    struct SINGLETON;

    /// Where the router may start, and where it may arrive
    struct PLAN
    {
        struct START
        {
            PNS::ITEM*          item;
            ROUTE_SEARCH::POINT point;
        };

        std::vector<START>  starts;
        ROUTE_SEARCH::GOALS goals;
    };

    /// What a branch of the world would change
    struct CHANGES
    {
        double                       length = 0;    ///< of the net that is routed
        double                       cost = 0;      ///< tracks and vias of all nets, as length
        std::vector<PNS::ITEM*>      collisions;
        std::vector<PNS::NET_HANDLE> parted;        ///< nets in more pieces than before
        wxString                     violation;     ///< of a rule the router does not know, or of another's commit
        VECTOR2I                     violationAt;
    };

    /// How closely the router is led along the path.  Loosely gives nicer tracks, closely finds the way more often.
    enum class LEAD
    {
        ENDS,       ///< only to vias and the end
        CORNERS,    ///< by every corner
        PINNED      ///< and what is laid so far is fixed at every corner
    };

    std::optional<wxString> syncWorld();

    /// Lock what other clients' commits hold.
    void lockHeld();

    bool isHeld( const BOARD_ITEM* aItem ) const;

    /// The design rule a track, arc or via breaks by itself (width, size, ring, place), of those the router leaves to others
    std::optional<wxString> violationOf( const PNS::ITEM& aItem ) const;

    /// Add the areas where the rules allow no such track or via.
    void addForbidden( ROUTE_SEARCH::SPEC& aSpec ) const;

    /// Lock the tracks that take the place of locked ones between the same ends.  True if there are any.
    bool keepLocks( PNS::NODE* aNode ) const;

    /// What a person sees at a glance after a move: parts that overlap or are off the board
    wxString remarksOn( const std::vector<BOARD_ITEM*>& aMoved ) const;

    /**
     * Pin what touches its net without a joint of the router's: a via or the end of a track in the middle of another
     * track, a track that ends beside the center of a via.  Shoved, they would come apart, as the router doesn't know that
     * they are connected.
     */
    void lockLooseContacts();

    /// The filled copper of a net, without teardrops
    std::vector<NET_COPPER::ISLAND> islandsOf( const NETINFO_ITEM* aNet ) const;

    static wxString partedMessage( const CHANGES& aChanges );
    wxString        cutMessage( const std::set<NETINFO_ITEM*>& aNets ) const;
    RESULT          refusal( const std::set<NETINFO_ITEM*>& aNets ) const;
    static void     addRemark( const wxString& aRemark, RESULT& aResult );
    wxString        fillsRemark() const;
    wxString        timeRemark() const;

    /// The nets whose filled zones may come apart by a branch.
    std::set<NETINFO_ITEM*> suspects( PNS::NODE* aNode );

    /// Make such a contact a joint, where a new via landed on a track of its net.
    void splitUnderVias( PNS::NODE* aNode ) const;

    std::optional<wxString> resolveNet( const CONNECTION& aConnection );
    std::optional<wxString> resolveSizes( const CONNECTION& aConnection, const VECTOR2I& aPos );
    tl::expected<PLAN, wxString> makePlan( const CONNECTION& aConnection, bool& aAlreadyConnected );

    /// Fails if the position is not on the member
    static bool addGoal( PLAN& aPlan, const NET_COPPER& aCopper, int aMember, const std::optional<VECTOR2I>& aPosition );

    std::vector<PNS::ITEM*> itemsAt( const VECTOR2I& aPos ) const;
    PNS::ITEM* addAnchor( const VECTOR2I& aPos, int aLayer );

    /// Widths and sizes from m_sizes
    ROUTE_SEARCH::SPEC searchSpec( bool aVias ) const;

    struct AREAS
    {
        BOX2I nearby;     ///< around the start, the goal nearest to it and the waypoints
        BOX2I board;
    };

    AREAS searchAreas( const PLAN& aPlan, const std::vector<WAYPOINT>& aWaypoints ) const;

    /// The place on the goals that is nearest to a point; the point itself if there are but fills
    static VECTOR2I nearestGoal( const PLAN& aPlan, const VECTOR2I& aPos );

    ROUTE_SEARCH::RESULT findPath( const ROUTE_SEARCH& aSearch, const PLAN& aPlan,
                                   const std::vector<WAYPOINT>& aWaypoints, bool aShove ) const;

    /// Lay the path, up to but not including the commit into the world. On failure sets where in aResult.
    std::optional<CHANGES> follow( const std::vector<ROUTE_SEARCH::POINT>& aPath, const PLAN& aPlan, LEAD aLead,
                                   RESULT& aResult );

    /**
     * Lay m_net by a plan, in several ways until one works, and commit it into the world.  The board stays as it is.
     *
     * @param aLimit is what it may cost at most, as in CHANGES.
     */
    RESULT lay( const PLAN& aPlan, const std::vector<WAYPOINT>& aWaypoints, bool aVias,
                double aLimit = std::numeric_limits<double>::max() );

    CHANGES changesOf( PNS::NODE* aNode ) const;
    void    addObstacle( const PNS::ITEM* aItem, RESULT& aResult ) const;
    void    blockersBetween( const VECTOR2I& aFrom, const VECTOR2I& aTo, int aLayer, RESULT& aResult ) const;

    PCB_LAYER_ID boardLayer( int aLayer ) const;

    // Taking up tracks, in api_router_rip.cpp

    /// Items taken out of the world
    typedef std::vector<std::unique_ptr<PNS::ITEM>> TAKEN;

    /// Pads and islands of fill that hang together
    typedef std::vector<std::vector<NET_COPPER::KEY>> PROMISE;

    /// Not locked, grouped, one of a differential pair or of a net with a length to keep
    bool mayTakeUp( const PNS::ITEM* aItem );

    /// All tracks and vias from one junction, pad or plane to the next
    std::vector<PNS::ITEM*> connectionOf( PNS::ITEM* aItem );

    TAKEN takeUp( const std::vector<PNS::ITEM*>& aItems );
    void  putBack( TAKEN& aTaken );

    static PROMISE promiseOf( const NET_COPPER& aCopper );

    /// How many connections it takes to keep a promise
    static int broken( const PROMISE& aPromise, const NET_COPPER& aCopper );

    /// How to join two parts of what should hang together; none if everything does.  Fails if both parts are fills.
    static tl::expected<std::optional<PLAN>, wxString> rejoin( const PROMISE& aPromise, const NET_COPPER& aCopper,
                                                               const std::map<int, PNS::SIZES_SETTINGS>& aSizes );

    /// Set m_net and m_sizes to lay a connection again as it was.
    bool resizeAs( NETINFO_ITEM* aNet, const std::vector<PNS::ITEM*>& aItems, const LSET& aLayers );

    /// Whether the client's time is up; noted, as what isn't tried for that reason may change the result.
    bool isLate();

    /// Take up the connection of an item, if it may be and can be laid again, and note it for that.
    bool ripUp( PNS::ITEM* aItem );

    /// Rip up what is in the way of a connection that found none.  False if that won't help.
    bool makeRoom( const PLAN& aPlan, const std::vector<WAYPOINT>& aWaypoints, bool aVias );

    /// Lay what was ripped up, ripping up more where needed.
    bool layRipped();

    /// Remove the vias at m_loosened that lead nowhere any more, as the track on their other side was laid elsewhere.
    void dropIdleVias();

private:
    /// What a via counts for next to the length of tracks, when two ways to lay something are compared
    static constexpr int VIA_WORTH = 500'000;

    BOARD*                                   m_board;
    BOARD_COMMIT*                            m_commit;
    std::unique_ptr<API_ROUTER_IFACE>        m_iface;
    std::unique_ptr<PNS::ROUTING_SETTINGS>   m_settings;
    std::unique_ptr<SINGLETON>               m_singleton;
    std::vector<std::unique_ptr<PCB_SHAPE>>  m_anchors;   ///< parents of the world's stand-ins for bare points
    std::unique_ptr<PNS::ROUTER>             m_router;
    PLANE_CHECK                              m_planes;
    int                                      m_followed = 0;       ///< how often the router was led along a path
    bool                                     m_wasLate = false;
    std::optional<std::chrono::steady_clock::time_point> m_deadline;       ///< when to give up
    bool                                     m_outdated = false;   ///< fills near what was laid are old

    NETINFO_ITEM*                      m_net = nullptr;
    std::map<int, PNS::SIZES_SETTINGS> m_sizes;           ///< by layer, for each that may be used

    /// A net with connections ripped up
    struct DEBT
    {
        PROMISE                            promise;
        std::map<int, PNS::SIZES_SETTINGS> sizes;         ///< of the connection last ripped up
    };

    std::map<NETINFO_ITEM*, DEBT>    m_debts;
    std::deque<NETINFO_ITEM*>        m_queue;             ///< of the nets in m_debts
    std::vector<RIPPED>              m_ripped;
    std::map<PNS::NET_HANDLE, int>   m_ripCount;
    std::set<const PNS::ITEM*>       m_staying;           ///< loops and the like, which nothing would lay again
    std::map<PNS::NET_HANDLE, bool>  m_fixedNets;         ///< of mayTakeUp()
    LSET                             m_layers;            ///< to lay them on again
    std::vector<VECTOR2I>            m_loosened;          ///< ends of what was taken up

    std::set<const EDA_ITEM*>        m_held;              ///< by other clients' commits
};

#endif
