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

#include <api/route_search.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <queue>

#include <base_units.h>
#include <board_item.h>
#include <geometry/shape_line_chain.h>
#include <pad.h>
#include <router/pns_arc.h>
#include <router/pns_hole.h>
#include <router/pns_node.h>
#include <router/pns_router.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>

// What a path costs besides its length, in mm of track
constexpr double VIA_COST = 1.5;
constexpr double PLANE_VIA_COST = 0.5;     // into a fill that is a goal
constexpr double BEND_COST = 0.2;          // 45 degrees; sharper ones a multiple
constexpr double PUSH_FACTOR = 3.0;        // length counts this much more where something has to be shoved
constexpr double PUSHING_VIA = 3.0;        // so with vias; they need room on every layer
constexpr double AVOID_FACTOR = 10.0;

// Clockwise in steps of 45 degrees
constexpr int DIRS[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 }, { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };


ROUTE_SEARCH::ROUTE_SEARCH( PNS::ROUTER& aRouter, const SPEC& aSpec, const BOX2I& aArea, int aStep ) :
        m_router( aRouter ),
        m_spec( aSpec ),
        m_origin( aArea.GetOrigin() ),
        m_step( aStep ),
        m_nx( aArea.GetWidth() / aStep + 1 ),
        m_ny( aArea.GetHeight() / aStep + 1 )
{
    const std::vector<PNS::ITEM*> items = aRouter.GetWorld()->AllItems();
    const int                     nodes = m_nx * m_ny;

    for( const auto& [id, width] : aSpec.widths )
    {
        LAYER& layer = m_layers.emplace_back();
        layer.id = id;
        layer.track.cells.assign( nodes, FREE );
        layer.track.rip.assign( aSpec.ripCost ? nodes : 0, 0.0f );
        layer.extra.assign( nodes, 0.0f );

        PNS::SEGMENT head( SEG( m_origin, m_origin ), aSpec.net );
        head.SetLayer( id );
        head.SetWidth( width );

        for( const PNS::ITEM* item : items )
        {
            if( item->Layers().Overlaps( id ) )
                addObstacle( item, &head, width / 2, id, layer.track );
        }

        if( auto areas = aSpec.noTracks.find( id ); areas != aSpec.noTracks.end() )
        {
            for( const SHAPE_POLY_SET& area : areas->second )
                mark( &area, width / 2, BLOCKED, layer.track );
        }
    }

    m_via.cells.assign( nodes, aSpec.vias ? FREE : BLOCKED );
    m_via.rip.assign( aSpec.ripCost ? nodes : 0, 0.0f );

    if( !aSpec.vias )
        return;

    for( const SHAPE_POLY_SET& area : aSpec.noVias )
        mark( &area, aSpec.viaDiameter / 2, BLOCKED, m_via );

    PNS::VIA via( m_origin, aSpec.viaLayers, aSpec.viaDiameter, aSpec.viaDrill, aSpec.net );

    for( const PNS::ITEM* item : items )
    {
        if( !item->Layers().Overlaps( aSpec.viaLayers ) )
            continue;

        const int layer = std::max( item->Layers().Start(), aSpec.viaLayers.Start() );

        addObstacle( item, &via, aSpec.viaDiameter / 2, layer, m_via );
        addObstacle( item, via.Hole(), aSpec.viaDrill / 2, layer, m_via );

        // Solder runs off through a via in a small pad.  In a large one, a thermal pad, vias are wanted.
        if( item->Net() == aSpec.net && item->OfKind( PNS::ITEM::SOLID_T ) && !item->HasHole() && item->Parent()
            && item->Parent()->Type() == PCB_PAD_T )
        {
            const BOX2I box = item->Shape( layer )->BBox();

            if( std::min( box.GetWidth(), box.GetHeight() ) < 2 * aSpec.viaDiameter )
                mark( item->Shape( layer ), aSpec.viaDiameter / 2, BLOCKED, m_via );
        }
    }
}


