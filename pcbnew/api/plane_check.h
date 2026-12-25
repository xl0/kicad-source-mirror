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
    /// How many corners the board's fills may have together for Refill(): about what takes a second.  Tests lower it.
    inline static int s_maxCorners = 60'000;

    /// A pad's thermal relief: pad, zone and layer.  By id, to compare the board with a copy.
    typedef std::tuple<KIID, KIID, PCB_LAYER_ID> THERMAL;

    /// What a step does to the zones
    struct HARM
    {
        std::set<NETINFO_ITEM*> parted;     ///< nets whose pads come apart
        std::set<THERMAL>       starved;    ///< those left with fewer spokes than the rules ask for

        bool IsNone() const { return parted.empty() && starved.empty(); }
    };

    struct VERDICT
    {
        HARM harm;
        bool outdated = false;      ///< fills looked at are older than tracks or pads near them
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
     * Take the clearances around the new items out of the fills as they are, and around older ones they don't know yet.
     *
     * Errs on the side of caution.
     *
     * @return what may come of the step from the world to the branch.
     */
    VERDICT Suspects( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove ) const;

    /**
     * What the step from the world to the branch does to all nets, be there a reason for doubt or not: by Refill() if
     * the board is small enough, else by Suspects() and by the tracks.
     */
    VERDICT Judge( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove ) const;

    /// How far from the middle of a starved pad a track has to pass to leave it its spokes
    int ReachOf( const THERMAL& aThermal, int aTrackWidth ) const;

    /// Whether the board is small enough for Refill().  By its size and not by the time it takes, so that the answer is
    /// the same each time.
    bool CanRefill() const;

    /**
     * Fill a copy of the board, with the tracks as in the branch, and test it as the DRC does.
     *
     * @return what of aSuspected.parted does come true, and all pads that starve.
     */
    HARM Refill( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove, const HARM& aSuspected ) const;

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

    /// Zones that are filled with a net's copper, teardrops aside
    std::vector<ZONE*> filledZones() const;

    /// The clearance the filler keeps between a zone and a track or via of another net, or its hole
    int gapOf( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem, bool aHole ) const;

    /// The clearances the filler keeps around a pad's copper and its hole; negative for none
    struct PAD_GAPS
    {
        int copper = -1;
        int hole = -1;
    };

    PAD_GAPS gapsOf( const ZONE* aZone, PCB_LAYER_ID aLayer, const PAD* aPad ) const;

    /// What a zone's fill keeps clear of around a pad, where the router has it, and aMargin more
    void addPadClearance( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aSolid, int aMargin,
                          ERROR_LOC aErrorLoc, SHAPE_POLY_SET& aHoles ) const;

    /// Whether an item lies closer to a zone's fill than the filler would have left it
    bool isUnknownTo( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem ) const;

    /// Look up the pads that a zone's fill clearly knows, all at once: one by one takes ten times as long
    void findKnownPads( const ZONE* aZone, PCB_LAYER_ID aLayer, const std::vector<const PNS::ITEM*>& aSolids ) const;

    /**
     * What a zone's fill keeps clear of because of a footprint, besides its pads: graphics, text, edges, rule areas and
     * maybe the courtyard.
     *
     * @return each by itself.
     */
    std::vector<SHAPE_POLY_SET> clearancesOf( const ZONE* aZone, PCB_LAYER_ID aLayer, const FOOTPRINT* aFootprint ) const;

    /// Whether a fill reaches into what it should keep clear of
    bool isUnknownTo( const ZONE* aZone, PCB_LAYER_ID aLayer, const SHAPE_POLY_SET& aClearance ) const;

    /// What a zone's fill keeps clear of around an item of another net
    void addClearance( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem, SHAPE_POLY_SET& aHoles ) const;

    /**
     * What is left of a fill without aHoles.
     *
     * @param aStarved gets the pads that lose spokes and have fewer than they need then.
     */
    SHAPE_POLY_SET cut( const ZONE* aZone, PCB_LAYER_ID aLayer, const SHAPE_POLY_SET& aHoles, PNS::NODE* aNode,
                        std::set<THERMAL>& aStarved ) const;

    int thermalGapOf( const PAD* aPad, const ZONE* aZone, PCB_LAYER_ID aLayer ) const;

    /// Spokes that join a pad to a fill.  The DRC counts those to pieces that are not isolated: something in between.
    struct SPOKES
    {
        int all = 0;
        int fewest = 0;     ///< to one of the pieces they lead to
    };

    SPOKES spokesOf( const PAD* aPad, const ZONE* aZone, PCB_LAYER_ID aLayer, const SHAPE_POLY_SET& aFill ) const;

    /// How many the rules ask for
    int spokesNeeded( const PAD* aPad, const ZONE* aZone, PCB_LAYER_ID aLayer ) const;

    /**
     * What is left of a net's fills at least.
     *
     * @param aNew are items the fills can't know.
     * @param aOld are items they may know.
     * @param aMove are footprints to look at in their new place; all others may be known.
     * @param aOthersGrow whether zones of other nets that come first may take up all their outline, as where tracks
     *                    went away; by default if the fill is outdated.
     * @param aOutdated is set if a fill doesn't know one of aOld.
     * @param aStarved see cut().
     */
    std::vector<PIECE> estimate( NETINFO_ITEM* aNet, PNS::NODE* aNode, const std::vector<PNS::ITEM*>& aNew,
                                 const std::vector<PNS::ITEM*>& aOld, const MOVE& aMove,
                                 std::optional<bool> aOthersGrow, bool& aOutdated, std::set<THERMAL>& aStarved ) const;

    struct FILLED
    {
        std::map<NETINFO_ITEM*, PARTITION> partitions;
        std::set<THERMAL>                  starved;
    };

    /// Fill the zones of a copy of the board that has the tracks of a branch
    FILLED fillCopy( PNS::NODE* aWorld, PNS::NODE* aNode, const PNS::NODE::ITEM_VECTOR& aRemoved,
                     const PNS::NODE::ITEM_VECTOR& aAdded, const MOVE& aMove, const HARM& aSuspected ) const;

    /// The pads of a filled board that the DRC finds starved
    static std::set<THERMAL> starvedOf( BOARD& aBoard );

    BOARD*                  m_board;
    BOARD_COMMIT*           m_commit;
    const API_ROUTER_IFACE* m_iface;

    /// Clearances looked up already, by all of a track or via that a rule can ask for but its place
    typedef std::tuple<const ZONE*, PNS::NET_HANDLE, std::vector<int>> GAP_KEY;
    mutable std::map<GAP_KEY, int> m_gaps;

    /// What was looked up already of pads, by where they are
    typedef std::tuple<const ZONE*, PCB_LAYER_ID, VECTOR2I, const BOARD_ITEM*> PAD_KEY;
    mutable std::map<PAD_KEY, PAD_GAPS> m_padGaps;
    mutable std::map<PAD_KEY, bool>     m_unknownPads;

    /// What of a footprint that stays in its place a fill doesn't know
    typedef std::tuple<const ZONE*, PCB_LAYER_ID, const FOOTPRINT*> PART_KEY;
    mutable std::map<PART_KEY, std::vector<SHAPE_POLY_SET>>         m_unknownParts;
};

#endif
