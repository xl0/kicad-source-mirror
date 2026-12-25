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

#ifndef KICAD_PAIR_SEARCH_H
#define KICAD_PAIR_SEARCH_H

#include <functional>
#include <optional>
#include <vector>

#include <api/route_search.h>
#include <geometry/shape_line_chain.h>

/**
 * Finds a way for a differential pair: from the pads two tracks that search their way by themselves to where the coupled
 * part begins, the coupled part, and likewise at the other end.
 *
 * The coupled part is searched by the middle between the tracks, its heading, and which side P is on.  That side stays the
 * same all along, so that the ends decide on which side of the pads the pair leaves and arrives.
 */
class PAIR_SEARCH
{
public:
    struct LAYER
    {
        int id;
        int width;
        int gap;
        int viaDistance;                         ///< of a track to the center of the other net's via, at least
    };

    struct OBSTACLE
    {
        const SHAPE* shape;
        int          layer;
        int          distance;                   ///< to the center line of a track
        int          end = -1;                   ///< of the pad or via where the pair begins (0) or ends (1)
    };

    struct WAYPOINT
    {
        VECTOR2I pos;                            ///< for the middle of the pair
        int      layer = -1;                     ///< change to it here
    };

    struct RESULT;

    struct SPEC
    {
        std::vector<LAYER>    layers;
        bool                  vias = true;
        bool                  escapes = false;   ///< vias also before the pair is coupled, which takes longer to search
        int                   viaDiameter = 0;
        int                   viaPitch = 0;      ///< between the centers of the two
        double                maxLeg = 0;        ///< how long a track may be by itself at each end
        std::vector<WAYPOINT> waypoints;

        // What the design rules ask for.  A way that is worse is only the answer if there is no other.
        std::optional<int> maxUncoupled;
        std::optional<int> maxSkew;

        /// The copper of P and of N that is there, which the track of the other must not touch
        std::vector<OBSTACLE> own[2];

        /// Whether a track of P (0) or N (1) fits on a layer, exactly
        std::function<bool( int, int, const SHAPE_LINE_CHAIN& )> isFree;

        /// Whether a whole way keeps to all the rules, but those for skew and uncoupled length
        std::function<bool( const RESULT& )> isAllowed;

        std::function<bool()> isLate;            ///< whether to give up
    };

    /// A pad, a via or the end of a track
    struct PAD
    {
        VECTOR2I        pos;
        PNS_LAYER_RANGE layers;
        int             heading = -1;            ///< of a track, in steps of 45 degrees: the way to go on
    };

    /// Where the pair begins or ends
    struct PLACE
    {
        bool            isOpen = false;          ///< in the open: the pair ends coupled, at middle
        PAD             pads[2];                 ///< else those of P and N
        VECTOR2I        middle;
        PNS_LAYER_RANGE layers;                  ///< if open
    };

    /// What one net gets
    struct TRACKS
    {
        std::vector<std::pair<int, SHAPE_LINE_CHAIN>> lines;    ///< with the layer
        std::vector<VECTOR2I>                         vias;

        double Length() const;
    };

    enum class OUTCOME
    {
        FOUND,
        START_BLOCKED,              ///< no way out of the pads to where the pair can be coupled
        END_BLOCKED,
        WAYPOINT_BLOCKED,           ///< the pair does not fit there
        NO_PATH
    };

    struct RESULT
    {
        OUTCOME              outcome = OUTCOME::NO_PATH;
        TRACKS               tracks[2];      ///< P, N
        double               uncoupled = 0;  ///< the longer one of what P and N have not beside each other
        double               skew = 0;       ///< how much longer P is than N
        double               excess = 0;     ///< how much the two are over the limits of the rules, together
        ROUTE_SEARCH::POINT  nearest;        ///< if there was no way: how far it came
    };

    /// What there is room for, all on the same grid
    struct MAPS
    {
        const ROUTE_SEARCH& pair;                ///< for the pair as one wide track
        const ROUTE_SEARCH& bends;               ///< for that where it bends, as the outer track's corner sticks out
        const ROUTE_SEARCH& p;                   ///< for one track of P, and its vias
        const ROUTE_SEARCH& n;
    };

    PAIR_SEARCH( const MAPS& aMaps, const SPEC& aSpec );

    RESULT Find( const PLACE& aStart, const PLACE& aEnd ) const;

    /// How long two tracks are beside each other with that distance between their center lines
    static double Beside( const SEG& aTrack, const SEG& aOther, int aDistance );

private:
    /// The ways of a single track from a pad to anywhere near, by node and heading
    struct LEGS
    {
        int                  x0, y0, n;
        VECTOR2I             pad;
        std::vector<float>   cost;      ///< in steps
        std::vector<int32_t> from;
    };