void ROUTE_SEARCH::addObstacle( const PNS::ITEM* aItem, PNS::ITEM* aHead, int aHeadRadius, int aLayer,
                                MAP& aMap )
{
    // The rules are those of PNS::ITEM::collideSimple()
    PNS::RULE_RESOLVER* rules = m_router.GetRuleResolver();
    PNS::ROUTER_IFACE*  iface = m_router.GetInterface();
    const SHAPE*        shape = aItem->Shape( aLayer );
    const bool          holes = aItem->OfKind( PNS::ITEM::HOLE_T ) && aHead->OfKind( PNS::ITEM::HOLE_T );
    int                 clearance = 0;
    bool                enforce = false;

    if( !shape || aItem->IsVirtual() || m_spec.mode == PNS::RM_MarkObstacles )
        return;

    // Asking the rules takes much longer than this
    BOX2I area( m_origin, VECTOR2I( m_nx, m_ny ) * m_step );
    area.Inflate( m_router.GetWorld()->GetMaxClearance() + aHeadRadius );

    if( !shape->BBox().Intersects( area ) )
        return;

    const bool own = aItem->Net() && ( aItem->Net() == m_spec.net || aItem->Net() == m_spec.partner );

    if( !holes && ( own || aItem->IsFreePad() ) )
        return;

    if( rules->IsKeepout( aItem, aHead, &enforce ) )
    {
        if( !enforce )
            return;
    }
    else if( !iface->IsFlashedOnLayer( aItem, aHead->Layers() ) )
    {
        return;
    }
    else
    {
        clearance = m_router.GetWorld()->GetClearance( aItem, aHead );
    }

    if( clearance < 0 )
        return;

    const int        distance = clearance + aHeadRadius - 1;
    const PNS::ITEM* owner = aItem->ParentPadVia() ? aItem->ParentPadVia() : aItem;

    const bool   track = owner->OfKind( PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T );
    const double rip = track && m_spec.ripCost ? m_spec.ripCost( owner ) : 0;

    if( m_spec.mode != PNS::RM_Shove || owner->IsLocked() || !track )
    {
        if( rip > 0 )
            markRip( shape, distance, rip, aMap );
        else
            mark( shape, distance, BLOCKED, aMap );

        return;
    }

    mark( shape, distance, PUSH, aMap );

    // It can be pushed aside but not passed through
    const int wall = m_step * 3 / 4;

    auto markSpine =
            [&]( const SHAPE& aSpine )
            {
                if( rip > 0 )
                    markRip( &aSpine, wall, rip, aMap );
                else
                    mark( &aSpine, wall, BLOCKED, aMap );
            };

    if( owner->OfKind( PNS::ITEM::SEGMENT_T ) )
    {
        const SHAPE_SEGMENT spine( static_cast<const PNS::SEGMENT*>( owner )->Seg(), 0 );
        markSpine( spine );
    }
    else if( owner->OfKind( PNS::ITEM::ARC_T ) )
    {
        SHAPE_ARC spine( static_cast<const PNS::ARC*>( owner )->CArc() );
        spine.SetWidth( 0 );
        markSpine( spine );
    }
    else
    {
        const VECTOR2I      center = static_cast<const PNS::VIA*>( owner )->Pos();
        const SHAPE_SEGMENT spine( center, center, 0 );
        markSpine( spine );
    }
}


template <typename FUNC>
void ROUTE_SEARCH::forNodesIn( BOX2I aBox, FUNC aFunc ) const
{
    aBox.Normalize();
    aBox.Move( -m_origin );

    const int x0 = std::max( 0, aBox.GetLeft() / m_step );
    const int x1 = std::min( m_nx - 1, aBox.GetRight() / m_step + 1 );
    const int y0 = std::max( 0, aBox.GetTop() / m_step );
    const int y1 = std::min( m_ny - 1, aBox.GetBottom() / m_step + 1 );

    for( int y = y0; y <= y1; ++y )
    {
        for( int x = x0; x <= x1; ++x )
            aFunc( y * m_nx + x );
    }
}


void ROUTE_SEARCH::mark( const SHAPE* aShape, int aDistance, CELL aValue, MAP& aMap )
{
    forNodesIn( aShape->BBox( aDistance ),
                [&]( int aNode )
                {
                    if( aMap.cells[aNode] < aValue && aShape->Collide( nodePos( aNode ), aDistance ) )
                        aMap.cells[aNode] = aValue;
                } );
}


