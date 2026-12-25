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
#include <functional>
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
#include <api/pair_search.h>
#include <api/plane_check.h>
#include <api/route_search.h>
#include <router/pns_meander.h>
#include <router/pns_node.h>
#include <router/pns_segment.h>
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
        double                maxSeconds;       ///< then it is given up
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

    // Differential pairs, in api_router_pair.cpp

    /// Where a pair begins or ends.  At least one of item and position is given.
    struct PAIR_END
    {
        BOARD_CONNECTED_ITEM*   item = nullptr;     ///< of either net: a pad, a via, or a track with a loose end
        BOARD_CONNECTED_ITEM*   partner = nullptr;  ///< of the other net; none: the one next to it
        std::optional<VECTOR2I> position;           ///< of the middle; with a track, which of its ends
        PCB_LAYER_ID            layer = UNDEFINED_LAYER;    ///< of a position in the open
    };

    struct PAIR
    {
        PAIR_END              start;
        PAIR_END              end;
        NETINFO_ITEM*         net = nullptr;    ///< either, if no end has an item
        LSET                  layers;
        std::vector<WAYPOINT> waypoints;
        bool                  vias = true;
        bool                  ignoreZones = false;      ///< the client looks after them itself
        double                maxSeconds;
    };

    struct PAIR_RESULT : RESULT
    {
        // Positive and negative
        NETINFO_ITEM* nets[2] = { nullptr, nullptr };
        double        lengths[2] = { 0, 0 };        ///< of what was laid

        double                uncoupled = 0;        ///< the longer one of what the two have not beside each other
        std::optional<int>    maxUncoupled;         ///< by the design rules
        std::optional<int>    maxSkew;
        std::optional<double> netSkew;              ///< of the whole nets, if they are complete
    };

    tl::expected<PAIR_RESULT, wxString> RoutePair( const PAIR& aPair );

    /// @param aItems are footprints, tracks, arcs and vias.
    tl::expected<RESULT, wxString> Drag( const std::vector<BOARD_ITEM*>& aItems, const VECTOR2I& aOffset,
                                         double aMaxSeconds );

    /// How much of the time went into judging what the request does to the zones
    double SecondsJudging() const { return m_planes->SecondsSpent(); }

    /**
     * Lay the connections of some nets anew, each by itself, where that makes them shorter, until the time is up.
     *
     * The zones are judged for all nets at once.  If that shows harm, it is tried again from the start with half of
     * them, and so on; the connections of a net that does harm by itself are judged one by one.
     *
     * @return what came of it; length and vias are how much more there are than before, of all nets.
     */
    tl::expected<RESULT, wxString> Shorten( const std::vector<NETINFO_ITEM*>& aNets, const LSET& aLayers, double aMaxSeconds );

    // Lengths, in api_router_length.cpp

    /// How long a net is, all branches together, and what the design rules ask for
    struct LENGTH
    {
        int64_t            tracks = 0;
        int64_t            vias = 0;            ///< their height, between the layers they are used for
        int64_t            padToDie = 0;
        int                viaCount = 0;
        int                padCount = 0;
        bool               isWhole = false;     ///< whether its pads are connected
        MINOPTMAX<int>     allowed;
        std::optional<int> maxSkew;
        bool               isTimed = false;     ///< there are rules about the delay, which are not among these

        int64_t Total() const { return tracks + vias + padToDie; }
    };

    tl::expected<std::vector<LENGTH>, wxString> Lengths( const std::vector<NETINFO_ITEM*>& aNets );

    struct MATCH
    {
        std::vector<std::vector<NETINFO_ITEM*>> paths;      ///< each of nets in a row, whose lengths add up
        std::optional<int64_t>                  target;     ///< none: the longest
        bool                                    hasTolerance = false;
        int                                     tolerance = 0;
        LSET                                    layers;     ///< for meanders; none: any
        PNS::MEANDER_SETTINGS                   settings;
        double                                  maxSeconds;
    };

    struct MATCHED
    {
        kiapi::board::commands::LengthMatchStatus status = kiapi::board::commands::LMS_UNKNOWN;
        wxString                                  message;
        int64_t                                   before = 0;
        int64_t                                   after = 0;
        std::vector<KIID>                         obstacles;
    };

    struct MATCH_RESULT : RESULT
    {
        std::vector<MATCHED> paths;
        int64_t              target = 0;
        int                  tolerance = 0;
        bool                 isTimed = false;
    };

    /// Draw out the shorter ones with meanders, each all the way or not at all.
    tl::expected<MATCH_RESULT, wxString> Match( MATCH aMatch );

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
        wxString                     violation;     ///< of a rule the router does not know
        VECTOR2I                     violationAt;
        bool                         offLimits = false;   ///< whether it would change what must not be touched
    };

    /// How closely the router is led along the path.  Loosely gives nicer tracks, closely finds the way more often.
    enum class LEAD
    {
        ENDS,       ///< only to vias and the end
        CORNERS,    ///< by every corner
        PINNED      ///< and what is laid so far is fixed at every corner
    };

    std::optional<wxString> syncWorld();

    /// Why an item is to be left alone, the strongest reason first
    enum class HANDS_OFF
    {
        HELD,       ///< another client's commit has it: never touched, whatever the mode
        LOCKED,     ///< not pushed aside; but it may follow a part that is dragged
        GROUPED,    ///< from here on it may be pushed aside, but not taken up: whoever groups tracks, or draws a tuning
                    ///< pattern, wants them where they are
        BLIND,      ///< a via that would come back as a through via
        PAIR,       ///< one of a differential pair
        TUNED,      ///< of a net with a rule for its length
        NO          ///< it may be taken up and laid anew
    };

    /// The one place that decides what a request may do to tracks, vias and parts that are not its own
    HANDS_OFF handsOff( const PNS::ITEM* aItem );

    /// Whether another client's commit has an item or the footprint it is part of
    bool isHeld( const BOARD_ITEM* aItem ) const;

    /// Lock what must not be pushed aside.
    void lockHandsOff();

    /// The design rule a track, arc or via breaks by itself (width, size, ring, place), of those the router leaves to others
    std::optional<wxString> violationOf( const PNS::ITEM& aItem ) const;

    /// Design rules, each with the name of an area where it allows no such pair; empty: outside of the areas it allows it in
    typedef std::set<std::pair<wxString, wxString>> CLOSED;

    /// Add the areas where the rules allow no such track or via.
    /// @param aToPair is given for a pair, whose gap counts too, and gets what closes areas to it.
    void addForbidden( ROUTE_SEARCH::SPEC& aSpec, CLOSED* aToPair = nullptr ) const;

    /// Lock the tracks that take the place of locked ones between the same ends.  True if there are any.
    bool keepLocks( PNS::NODE* aNode ) const;

    /// What a person sees at a glance after a move: parts that overlap or are off the board
    wxString remarksOn( const std::vector<BOARD_ITEM*>& aMoved ) const;

    /**
     * Pin what is connected to its net but by copper that touches, without a joint of the router's: a via or the end of
     * a track in the middle of another track, a track that ends beside the center of a via or grazes a pad.  Shoved,
     * they would come apart, as the router doesn't know that they are connected.
     */
    void lockLooseContacts();

    /// The filled copper of a net, without teardrops
    std::vector<NET_COPPER::ISLAND> islandsOf( const NETINFO_ITEM* aNet ) const;

    static wxString partedMessage( const CHANGES& aChanges );
    wxString        harmMessage( const PLANE_CHECK::HARM& aHarm ) const;
    RESULT          refusal( const PLANE_CHECK::HARM& aHarm ) const;
    static void     addRemark( const wxString& aRemark, RESULT& aResult );
    wxString        timeRemark() const;

    /**
     * What the request does to the nets if it ends with this branch, or the world as it is: compared with the board as
     * the request found it, however many steps there were.  The last check of every result, to be made before the branch
     * is committed, and after several commits once more on the world.
     *
     * @return without the nets that are still to be laid again, see m_debts.
     */
    PLANE_CHECK::HARM harmDone( PNS::NODE* aNode, const PLANE_CHECK::MOVE& aMove = {} );

    /// Whether to refuse what harms zones: a net that comes apart always, starved pads only if a trial has shown them.
    bool isForbidden( const PLANE_CHECK::HARM& aHarm ) const;

    /// Make such a contact a joint, where a new via landed on a track of its net.
    void splitUnderVias( PNS::NODE* aNode ) const;

    std::optional<wxString> resolveNet( const CONNECTION& aConnection );
    std::optional<wxString> resolveSizes( const CONNECTION& aConnection, const VECTOR2I& aPos );
    tl::expected<PLAN, wxString> makePlan( const CONNECTION& aConnection, bool& aAlreadyConnected );

    /// Fails if the position is not on the member
    bool addGoal( PLAN& aPlan, const NET_COPPER& aCopper, int aMember, const std::optional<VECTOR2I>& aPosition );

    std::vector<PNS::ITEM*> itemsAt( const VECTOR2I& aPos ) const;
    PNS::ITEM* addAnchor( const VECTOR2I& aPos, int aLayer );

    /// Widths and sizes from m_sizes
    /// @param aToPair as with addForbidden()
    ROUTE_SEARCH::SPEC searchSpec( bool aVias, CLOSED* aToPair = nullptr ) const;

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

    CHANGES changesOf( PNS::NODE* aNode );
    void    addObstacle( const PNS::ITEM* aItem, RESULT& aResult ) const;
    void    blockersBetween( const VECTOR2I& aFrom, const VECTOR2I& aTo, int aLayer, RESULT& aResult ) const;

    PCB_LAYER_ID boardLayer( int aLayer ) const;

    // Differential pairs, in api_router_pair.cpp

    /// An end, and what the world has there for P and N: nothing in the open
    struct PAIR_PLACE
    {
        PAIR_SEARCH::PLACE place;
        PNS::ITEM*         items[2] = { nullptr, nullptr };
    };

    /// @param aNets are P and N.
    tl::expected<PAIR_PLACE, wxString> resolvePairEnd( const PAIR_END& aEnd, NETINFO_ITEM* const aNets[2] ) const;

    /// The ends of a net's tracks that nothing is connected to, or both ends of one track, as places to go on from
    std::vector<std::pair<PNS::ITEM*, PAIR_SEARCH::PAD>> looseEnds( const std::vector<PNS::ITEM*>& aTracks ) const;

    /// Openings in the solder mask over an outer layer, but for those at the pair's own pads: solder would join the two.
    std::vector<SHAPE_POLY_SET> maskOpenings( PCB_LAYER_ID aLayer, const PAIR_PLACE aEnds[2],
                                              NETINFO_ITEM* const aNets[2] ) const;

    /// Bring width and gap of the pair into what the design rules allow at a place, which the net class may not know.
    void fitPairToRules( const VECTOR2I& aPos );

    /// The design rule that two tracks of the pair side by side break with this gap
    std::optional<wxString> gapViolation( const SEG& aTrack, const SEG& aOther, int aLayer, int aGap ) const;

    /// Search a way for the pair between two places, on a grid of aStep.
    /// @param aAvoid are places to keep away from if possible, and how far.
    /// @param aEscapes is whether to try vias right at the pads, too.
    /// @param aViolation is set to a rule that ways were dropped for, and aClosed to what the rules keep the pair out of.
    PAIR_SEARCH::RESULT findPair( const PAIR& aPair, const PAIR_PLACE aEnds[2], const PAIR_RESULT& aLimits,
                                  const std::vector<std::pair<ROUTE_SEARCH::POINT, int>>& aAvoid, int aStep, int aMaxLeg,
                                  bool aEscapes, wxString& aViolation, CLOSED& aClosed );

    /// A branch of the router's world with the pair that was found
    PNS::NODE* branchWith( const PAIR_SEARCH::RESULT& aFound, NETINFO_ITEM* const aNets[2] );

    // Lengths, in api_router_length.cpp

    /// Part of a straight track, drawn out
    struct MEANDER
    {
        NETINFO_ITEM*         net;
        int                   layer;
        int                   width;
        VECTOR2I              start;            ///< on the track
        VECTOR2I              end;
        SHAPE_LINE_CHAIN      chain;            ///< from start to end
        PNS::MEANDER_SETTINGS settings;
        int64_t               need = 0;         ///< how much longer it should make the net
        int64_t               gain = 0;         ///< and how much it does
        long long             pathLength = 0;   ///< of the net from pad to pad with it, as the placer measures
    };

    LENGTH lengthOf( NETINFO_ITEM* aNet ) const;

    /**
     * Straight tracks of a net that may be drawn out, the longest first.
     *
     * @param aOffLimits is set if there are others that must stay as they are.
     */
    std::vector<PNS::SEGMENT*> meanderBases( NETINFO_ITEM* aNet, const MATCH& aMatch, bool& aOffLimits );

    /**
     * Draw out a part of a track by at most aNeed.
     *
     * @param aAccept has the last word on the branch with the meander, which is then committed; if null, it is but tried.
     * @return none if that gains less than aEnough, or does not fit.
     */
    std::optional<MEANDER> meander( PNS::SEGMENT* aBase, const VECTOR2I& aStart, const VECTOR2I& aEnd,
                                    PNS::MEANDER_SIDE aSide, int64_t aNeed, int64_t aEnough, const MATCH& aMatch,
                                    const std::vector<MEANDER>& aPlanned,
                                    const std::function<bool( PNS::NODE* )>& aAccept );

    /// The shortest part of a track that gains all of aNeed but aSlack, or without that the one that gains most
    std::optional<MEANDER> bestMeander( PNS::SEGMENT* aBase, int64_t aNeed, std::optional<int64_t> aSlack,
                                        const MATCH& aMatch, const std::vector<MEANDER>& aPlanned );

    /// What it takes to draw out nets in a row by aNeed, or as much of it as there is room for.
    /// A way that lacks no more than aSlack will do.
    std::vector<MEANDER> planMeanders( const std::vector<NETINFO_ITEM*>& aNets, int64_t aNeed, int64_t aSlack,
                                       const MATCH& aMatch, bool& aOffLimits );

    /**
     * Match the paths in this order, and commit the meanders into the world.
     *
     * @param aCareful is whether to judge what each meander does to the zones, and to leave out what does harm.
     */
    std::vector<MATCHED> matchInOrder( const MATCH& aMatch, const std::vector<int>& aOrder, bool aCareful,
                                       int64_t& aTarget, std::vector<MEANDER>& aMeanders );

    // Taking up tracks, in api_router_rip.cpp

    /// Items taken out of the world
    typedef std::vector<std::unique_ptr<PNS::ITEM>> TAKEN;

    /// Pads and islands of fill that hang together
    typedef std::vector<std::vector<NET_COPPER::KEY>> PROMISE;

    /// A track, arc or via that nothing speaks for leaving where it is
    bool mayTakeUp( const PNS::ITEM* aItem );

    /// Of one width without arcs, with vias of one size, so that it comes back the same if it is laid anew
    static bool isPlain( const std::vector<PNS::ITEM*>& aConnection );

    /// All tracks and vias from one junction, pad or plane to the next; none if a part of them is to stay
    std::vector<PNS::ITEM*> connectionOf( PNS::ITEM* aItem );

    static void addTo( PNS::NODE* aNode, std::unique_ptr<PNS::ITEM> aItem );

    /// Make m_start of the world as it is now.
    void rememberStart();

    /// A branch of m_start with the tracks and vias of the world, or of a branch of it
    std::unique_ptr<PNS::NODE> sinceStart( PNS::NODE* aNode ) const;

    TAKEN takeUp( const std::vector<PNS::ITEM*>& aItems );
    void  putBack( TAKEN& aTaken );

    static PROMISE promiseOf( const NET_COPPER& aCopper );

    /// How many connections it takes to keep a promise
    static int broken( const PROMISE& aPromise, const NET_COPPER& aCopper );

    /// How to join two parts of what should hang together; none if everything does.  Fails if both parts are fills.
    tl::expected<std::optional<PLAN>, wxString> rejoin( const PROMISE& aPromise, const NET_COPPER& aCopper,
                                                        const std::map<int, PNS::SIZES_SETTINGS>& aSizes );

    /// Set m_net and m_sizes to lay a plain connection again as it was.
    bool resizeAs( NETINFO_ITEM* aNet, const std::vector<PNS::ITEM*>& aItems, const LSET& aLayers );

    void   startClock( double aSeconds );
    double secondsLeft() const;

    /// What to tell the client if there is no time to judge what the request does to the zones
    std::optional<wxString> tooSlowToJudge( int aFills = 1 ) const;

    /// How much time the client should give instead.  Who does so gets an answer, after one or two repeats.
    int      secondsNeeded() const;
    wxString timeAdvice() const;

    /// Whether the client's time is up; noted, as what isn't tried for that reason may change the result.
    bool isLate();

    /// Take up the connection of an item, if it may be and can be laid again, and note it for that.
    bool ripUp( PNS::ITEM* aItem );

    /// Rip up what is in the way of a connection that found none.  False if that won't help.
    bool makeRoom( const PLAN& aPlan, const std::vector<WAYPOINT>& aWaypoints, bool aVias );

    /// Lay what was ripped up, ripping up more where needed.
    bool layRipped();

    /**
     * One try of Shorten(): lay the connections of some nets anew, up to the router's deadline, but stage nothing.
     *
     * @param aCareful is a net to judge connection by connection, or null.
     * @return what it does to the zones.
     */
    tl::expected<PLANE_CHECK::HARM, wxString> shorten( const std::vector<NETINFO_ITEM*>& aNets, const LSET& aLayers,
                                                       const NETINFO_ITEM* aCareful, RESULT& aResult );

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
    std::unique_ptr<PNS::NODE>               m_start;     ///< a copy of the world as the request found it, made when
                                                          ///< something is taken up; till then nothing is committed
    std::shared_ptr<PLANE_CHECK>             m_planes;    ///< shared by the tries of Shorten()
    std::vector<const BOARD_COMMIT*>         m_others;
    double                                   m_maxSeconds = 0;
    int                                      m_mostFills = 4;     ///< it may take to judge the request, if there is harm:
                                                                  ///< as it was before, laid, and for two other ways
    std::chrono::steady_clock::time_point    m_end;       ///< when the client's time is up; the router's may be sooner
    bool                                     m_judgeLater = false;    ///< lay() leaves the zones to its caller
    int                                      m_followed = 0;       ///< how often the router was led along a path
    bool                                     m_wasLate = false;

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
    std::map<PNS::NET_HANDLE, HANDS_OFF> m_netsHandsOff;  ///< PAIR, TUNED or NO, looked up already
    LSET                             m_layers;            ///< to lay them on again
    bool                             m_relaying = false;  ///< laying anew what was taken up, not what the client asked for
    std::vector<VECTOR2I>            m_loosened;          ///< ends of what was taken up
    std::vector<MEANDER>             m_harmful;           ///< that would harm the zones: none at their tracks again

    std::set<const EDA_ITEM*>        m_held;              ///< by other clients' commits
};

#endif