    /// A via for each net near its pad, reached by its track alone, to be coupled on another layer from there
    struct ESCAPE
    {
        int              layer;         ///< of the pads and tracks
        SHAPE_LINE_CHAIN tracks[2];
        VECTOR2I         vias[2];
    };

    /// What the legs to the coupled part come from
    struct EXIT
    {
        std::vector<LEGS>     legs[2];  ///< by layer; empty if the pad isn't there
        std::optional<ESCAPE> escape;   ///< then they come from its vias, else from the pads
    };

    /// Where the coupled part begins or ends
    struct GATE
    {
        int   exit;
        int   layer;
        int   node;
        int   dir;                      ///< the way the pair is heading, at the end too
        int   side;                     ///< 0: P is on the side of dir + 90 degrees
        float cost;
    };

    struct END
    {
        bool              isOpen;
        std::vector<EXIT> exits;        ///< none if open, else that from the pads first
        std::vector<GATE> gates;
    };

    LEGS   searchLegs( int aNet, int aLayer, const PAD& aPad, double aReach ) const;
    END    searchEnd( const PLACE& aPlace, bool aArriving ) const;

    /// Search the legs from two pads or vias, and add the gates they lead to.
    void addExit( END& aEnd, const PAD aPads[2], std::optional<ESCAPE> aEscape, bool aArriving ) const;

    /// The best few places for vias near the pads
    std::vector<ESCAPE> escapesFrom( const EXIT& aPads ) const;

    /// The tracks of a way, given by the states where it bends or has its vias, and their legs.  False if P and N come too
    /// close to each other.
    bool layOut( const std::vector<int>& aWay, const SHAPE_LINE_CHAIN aStartLegs[2], const SHAPE_LINE_CHAIN aEndLegs[2],
                 RESULT& aResult ) const;

    /// Add the vias near the pads and their tracks, if the gate is reached from such.
    void addEscape( const END& aEnd, const GATE& aGate, RESULT& aResult ) const;

    /// Fill in how good it is.
    void judge( RESULT& aResult ) const;

    // Of the coupled part, in nodes

    /// The least length of a straight piece: shorter, and the inner track of two bends would run backwards
    int runOf( int aLayer, int aDir ) const;

    /// How far a via is from the middle
    int viaNodes( int aDir ) const;

    /// How far before the vias the tracks part
    int flare( int aLayer, int aDir ) const;

    /// How far the pair goes straight before and after its vias: at least that, and until the outer track of a bend is clear
    /// of the other net's via
    int viaRun( int aLayer, int aDir ) const;

    /// From the pad to a place on the coupled track
    SHAPE_LINE_CHAIN legTo( const LEGS& aLegs, const VECTOR2I& aWhere, int aDir, bool aArriving, double* aCost ) const;

    bool     isValid( const END& aEnd, const GATE& aGate, bool aArriving, SHAPE_LINE_CHAIN aLegs[2] ) const;
    VECTOR2I offset( int aLayer, int aDir, int aSide, int aNet ) const;
    VECTOR2I nodePos( int aNode ) const { return m_origin + VECTOR2I( aNode % m_nx, aNode / m_nx ) * m_step; }
    bool     isOpen( int aLayer, int aNode, int aDir, int aSide ) const;

    const ROUTE_SEARCH& single( int aNet ) const { return aNet ? m_maps.n : m_maps.p; }

    /// Whether a track is on, or right beside, its own pad: that is left once at the start and entered once at the end.
    bool isAtPad( const OBSTACLE& aPad, int aLayer, const VECTOR2I& aPos ) const;

    /// Whether any of a piece of track is
    bool touchesPad( const OBSTACLE& aPad, int aLayer, const SEG& aPiece ) const;

    /// Whether the pair, going in aDir, gets back to a pad that it has left, or leaves one where it was to end
    bool passesPad( int aLayer, int aFrom, int aTo, int aDir, int aSide ) const;

    /// The same for one track of it on a layer
    bool passesPad( int aNet, int aLayer, const SHAPE_LINE_CHAIN& aLine ) const;

    /// The node some steps on, or -1 if the pair can't get there straight
    int go( int aLayer, int aNode, int aDir, int aSide, int aSteps ) const;

    /// Whether the vias of a pair fit with their middle at a node, a track coming in dir and P on that side
    bool isViaOpen( int aNode, int aDir, int aSide ) const;

    /// Whether the tracks fit that part to such vias from the middle, or come together after them
    /// @param aAway is the way from the vias on to where the tracks are coupled.
    bool isFlareOpen( int aLayer, int aNode, int aDir, int aSide, int aAway ) const;

    std::vector<std::vector<uint8_t>> m_near;    ///< by layer and node, whether copper of P or N is near

    const MAPS                m_maps;
    SPEC                      m_spec;
    VECTOR2I                  m_origin;
    int                       m_step;
    int                       m_nx;
    int                       m_ny;
};

#endif