void ROUTE_SEARCH::markRip( const SHAPE* aShape, int aDistance, double aCost, MAP& aMap )
{
    // Spread over the nodes it takes to cross
    const BOX2I  box = aShape->BBox( aDistance );
    const int    across = std::max<int>( 1, std::min<int64_t>( { box.GetWidth(), box.GetHeight(), 2 * aDistance } ) / m_step );
    const double cost = aCost * pcbIUScale.mmToIU( 1.0 ) / m_step / across;

    forNodesIn( box,
                [&]( int aNode )
                {
                    if( aMap.cells[aNode] < BLOCKED && aShape->Collide( nodePos( aNode ), aDistance ) )
                    {
                        aMap.cells[aNode] = RIP;
                        aMap.rip[aNode] = std::max<float>( aMap.rip[aNode], cost );
                    }
                } );
}


void ROUTE_SEARCH::markFill( const SHAPE_LINE_CHAIN& aOutline, std::vector<uint8_t>& aNodes ) const
{
    std::vector<std::vector<int>> crossings( m_ny );   // by row, where the outline crosses it

    for( int i = 0; i < aOutline.SegmentCount(); ++i )
    {
        VECTOR2I a = aOutline.CSegment( i ).A - m_origin;
        VECTOR2I b = aOutline.CSegment( i ).B - m_origin;

        if( a.y > b.y )
            std::swap( a, b );

        for( int row = std::max( 0, ( a.y + m_step - 1 ) / m_step ); row < m_ny && row * m_step < b.y; ++row )
        {
            if( row * m_step >= a.y )
                crossings[row].push_back( a.x + (int64_t) ( b.x - a.x ) * ( row * m_step - a.y ) / ( b.y - a.y ) );
        }
    }

    for( int row = 0; row < m_ny; ++row )
    {
        std::sort( crossings[row].begin(), crossings[row].end() );

        for( size_t i = 0; i + 1 < crossings[row].size(); i += 2 )
        {
            const int first = std::max( 0, crossings[row][i] / m_step + 1 );
            const int last = crossings[row][i + 1] < 0 ? -1 : std::min( m_nx - 1, crossings[row][i + 1] / m_step );

            for( int x = first; x <= last; ++x )
                aNodes[row * m_nx + x] = 1;
        }
    }
}


int ROUTE_SEARCH::nodeAt( const VECTOR2I& aPos ) const
{
    const VECTOR2I rel = aPos - m_origin;
    const int      x = std::clamp( ( rel.x + m_step / 2 ) / m_step, 0, m_nx - 1 );
    const int      y = std::clamp( ( rel.y + m_step / 2 ) / m_step, 0, m_ny - 1 );

    return y * m_nx + x;
}


void ROUTE_SEARCH::Avoid( const VECTOR2I& aPos, int aLayer, int aRadius )
{
    for( LAYER& layer : m_layers )
    {
        if( layer.id != aLayer )
            continue;

        forNodesIn( BOX2I( aPos - VECTOR2I( aRadius, aRadius ), VECTOR2I( 2 * aRadius, 2 * aRadius ) ),
                    [&]( int aNode )
                    {
                        if( ( nodePos( aNode ) - aPos ).EuclideanNorm() <= aRadius )
                            layer.extra[aNode] += AVOID_FACTOR;
                    } );
    }
}


