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

#ifndef KICAD_PLANE_CHECK_H
#define KICAD_PLANE_CHECK_H

#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

#include <geometry/shape_poly_set.h>
#include <kiid.h>
#include <layer_ids.h>
#include <router/pns_node.h>

class API_ROUTER_IFACE;
class BOARD;
class BOARD_COMMIT;
class BOARD_ITEM;
class FOOTPRINT;
class NETINFO_ITEM;
class PAD;
class ZONE;

/**
 * Whether filled zones would still join what they join, were they filled again around what the router has laid.
 *
 * The router does not know the zones' fills; it lays its tracks right through them.
 */
class PLANE_CHECK
{
public:
    typedef std::chrono::steady_clock::time_point TIME;

    /// A pad's thermal relief: pad, zone and layer.  By id, to compare the board with a copy.
    typedef std::tuple<KIID, KIID, PCB_LAYER_ID> THERMAL;

    /// What a step does to the zones
    struct HARM
    {
        std::set<NETINFO_ITEM*> parted;     ///< nets whose pads come apart
        std::set<THERMAL>       starved;    ///< those left with fewer spokes than the rules ask for
        bool                    unknown = false;    ///< there was no time to find out

        bool IsNone() const { return parted.empty() && starved.empty() && !unknown; }
    };

    /// Footprints on their way.  Their pads may be in the router's branch already, the rest of them is not.
    struct MOVE
    {
        std::vector<const FOOTPRINT*> footprints;
        VECTOR2I                      offset;
    };

    /// @param aCommit is the client's, to skip zones it removes.
    PLANE_CHECK( BOARD* aBoard, BOARD_COMMIT* aCommit, const API_ROUTER_IFACE* aIface );

    /**
     * What the step from the world to the branch does to all nets: fills a copy of the board, with the tracks as in the
     * branch, and tests it as the DRC does.
     *
     * Takes as long as filling all zones does, the first time that harm is suspected twice that.  There is no quicker
     * way that is right: a single via can bring an island back that the filler had dropped, and that cut another zone.
     *
     * @param aWorld is the board to compare with: the same in all calls.
     * @param aEnd is when it has to be done: a fill that can't be is not started, one that isn't is broken off.
     */
    HARM Judge( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove, TIME aEnd );

    /// How long filling this board's zones should take: as the last time, but no more than a cautious guess by their
    /// size, as the machine may have been busy then; 0 without zones
    double SecondsPerFill() const;

    /// What the client is told: how long the last fill took, the least it takes if that was broken off
    double SecondsLastFill() const;

    /// Whether Judge() has filled the board to compare with, which it does but once
    bool KnowsBefore() const { return m_before.has_value(); }

    /// How long all of Judge() took so far
    double SecondsSpent() const { return m_secondsSpent; }

    /// How far from the middle of a starved pad a track has to pass to leave it its spokes
    int ReachOf( const THERMAL& aThermal, int aTrackWidth ) const;

    /// For tests: a fill takes no less than this, as on a large board
    static inline std::chrono::milliseconds s_leastPerFill{ 0 };

private:
    /// A piece of copper on one layer
    struct PIECE
    {
        SHAPE_POLY_SET                  shape;
        PCB_LAYER_ID                    layer;
        const ZONE*                     zone;
        std::shared_ptr<SHAPE_POLY_SET> fill;       ///< it is an outline of: triangulated but once for all of them
        int                             outline;
    };

    /// Pads by what does not change when they move, in sets that hang together
    typedef std::map<std::pair<const void*, int>, int> PARTITION;

    PARTITION partitionOf( PNS::NODE* aNode, NETINFO_ITEM* aNet, const std::vector<PIECE>& aPieces ) const;

    /// @param aFill has its holes cut open to the outside, as fills have.
    static void addPieces( const std::shared_ptr<SHAPE_POLY_SET>& aFill, PCB_LAYER_ID aLayer, const ZONE* aZone,
                           std::vector<PIECE>& aPieces );

    static std::vector<PIECE> piecesOf( const std::vector<ZONE*>& aZones, int aNetCode );

    static bool isParted( const PARTITION& aBefore, const PARTITION& aAfter );

    struct FILLED
    {
        /// Of all nets that have zones
        std::map<NETINFO_ITEM*, PARTITION> partitions;
        std::set<THERMAL>                  starved;
    };

    /// Fill the zones of a copy of the board that has the tracks of a branch.  None if that didn't end in time.
    std::optional<FILLED> fillCopy( PNS::NODE* aWorld, PNS::NODE* aNode, const PNS::NODE::ITEM_VECTOR& aRemoved,
                                    const PNS::NODE::ITEM_VECTOR& aAdded, const MOVE& aMove, TIME aEnd );

    /// The pads of a filled board that the DRC finds starved
    static std::set<THERMAL> starvedOf( BOARD& aBoard );

    BOARD*                  m_board;
    BOARD_COMMIT*           m_commit;
    const API_ROUTER_IFACE* m_iface;

    std::optional<FILLED> m_before;     ///< the board to compare with
    double                m_secondsSpent = 0;
};

#endif
