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

#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

#include <geometry/shape_poly_set.h>
#include <layer_ids.h>
#include <router/pns_node.h>

class API_ROUTER_IFACE;
class BOARD;
class BOARD_COMMIT;
class BOARD_ITEM;
class NETINFO_ITEM;
class ZONE;

/**
 * Whether filled zones would still join what they join, were they filled again around what the router has laid.
 *
 * The router does not know the zones' fills; it lays its tracks right through them.
 */
class PLANE_CHECK
{
public:
    /// How many corners the board's fills may have together for Refill(): about what takes a second.  Tests lower it.
    inline static int s_maxCorners = 60'000;

    struct VERDICT
    {
        std::set<NETINFO_ITEM*> nets;               ///< whose pads may come apart
        bool                    outdated = false;   ///< fills looked at are older than tracks or pads near them
    };

    /// @param aCommit is the client's, to skip zones it removes.
    PLANE_CHECK( BOARD* aBoard, BOARD_COMMIT* aCommit, const API_ROUTER_IFACE* aIface );

    /**
     * Take the clearances around the new items out of the fills as they are, and around older ones they don't know yet.
     *
     * Errs on the side of caution.
     *
     * @return which nets may come apart by the step from the world to the branch.
     */
    VERDICT Suspects( PNS::NODE* aWorld, PNS::NODE* aNode ) const;

    /// Whether the board is small enough for Refill().  By its size and not by the time it takes, so that the answer is
    /// the same each time.
    bool CanRefill() const;

    /**
     * Fill a copy of the board, with the tracks as in the branch.
     *
     * @return those of aNets whose pads do come apart.
     */
    std::set<NETINFO_ITEM*> Refill( PNS::NODE* aWorld, PNS::NODE* aNode, const std::set<NETINFO_ITEM*>& aNets ) const;

private:
    /// A piece of copper on one layer
    struct PIECE
    {
        SHAPE_POLY_SET shape;
        PCB_LAYER_ID   layer;
        const ZONE*    zone;
    };

    /// Pads by what does not change when they move, in sets that hang together
    typedef std::map<std::pair<const void*, int>, int> PARTITION;

    PARTITION partitionOf( PNS::NODE* aNode, NETINFO_ITEM* aNet, const std::vector<PIECE>& aPieces ) const;

    static void addPieces( const SHAPE_POLY_SET& aFill, PCB_LAYER_ID aLayer, const ZONE* aZone,
                           std::vector<PIECE>& aPieces );

    static std::vector<PIECE> piecesOf( const std::vector<ZONE*>& aZones, int aNetCode );

    static bool isParted( const PARTITION& aBefore, const PARTITION& aAfter );

    /// Zones that are filled with a net's copper, teardrops aside
    std::vector<ZONE*> filledZones() const;

    /// The clearance the filler keeps between a zone and an item of another net, or its hole
    int gapOf( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem, bool aHole ) const;

    /// Whether an item lies closer to a zone's fill than the filler would have left it
    bool isUnknownTo( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem ) const;

    /// What a zone's fill keeps clear of around an item of another net
    void addClearance( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem, SHAPE_POLY_SET& aHoles ) const;

    /// What is left of a fill without aHoles
    SHAPE_POLY_SET cut( const ZONE* aZone, PCB_LAYER_ID aLayer, const SHAPE_POLY_SET& aHoles, PNS::NODE* aNode ) const;

    /**
     * What is left of a net's fills at least.
     *
     * @param aNew are items the fills can't know.
     * @param aOld are items they may know.
     * @param aOthersGrow if tracks went away, and zones of other nets may take their place.
     * @param aOutdated is set if a fill doesn't know one of aOld.
     */
    std::vector<PIECE> estimate( NETINFO_ITEM* aNet, PNS::NODE* aNode, const std::vector<PNS::ITEM*>& aNew,
                                 const std::vector<PNS::ITEM*>& aOld, bool aOthersGrow, bool& aOutdated ) const;

    /// Fill the zones of a copy of the board that has the tracks of a branch
    std::map<NETINFO_ITEM*, PARTITION> fillCopy( PNS::NODE* aWorld, PNS::NODE* aNode,
                                                 const PNS::NODE::ITEM_VECTOR& aRemoved,
                                                 const PNS::NODE::ITEM_VECTOR& aAdded,
                                                 const std::set<NETINFO_ITEM*>& aNets ) const;

    BOARD*                  m_board;
    BOARD_COMMIT*           m_commit;
    const API_ROUTER_IFACE* m_iface;

    /// Clearances looked up already, by all of a track or via that a rule can ask for but its place
    typedef std::tuple<const ZONE*, PNS::NET_HANDLE, std::vector<int>> GAP_KEY;
    mutable std::map<GAP_KEY, int> m_gaps;
};

#endif
