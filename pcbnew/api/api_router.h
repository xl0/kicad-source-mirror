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

#include <memory>
#include <optional>
#include <vector>

#include <import_export.h>
#include <kiid.h>
#include <layer_ids.h>
#include <lset.h>
#include <tl/expected.hpp>

#include <api/board/board_routing.pb.h>
#include <api/route_search.h>
#include <router/pns_node.h>
#include <router/pns_sizes_settings.h>
#include <router/time_limit.h>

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
    };

    struct RESULT
    {
        kiapi::board::commands::RouteStatus status = kiapi::board::commands::RTS_UNKNOWN;
        wxString                            message;

        // If it worked.  The items are the commit's.
        NETINFO_ITEM*            net = nullptr; ///< the one routed
        std::vector<BOARD_ITEM*> created;
        std::vector<BOARD_ITEM*> updated;       ///< of any net, footprints too
        std::vector<KIID>        removed;
        double                   length = 0;    ///< of the net's tracks: how much more there is than before
        int                      vias = 0;      ///< likewise

        // If it did not
        VECTOR2I     reached;
        VECTOR2I     wanted;                    ///< the point on the path it could not get to
        PCB_LAYER_ID reachedLayer = UNDEFINED_LAYER;
        double       remaining = 0;

        std::vector<KIID> obstacles;
    };

    API_ROUTER( BOARD* aBoard, BOARD_COMMIT* aCommit, PNS::PNS_MODE aMode );
    ~API_ROUTER();

    /// An error is a request that makes no sense.  That there is no way is a result.
    tl::expected<RESULT, wxString> Route( const CONNECTION& aConnection );

    /// @param aItems are footprints, tracks, arcs and vias.
    tl::expected<RESULT, wxString> Drag( const std::vector<BOARD_ITEM*>& aItems, const VECTOR2I& aOffset );

private:
    struct SINGLETON;

    /// Where the router starts, and where it may arrive
    struct PLAN
    {
        VECTOR2I            start;
        PNS::ITEM*          startItem = nullptr;
        std::vector<int>    startLayers;
        ROUTE_SEARCH::GOALS goals;
    };

    /// What a branch of the world would change
    struct CHANGES
    {
        double                  length = 0;
        int                     vias = 0;
        std::vector<PNS::ITEM*> collisions;
        std::vector<PNS::NET_HANDLE> parted;    ///< nets in more pieces than before
    };

    /// How closely the router is led along the path.  Loosely gives nicer tracks, closely finds the way more often.
    enum class LEAD
    {
        ENDS,       ///< only to vias and the end
        CORNERS,    ///< by every corner
        PINNED      ///< and what is laid so far is fixed at every corner
    };

    std::optional<wxString> syncWorld();

    /**
     * Pin what touches its net without a joint of the router's: a via or the end of a track in the middle of another
     * track, a track that ends beside the center of a via.  Shoved, they would come apart, as the router doesn't know that
     * they are connected.
     */
    void lockLooseContacts();

    /// How many pieces the tracks, vias and pads of a net are in, zones left out
    static int pieces( PNS::NODE* aNode, PNS::NET_HANDLE aNet );

    static wxString partedMessage( const CHANGES& aChanges );

    /// Make such a contact a joint, where a new via landed on a track of its net.
    void splitUnderVias( PNS::NODE* aNode ) const;

    std::optional<wxString> resolveNet( const CONNECTION& aConnection );
    std::optional<wxString> resolveSizes( const CONNECTION& aConnection, const VECTOR2I& aPos );
    tl::expected<PLAN, wxString> makePlan( const CONNECTION& aConnection, bool& aAlreadyConnected );

    std::vector<PNS::ITEM*> itemsAt( const VECTOR2I& aPos ) const;
    PNS::ITEM* addAnchor( const VECTOR2I& aPos, int aLayer );

    ROUTE_SEARCH::RESULT findPath( const ROUTE_SEARCH& aSearch, const PLAN& aPlan,
                                   const std::vector<WAYPOINT>& aWaypoints, bool aShove ) const;

    /// Lay the path, up to but not including the commit into the world. On failure sets where in aResult.
    std::optional<CHANGES> follow( const std::vector<ROUTE_SEARCH::POINT>& aPath, const PLAN& aPlan, LEAD aLead,
                                   RESULT& aResult );

    CHANGES changesOf( PNS::NODE* aNode ) const;
    void    addObstacle( const PNS::ITEM* aItem, RESULT& aResult ) const;
    void    blockersBetween( const VECTOR2I& aFrom, const VECTOR2I& aTo, int aLayer, RESULT& aResult ) const;

    PCB_LAYER_ID boardLayer( int aLayer ) const;

private:
    BOARD*                                   m_board;
    BOARD_COMMIT*                            m_commit;
    std::unique_ptr<API_ROUTER_IFACE>        m_iface;
    std::unique_ptr<PNS::ROUTING_SETTINGS>   m_settings;
    std::unique_ptr<SINGLETON>               m_singleton;
    std::vector<std::unique_ptr<PCB_SHAPE>>  m_anchors;   ///< parents of the world's stand-ins for bare points
    std::unique_ptr<PNS::ROUTER>             m_router;

    NETINFO_ITEM*                      m_net = nullptr;
    std::map<int, PNS::SIZES_SETTINGS> m_sizes;           ///< by layer, for each that may be used
    PNS::TIME_LIMIT                    m_deadline{ 15000 }; ///< for the router to finish a way it is on
};

#endif