ROUTE_SEARCH::RESULT ROUTE_SEARCH::Find( const std::vector<POINT>& aStarts, const GOALS& aGoals, bool aShove ) const
{
    constexpr float   INF = std::numeric_limits<float>::max();
    constexpr uint8_t NO_DIR = 8;
    constexpr uint8_t VIA_DIR = 9;

    const int    nodes = m_nx * m_ny;
    const int    count = nodes * (int) m_layers.size();
    const double mm = pcbIUScale.mmToIU( 1.0 ) / (double) m_step;   // costs are in steps
    const CELL   wall = aShove ? BLOCKED : PUSH;
    RESULT       result;

    // Where a node arrives: the index of its target, or -1
    std::vector<int32_t> targetAt( count, -1 );
    std::vector<uint8_t> trackFill( aGoals.fills.empty() ? 0 : count, 0 );
    std::vector<uint8_t> viaFill( aGoals.fills.empty() ? 0 : nodes, 0 );
    std::vector<float>   left( nodes, INF );   // steps to the nearest goal, if nothing were in the way

    for( size_t t = 0; t < aGoals.targets.size(); ++t )
    {
        const TARGET& target = aGoals.targets[t];
        BOX2I         box( target.where.A, target.where.B - target.where.A );
        box.Normalize();
        box.Inflate( m_step );

        for( size_t l = 0; l < m_layers.size(); ++l )
        {
            if( !target.layers.Overlaps( m_layers[l].id ) )
                continue;

            forNodesIn( box,
                        [&]( int aNode )
                        {
                            if( target.where.Distance( nodePos( aNode ) ) <= m_step * 3 / 4 )
                            {
                                targetAt[l * nodes + aNode] = t;
                                left[aNode] = 0;
                            }
                        } );
        }
    }

    for( const FILL& fill : aGoals.fills )
    {
        std::vector<uint8_t> inside( nodes, 0 );
        const int            margin = m_spec.viaDiameter / 2 / m_step + 1;

        markFill( *fill.outline, inside );

        auto deepInside =
                [&]( int aNode )
                {
                    const int x = aNode % m_nx;
                    const int y = aNode / m_nx;

                    return inside[aNode] && x >= margin && x < m_nx - margin && y >= margin && y < m_ny - margin
                           && inside[aNode - margin] && inside[aNode + margin] && inside[aNode - margin * m_nx]
                           && inside[aNode + margin * m_nx];
                };

        for( int node = 0; node < nodes; ++node )
        {
            if( !deepInside( node ) )
                continue;

            left[node] = 0;

            if( m_spec.viaLayers.Overlaps( fill.layer ) )
                viaFill[node] = 1;

            for( size_t l = 0; l < m_layers.size(); ++l )
            {
                if( m_layers[l].id == fill.layer )
                    trackFill[l * nodes + node] = 1;
            }
        }
    }

    // A sweep down and one up give the exact distance in steps of 45 degrees
    for( int sweep : { 1, -1 } )
    {
        for( int i = 0; i < nodes; ++i )
        {
            const int node = sweep > 0 ? i : nodes - 1 - i;
            const int x = node % m_nx;
            const int y = node / m_nx;

            for( const auto& [dx, dy] : { std::pair( -1, 0 ), { -1, -1 }, { 0, -1 }, { 1, -1 } } )
            {
                const int nx = x + sweep * dx;
                const int ny = y + sweep * dy;

                if( nx >= 0 && nx < m_nx && ny >= 0 && ny < m_ny )
                    left[node] = std::min( left[node], left[ny * m_nx + nx] + ( dx && dy ? (float) M_SQRT2 : 1.0f ) );
            }
        }
    }

    using ENTRY = std::pair<float, int>;

    std::vector<float>   cost( count, INF );
    std::vector<int32_t> from( count, -1 );
    std::vector<uint8_t> dir( count, NO_DIR );
    std::priority_queue<ENTRY, std::vector<ENTRY>, std::greater<ENTRY>> open;

    float       nearest = INF;
    int         nearestState = -1;
    int         last = -1;
    bool        byVia = false;
    float       viaEndCost = INF;       // the cheapest end by a via into a fill found so far
    int         viaEndState = -1;

    constexpr int VIA_END = -1;         // stands for it among the open states

    std::map<int, const POINT*> startAt;

    for( const POINT& start : aStarts )
    {
        for( size_t l = 0; l < m_layers.size(); ++l )
        {
            if( m_layers[l].id != start.layer )
                continue;

            const VECTOR2I rel = start.pos - m_origin;
            const int      node = nodeAt( start.pos );

            if( rel.x < 0 || rel.y < 0 || rel.x > m_nx * m_step || rel.y > m_ny * m_step )
                continue;

            if( startAt.emplace( l * nodes + node, &start ).second )
            {
                cost[l * nodes + node] = 0;
                open.emplace( left[node], l * nodes + node );
            }
        }
    }

    // More than any board needs that is not a maze: a few seconds
    constexpr int MAX_STEPS = 6'000'000;

    for( int steps = 0; !open.empty() && steps < MAX_STEPS; ++steps )
    {
        const auto [estimate, state] = open.top();
        open.pop();

        if( state == VIA_END )
        {
            if( estimate > viaEndCost )
                continue;

            last = viaEndState;
            byVia = true;
            break;
        }

        const int   node = state % nodes;
        const int   l = state / nodes;

        if( estimate > cost[state] + left[node] + 0.01f )
            continue;   // reached more cheaply since

        if( left[node] < nearest )
        {
            nearest = left[node];
            nearestState = state;
        }

        if( targetAt[state] >= 0 || ( !trackFill.empty() && trackFill[state] ) )
        {
            last = state;
            break;
        }

        const int x = node % m_nx;
        const int y = node / m_nx;

        if( x == 0 || y == 0 || x == m_nx - 1 || y == m_ny - 1 )
            result.confined = false;

        for( int d = 0; d < 8; ++d )
        {
            const int nx = x + DIRS[d][0];
            const int ny = y + DIRS[d][1];

            if( nx < 0 || ny < 0 || nx >= m_nx || ny >= m_ny )
                continue;

            const int next = l * nodes + ny * m_nx + nx;

            // The grid may miss the exact spot of a pad between others; the router will tell
            const CELL cell = m_layers[l].track.cells[next % nodes];

            if( cell >= wall && targetAt[next] < 0 )
                continue;

            float step = ( d & 1 ) ? M_SQRT2 : 1.0;
            step *= 1 + m_layers[l].extra[next % nodes];

            if( cell == PUSH )
                step *= PUSH_FACTOR;
            else if( cell == RIP )
                step += m_layers[l].track.rip[next % nodes];

            if( dir[state] < NO_DIR )
            {
                const int turn = std::min( ( d - dir[state] + 8 ) % 8, ( dir[state] - d + 8 ) % 8 );

                if( turn > 2 )
                    continue;

                step += turn * turn * BEND_COST * mm;
            }

            if( cost[state] + step < cost[next] )
            {
                cost[next] = cost[state] + step;
                from[next] = state;
                dir[next] = d;
                open.emplace( cost[next] + left[next % nodes], next );
            }
        }

        if( m_via.cells[node] >= wall || dir[state] == VIA_DIR )
            continue;

        auto viaCost =
                [&]( double aBase )
                {
                    const float here = cost[state] + m_layers[l].extra[node] * mm;

                    if( m_via.cells[node] == RIP )
                        return here + m_via.rip[node] + aBase * mm;

                    return here + aBase * mm * ( m_via.cells[node] == PUSH ? PUSHING_VIA : 1 );
                };

        if( !viaFill.empty() && viaFill[node] && viaCost( PLANE_VIA_COST ) < viaEndCost )
        {
            viaEndCost = viaCost( PLANE_VIA_COST );
            viaEndState = state;
            open.emplace( viaEndCost, VIA_END );
        }

        // Where the route starts there is a pad, or a via
        if( startAt.count( state ) )
            continue;

        const float through = viaCost( VIA_COST );

        for( size_t other = 0; other < m_layers.size(); ++other )
        {
            const int next = other * nodes + node;

            if( (int) other == l || !m_spec.viaLayers.Overlaps( m_layers[other].id )
                || m_layers[other].track.cells[node] >= wall )
            {
                continue;
            }

            if( through < cost[next] )
            {
                cost[next] = through;
                from[next] = state;
                dir[next] = VIA_DIR;
                open.emplace( cost[next] + left[node], next );
            }
        }
    }

    if( last < 0 )
    {
        if( nearestState >= 0 )
            result.nearest = { nodePos( nearestState % nodes ), m_layers[nearestState / nodes].id };
        else
            result.nearest = aStarts.front();

        return result;
    }

    result.found = true;

    int first = last;

    for( int state = last; state >= 0; state = from[state] )
    {
        result.path.push_back( { nodePos( state % nodes ), m_layers[state / nodes].id } );
        first = state;
    }

    std::reverse( result.path.begin(), result.path.end() );

    // Only the corners and vias
    std::vector<POINT> corners;

    for( size_t i = 0; i < result.path.size(); ++i )
    {
        const POINT& point = result.path[i];

        if( i > 0 && i + 1 < result.path.size() )
        {
            const POINT& before = result.path[i - 1];
            const POINT& after = result.path[i + 1];

            if( before.layer == after.layer && point.pos - before.pos == after.pos - point.pos )
                continue;
        }

        corners.push_back( point );
    }

    if( corners.size() == 1 && !byVia )
        corners.push_back( corners.front() );

    // The start is exact
    corners.front().pos = startAt.at( first )->pos;

    if( targetAt[last] >= 0 && !byVia )
        corners.back().pos = aGoals.targets[targetAt[last]].where.NearestPoint( corners.back().pos );

    if( byVia )
    {
        const POINT end = corners.back();
        corners.push_back( { end.pos, end.layer == m_spec.viaLayers.Start() ? m_spec.viaLayers.End()
                                                                            : m_spec.viaLayers.Start() } );
    }

    result.path = std::move( corners );
    return result;
}
