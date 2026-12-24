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

#ifndef KICAD_ROUTE_SEARCH_H
#define KICAD_ROUTE_SEARCH_H

#include <map>
#include <optional>
#include <vector>

#include <geometry/seg.h>
#include <math/box2.h>
#include <router/pns_layerset.h>
#include <router/pns_item.h>
#include <router/pns_routing_settings.h>

class SHAPE;
class SHAPE_LINE_CHAIN;

namespace PNS
{
class ROUTER;
}

/**
 * Finds a coarse path through a board for the push-and-shove router to follow.
 *
 * The router takes a cursor position and works out the last stretch to it.  It does not look for a way through the
 * board, and it never changes layers by itself.  This does both, on a grid, knowing the clearances of the design rules.
 * The path need not be exact: the router has the last word on what is laid.
 *
 * All layers here are the router's.
 */
class ROUTE_SEARCH
{
public:
    /// What is to be laid
    struct SPEC
    {
        PNS::NET_HANDLE    net = nullptr;
        std::map<int, int> widths;               ///< track width by layer, for each layer that may be used
        bool               vias = true;
        int                viaDiameter = 0;
        int                viaDrill = 0;
        PNS_LAYER_RANGE    viaLayers;
        PNS::PNS_MODE      mode = PNS::RM_Shove; ///< movable items are in the way (walk around), or cost extra (shove)
    };

    /// A place to arrive at: anywhere on a line, or a point (a line of no length)
    struct TARGET
    {
        SEG             where;
        PNS_LAYER_RANGE layers;
    };

    /// An island of a zone's filled copper to arrive in, by a track on its layer or by a via
    struct FILL
    {
        const SHAPE_LINE_CHAIN* outline;
        int                     layer;
    };

    struct GOALS
    {
        std::vector<TARGET> targets;
        std::vector<FILL>   fills;
    };

    /// Two points in a row at the same place on different layers are a via.
    struct POINT
    {
        VECTOR2I pos;
        int      layer;
        bool     pinned = false;                 ///< asked for by the caller: the route must pass exactly here
    };

    struct RESULT
    {
        bool               found = false;
        std::vector<POINT> path;                 ///< from the start; ends in a via if that lands in a fill
        POINT              nearest;              ///< if not found, the place reached that is nearest to a target
        bool               confined = true;      ///< if not found: a larger area would not help
    };

    /**
     * Maps the obstacles of the router's world.
     *
     * @param aStep is the pitch of the grid.
     */
    ROUTE_SEARCH( PNS::ROUTER& aRouter, const SPEC& aSpec, const BOX2I& aArea, int aStep );

    /**
     * @param aLayers are the layers the path may start on.
     * @param aShove is false for a path on which nothing need be shoved.
     */
    RESULT Find( const VECTOR2I& aStart, const std::vector<int>& aLayers, const GOALS& aGoals, bool aShove ) const;

    /// Make the surroundings of a place where the router got stuck expensive for further searches.
    void Avoid( const VECTOR2I& aPos, int aLayer, int aRadius );

private:
    enum CELL : uint8_t
    {
        FREE,
        PUSH,       ///< something that can be shoved is too close
        BLOCKED
    };

    struct LAYER
    {
        int                 id;
        std::vector<CELL>   track;    ///< by node
        std::vector<float>  extra;    ///< by node, multiple of the length
    };

    void addObstacle( const PNS::ITEM* aItem, PNS::ITEM* aHead, int aHeadRadius, int aLayer, std::vector<CELL>& aCells );
    void mark( const SHAPE* aShape, int aDistance, CELL aValue, std::vector<CELL>& aCells );
    void markFill( const SHAPE_LINE_CHAIN& aOutline, std::vector<uint8_t>& aNodes ) const;

    template <typename FUNC>
    void forNodesIn( BOX2I aBox, FUNC aFunc ) const;

    VECTOR2I nodePos( int aNode ) const { return m_origin + VECTOR2I( aNode % m_nx, aNode / m_nx ) * m_step; }
    int      nodeAt( const VECTOR2I& aPos ) const;

    PNS::ROUTER&       m_router;
    SPEC               m_spec;
    VECTOR2I           m_origin;
    int                m_step;
    int                m_nx;
    int                m_ny;
    std::vector<LAYER> m_layers;
    std::vector<CELL>  m_via;
};

#endif
