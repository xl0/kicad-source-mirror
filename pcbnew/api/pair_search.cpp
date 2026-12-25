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

#include <api/pair_search.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <queue>
#include <unordered_map>

#include <base_units.h>

// In mm of track
constexpr double BEND_COST = 0.3;
constexpr double LEG_BEND_COST = 0.25;
constexpr double VIAS_COST = 3.0;
constexpr double LEG_FACTOR = 2.5;      // what is not coupled counts this much more
constexpr double SKEW_FACTOR = 1.0;

constexpr size_t ESCAPES = 8;           // places for vias to try at each end, as each takes a search of its own
static const int ESCAPE_SPREAD = pcbIUScale.mmToIU( 0.5 );  // how much further apart than they must be
static const int ESCAPE_LEG = pcbIUScale.mmToIU( 1.5 );     // how far from them the tracks may be by themselves

constexpr int   DIRS[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 }, { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };
constexpr float INF = std::numeric_limits<float>::max();

/// Rounding
static const int NOTHING = pcbIUScale.mmToIU( 0.002 );


static double stepLength( int aDir )
{
    return ( aDir & 1 ) ? M_SQRT2 : 1.0;
}


static VECTOR2I vectorOf( int aDir )
{
    return { DIRS[aDir & 7][0], DIRS[aDir & 7][1] };
}


/// Where the line through aA in direction aDirA meets the one through aB
static VECTOR2I meet( const VECTOR2I& aA, const VECTOR2I& aDirA, const VECTOR2I& aB, const VECTOR2I& aDirB )
{
    const double cross = (double) aDirA.x * aDirB.y - (double) aDirA.y * aDirB.x;
    const double t = ( (double) ( aB.x - aA.x ) * aDirB.y - (double) ( aB.y - aA.y ) * aDirB.x ) / cross;

    return { KiROUND( aA.x + t * aDirA.x ), KiROUND( aA.y + t * aDirA.y ) };
}


PAIR_SEARCH::PAIR_SEARCH( const MAPS& aMaps, const SPEC& aSpec ) :
        m_maps( aMaps ),
        m_spec( aSpec ),
        m_origin( aMaps.pair.Origin() ),
        m_step( aMaps.pair.Step() ),
        m_nx( aMaps.pair.Columns() ),
        m_ny( aMaps.pair.Rows() )
{
    for( const LAYER& layer : aSpec.layers )
    {
        std::vector<uint8_t>& near = m_near.emplace_back( m_nx * m_ny, 0 );

        for( const std::vector<OBSTACLE>& own : aSpec.own )
        {
            for( const OBSTACLE& obstacle : own )
            {
                if( obstacle.layer != layer.id )
                    continue;

                BOX2I box = obstacle.shape->BBox( obstacle.distance + ( layer.width + layer.gap ) / 2 );
                box.Move( -m_origin );

                const int right = std::min( m_nx - 1, box.GetRight() / m_step + 1 );
                const int bottom = std::min( m_ny - 1, box.GetBottom() / m_step + 1 );

                for( int y = std::max( 0, box.GetTop() / m_step ); y <= bottom; ++y )
                {
                    for( int x = std::max( 0, box.GetLeft() / m_step ); x <= right; ++x )
                        near[y * m_nx + x] = 1;
                }
            }
        }
    }
}


bool PAIR_SEARCH::isViaOpen( int aNode, int aDir, int aSide ) const
{
    for( int net : { 0, 1 } )
    {
        const VECTOR2I pos = VECTOR2I( aNode % m_nx, aNode / m_nx )
                             + vectorOf( aDir + ( aSide == net ? 2 : 6 ) ) * viaNodes( aDir );

        if( pos.x < 0 || pos.y < 0 || pos.x >= m_nx || pos.y >= m_ny || !single( net ).IsViaOpen( pos.y * m_nx + pos.x ) )
            return false;
    }

    return true;
}


bool PAIR_SEARCH::isFlareOpen( int aLayer, int aNode, int aDir, int aSide, int aAway ) const
{
    for( int net : { 0, 1 } )
    {
        const VECTOR2I across = vectorOf( aDir + ( aSide == net ? 2 : 6 ) );
        const VECTOR2I via = VECTOR2I( aNode % m_nx, aNode / m_nx ) + across * viaNodes( aDir );

        for( int i = 1; i < flare( aLayer, aDir ); ++i )
        {
            const VECTOR2I pos = via + ( vectorOf( aAway ) - across ) * i;

            if( pos.x < 0 || pos.y < 0 || pos.x >= m_nx || pos.y >= m_ny
                || !single( net ).IsOpen( pos.y * m_nx + pos.x, m_spec.layers[aLayer].id ) )
            {
                return false;
            }
        }
    }

    return true;
}


bool PAIR_SEARCH::isOpen( int aLayer, int aNode, int aDir, int aSide ) const
{
    const int id = m_spec.layers[aLayer].id;

    if( !m_maps.pair.IsOpen( aNode, id ) )
        return false;

    if( !m_near[aLayer][aNode] )
        return true;

    for( int net : { 0, 1 } )
    {
        const VECTOR2I pos = nodePos( aNode ) + offset( aLayer, aDir, aSide, net );

        for( const OBSTACLE& obstacle : m_spec.own[1 - net] )
        {
            if( obstacle.layer == id && obstacle.shape->Collide( pos, obstacle.distance - 1 ) )
                return false;
        }
    }

    return true;
}


VECTOR2I PAIR_SEARCH::offset( int aLayer, int aDir, int aSide, int aNet ) const
{
    const LAYER& layer = m_spec.layers[aLayer];

    return vectorOf( aDir + ( aSide == aNet ? 2 : 6 ) ).Resize( ( layer.width + layer.gap ) / 2 );
}


bool PAIR_SEARCH::isAtPad( const OBSTACLE& aPad, int aLayer, const VECTOR2I& aPos ) const
{
    return aPad.end >= 0 && aPad.layer == m_spec.layers[aLayer].id
           && aPad.shape->Collide( aPos, m_spec.layers[aLayer].width / 2 );
}


bool PAIR_SEARCH::touchesPad( const OBSTACLE& aPad, int aLayer, const SEG& aPiece ) const
{
    return aPad.shape->Collide( aPiece, m_spec.layers[aLayer].width / 2 - NOTHING );
}


bool PAIR_SEARCH::passesPad( int aLayer, int aFrom, int aTo, int aDir, int aSide ) const
{
    if( !m_near[aLayer][aFrom] && !m_near[aLayer][aTo] )
        return false;

    for( int net : { 0, 1 } )
    {
        const VECTOR2I off = offset( aLayer, aDir, aSide, net );

        for( const OBSTACLE& pad : m_spec.own[net] )
        {
            if( pad.end < 0 || pad.layer != m_spec.layers[aLayer].id )
                continue;

            const SEG piece( nodePos( aFrom ) + off, nodePos( aTo ) + off );

            if( !isAtPad( pad, aLayer, pad.end == 0 ? piece.A : piece.B ) && touchesPad( pad, aLayer, piece ) )
                return true;
        }
    }

    return false;
}


bool PAIR_SEARCH::passesPad( int aNet, int aLayer, const SHAPE_LINE_CHAIN& aLine ) const
{
    for( const OBSTACLE& pad : m_spec.own[aNet] )
    {
        if( pad.end < 0 || pad.layer != m_spec.layers[aLayer].id )
            continue;

        // From the pad on, if it is at one of the line's ends
        const bool isLast = isAtPad( pad, aLayer, aLine.CLastPoint() );
        bool       outside = !isLast && !isAtPad( pad, aLayer, aLine.CPoint( 0 ) );

        for( int i = 0; i < aLine.SegmentCount(); ++i )
        {
            const SEG segment = aLine.CSegment( isLast ? aLine.SegmentCount() - 1 - i : i );

            if( outside && touchesPad( pad, aLayer, segment ) )
                return true;

            outside |= !isAtPad( pad, aLayer, isLast ? segment.A : segment.B );
        }
    }

    return false;
}


int PAIR_SEARCH::go( int aLayer, int aNode, int aDir, int aSide, int aSteps ) const
{
    int x = aNode % m_nx;
    int y = aNode / m_nx;

    for( int i = 0; i < aSteps; ++i )
    {
        const int before = y * m_nx + x;

        x += DIRS[aDir][0];
        y += DIRS[aDir][1];

        if( x < 0 || y < 0 || x >= m_nx || y >= m_ny || !isOpen( aLayer, y * m_nx + x, aDir, aSide )
            || passesPad( aLayer, before, y * m_nx + x, aDir, aSide ) )
        {
            return -1;
        }
    }

    return y * m_nx + x;
}


PAIR_SEARCH::LEGS PAIR_SEARCH::searchLegs( int aNet, int aLayer, const PAD& aPad, double aReach ) const
{
    using ENTRY = std::pair<float, int>;

    const int    reach = aReach / m_step;
    const int    center = m_maps.pair.NodeAt( aPad.pos );
    const double mm = pcbIUScale.mmToIU( 1.0 ) / (double) m_step;
    const int    id = m_spec.layers[aLayer].id;
    LEGS         legs;

    legs.pad = aPad.pos;
    legs.x0 = center % m_nx - reach;
    legs.y0 = center / m_nx - reach;
    legs.n = 2 * reach + 1;
    legs.cost.assign( legs.n * legs.n * 8, INF );
    legs.from.assign( legs.n * legs.n * 8, -1 );

    std::priority_queue<ENTRY, std::vector<ENTRY>, std::greater<ENTRY>> open;

    enum NEARNESS : uint8_t
    {
        FAR_OFF,
        A_STEP_AWAY,
        AT_PAD
    };

    // What is of the pad: once left, a track has no reason to come back
    std::vector<uint8_t> nearness( legs.n * legs.n, FAR_OFF );
    const OBSTACLE*      own = nullptr;

    for( const OBSTACLE& pad : m_spec.own[aNet] )
    {
        if( isAtPad( pad, aLayer, aPad.pos ) )
            own = &pad;
    }

    auto posOf = [&]( int aX, int aY ) { return m_origin + VECTOR2I( legs.x0 + aX, legs.y0 + aY ) * m_step; };

    for( int i = 0; own && i < legs.n * legs.n; ++i )
    {
        const VECTOR2I pos = posOf( i % legs.n, i / legs.n );

        if( isAtPad( *own, aLayer, pos ) )
            nearness[i] = AT_PAD;
        else if( own->shape->Collide( pos, m_spec.layers[aLayer].width / 2 + 2 * m_step ) )
            nearness[i] = A_STEP_AWAY;
    }

    for( int d = 0; d < 8; ++d )
    {
        // On from a track, not back along it
        if( const int turn = std::abs( d - aPad.heading ); aPad.heading >= 0 && std::min( turn, 8 - turn ) > 1 )
            continue;

        const int state = ( reach * legs.n + reach ) * 8 + d;
        legs.cost[state] = 0;
        open.emplace( 0.0f, state );
    }

    while( !open.empty() )
    {
        const auto [cost, state] = open.top();
        open.pop();

        if( cost > legs.cost[state] || cost > reach )
            continue;

        const int x = state / 8 % legs.n;
        const int y = state / 8 / legs.n;
        const int dir = state % 8;

        for( int turn : { 0, 1, 7, 2, 6 } )
        {
            const int d = ( dir + turn ) % 8;
            const int nx = x + DIRS[d][0];
            const int ny = y + DIRS[d][1];
            const int gx = legs.x0 + nx;
            const int gy = legs.y0 + ny;

            if( nx < 0 || ny < 0 || nx >= legs.n || ny >= legs.n || gx < 0 || gy < 0 || gx >= m_nx || gy >= m_ny
                || !single( aNet ).IsOpen( gy * m_nx + gx, id )
                || ( nearness[y * legs.n + x] == A_STEP_AWAY
                     && touchesPad( *own, aLayer, { posOf( x, y ), posOf( nx, ny ) } ) ) )
            {
                continue;
            }

            const int   bends = std::min( turn, 8 - turn );
            const float next = cost + stepLength( d ) + bends * bends * LEG_BEND_COST * mm;
            const int   to = ( ny * legs.n + nx ) * 8 + d;

            if( next < legs.cost[to] )
            {
                legs.cost[to] = next;
                legs.from[to] = state;
                open.emplace( next, to );
            }
        }
    }

    return legs;
}


SHAPE_LINE_CHAIN PAIR_SEARCH::legTo( const LEGS& aLegs, const VECTOR2I& aWhere, int aDir, bool aArriving,
                                     double* aCost ) const
{
    // Seen from the pad, the leg always arrives
    const int    heading = aArriving ? aDir + 4 : aDir;
    const int    node = m_maps.pair.NodeAt( aWhere );
    const int    x = node % m_nx - aLegs.x0;
    const int    y = node / m_nx - aLegs.y0;
    const double mm = pcbIUScale.mmToIU( 1.0 ) / (double) m_step;
    float        best = INF;
    int          state = -1;

    if( x < 0 || y < 0 || x >= aLegs.n || y >= aLegs.n )
        return {};

    for( int turn : { 0, 1, 7 } )
    {
        const int   candidate = ( y * aLegs.n + x ) * 8 + ( heading + turn ) % 8;
        const float cost = aLegs.cost[candidate] == INF ? INF : aLegs.cost[candidate] + ( turn ? LEG_BEND_COST * mm : 0 );

        if( cost < best )
        {
            best = cost;
            state = candidate;
        }
    }

    if( aCost )
    {
        *aCost = best;
        return {};
    }

    // The lines the leg is made of, from the coupled track back to the pad; their crossings are its corners
    std::vector<std::pair<VECTOR2I, int>> lines = { { aWhere, heading % 8 } };

    for( ; aLegs.from[state] >= 0; state = aLegs.from[state] )
    {
        const int dir = state % 8;

        if( dir == lines.back().second )
            continue;

        lines.push_back( { m_origin + VECTOR2I( aLegs.x0 + state / 8 % aLegs.n, aLegs.y0 + state / 8 / aLegs.n ) * m_step,
                           dir } );
    }

    SHAPE_LINE_CHAIN chain;
    chain.Append( aLegs.pad );

    if( lines.size() == 1 )
    {
        // Straight, but for what the pad is off the line
        const VECTOR2I along = vectorOf( heading );
        chain.Append( meet( aWhere, along, aLegs.pad, along.Perpendicular() ) );
    }
    else
    {
        lines.back().first = aLegs.pad;

        for( size_t i = lines.size() - 1; i > 0; --i )
        {
            chain.Append( meet( lines[i].first, vectorOf( lines[i].second ), lines[i - 1].first,
                                vectorOf( lines[i - 1].second ) ) );
        }
    }

    chain.Append( aWhere );
    return chain;
}


PAIR_SEARCH::END PAIR_SEARCH::searchEnd( const PLACE& aPlace, bool aArriving ) const
{
    END end;

    end.isOpen = aPlace.isOpen;

    if( !aPlace.isOpen )
    {
        addExit( end, aPlace.pads, std::nullopt, aArriving );

        if( m_spec.escapes && m_spec.vias )
        {
            for( ESCAPE& escape : escapesFrom( end.exits.front() ) )
            {
                const PAD vias[2] = { { escape.vias[0], PNS_LAYER_RANGE::All() }, { escape.vias[1], PNS_LAYER_RANGE::All() } };
                addExit( end, vias, std::move( escape ), aArriving );
            }
        }

        return end;
    }

    for( int l = 0; l < (int) m_spec.layers.size(); ++l )
    {
        const int node = m_maps.pair.NodeAt( aPlace.middle );

        for( int state = 0; state < 16 && aPlace.layers.Overlaps( m_spec.layers[l].id ); ++state )
        {
            if( isOpen( l, node, state / 2, state % 2 ) )
                end.gates.push_back( { 0, l, node, state / 2, state % 2, 0.0f } );
        }
    }

    return end;
}


void PAIR_SEARCH::addExit( END& aEnd, const PAD aPads[2], std::optional<ESCAPE> aEscape, bool aArriving ) const
{
    const int    index = aEnd.exits.size();
    const double mm = pcbIUScale.mmToIU( 1.0 ) / (double) m_step;
    EXIT&        exit = aEnd.exits.emplace_back();
    double       before[2] = { 0, 0 };

    exit.escape = std::move( aEscape );

    for( int net : { 0, 1 } )
    {
        if( exit.escape )
            before[net] = exit.escape->tracks[net].Length() / (double) m_step;
    }

    for( int l = 0; l < (int) m_spec.layers.size(); ++l )
    {
        const int  id = m_spec.layers[l].id;
        const bool there = aPads[0].layers.Overlaps( id ) && aPads[1].layers.Overlaps( id )
                           && !( exit.escape && exit.escape->layer == l );

        for( int net : { 0, 1 } )
        {
            exit.legs[net].push_back( there ? searchLegs( net, l, aPads[net], exit.escape ? ESCAPE_LEG : m_spec.maxLeg )
                                            : LEGS() );
        }

        if( !there )
            continue;

        const LEGS& legs = exit.legs[0][l];

        for( int i = 0; i < legs.n * legs.n; ++i )
        {
            const int x = legs.x0 + i % legs.n;
            const int y = legs.y0 + i / legs.n;

            if( ( ( x + y ) & 1 ) || x < 0 || y < 0 || x >= m_nx || y >= m_ny || !m_maps.pair.IsOpen( y * m_nx + x, id ) )
                continue;

            const int node = y * m_nx + x;

            for( int state = 0; state < 16; ++state )
            {
                const int dir = state / 2;
                const int side = state % 2;
                double    cost[2] = { INF, INF };

                for( int net : { 0, 1 } )
                    legTo( exit.legs[net][l], nodePos( node ) + offset( l, dir, side, net ), dir, aArriving, &cost[net] );

                if( cost[0] < INF && cost[1] < INF )
                {
                    cost[0] += before[0];
                    cost[1] += before[1];
                    aEnd.gates.push_back( { index, l, node, dir, side,
                                            (float) ( LEG_FACTOR * ( cost[0] + cost[1] ) / 2
                                                      + SKEW_FACTOR * std::abs( cost[0] - cost[1] )
                                                      + ( exit.escape ? VIAS_COST * mm : 0 ) ) } );
                }
            }
        }
    }
}


/// Whether the two tracks come closer to each other than the gap
static bool tooClose( const SHAPE_LINE_CHAIN& aP, const SHAPE_LINE_CHAIN& aN, const PAIR_SEARCH::LAYER& aLayer )
{
    const int distance = aLayer.width + aLayer.gap - NOTHING;

    for( int i = 0; i < aP.SegmentCount(); ++i )
    {
        for( int k = 0; k < aN.SegmentCount(); ++k )
        {
            if( aP.CSegment( i ).Distance( aN.CSegment( k ) ) < distance )
                return true;
        }
    }

    return false;
}


std::vector<PAIR_SEARCH::ESCAPE> PAIR_SEARCH::escapesFrom( const EXIT& aPads ) const
{
    struct SPOT
    {
        double cost;
        int    layer;
        int    nodes[2];
    };

    const int           reach = m_spec.maxLeg / m_step;
    std::vector<SPOT>   spots;
    std::vector<ESCAPE> escapes;

    // Where one via can be from the other, by direction
    std::vector<VECTOR2I> ring[8];

    for( int y = -reach; y <= reach; ++y )
    {
        for( int x = -reach; x <= reach; ++x )
        {
            const double distance = std::hypot( x, y ) * m_step;

            if( distance >= m_spec.viaPitch && distance <= m_spec.viaPitch + ESCAPE_SPREAD )
                ring[KiROUND( std::atan2( y, x ) / M_PI_4 ) & 7].emplace_back( x, y );
        }
    }

    // What it takes a track to get from its pad to a node, with a via there; not in the pad
    auto costOf =
            [&]( int aNet, int aLayer, const VECTOR2I& aNode ) -> double
            {
                const LEGS& legs = aPads.legs[aNet][aLayer];
                const int   x = aNode.x - legs.x0;
                const int   y = aNode.y - legs.y0;

                if( x < 0 || y < 0 || x >= legs.n || y >= legs.n )
                    return INF;

                const float cost = *std::min_element( &legs.cost[( y * legs.n + x ) * 8], &legs.cost[( y * legs.n + x ) * 8] + 8 );

                if( cost == INF || !single( aNet ).IsViaOpen( aNode.y * m_nx + aNode.x ) )
                    return INF;

                for( const OBSTACLE& own : m_spec.own[aNet] )
                {
                    if( own.layer == m_spec.layers[aLayer].id
                        && own.shape->Collide( nodePos( aNode.y * m_nx + aNode.x ), m_spec.viaDiameter / 2 ) )
                    {
                        return INF;
                    }
                }

                return cost;
            };

    for( int l = 0; l < (int) m_spec.layers.size(); ++l )
    {
        const LEGS& legs = aPads.legs[0][l];

        if( legs.cost.empty() )
            continue;

        const LEGS&        legsN = aPads.legs[1][l];
        std::vector<float> costsN( legsN.n * legsN.n );

        for( int i = 0; i < legsN.n * legsN.n; ++i )
            costsN[i] = costOf( 1, l, { legsN.x0 + i % legsN.n, legsN.y0 + i / legsN.n } );

        for( int i = 0; i < legs.n * legs.n; ++i )
        {
            const VECTOR2I p( legs.x0 + i % legs.n, legs.y0 + i / legs.n );
            const double   costP = ( p.x & 1 ) || ( p.y & 1 ) ? INF : costOf( 0, l, p );

            for( int k = 0; k < 8 && costP < INF; ++k )
            {
                SPOT best{ INF, l, {} };

                for( const VECTOR2I& way : ring[k] )
                {
                    const VECTOR2I n = p + way;
                    const int      x = n.x - legsN.x0;
                    const int      y = n.y - legsN.y0;

                    if( x < 0 || y < 0 || x >= legsN.n || y >= legsN.n || costsN[y * legsN.n + x] == INF )
                        continue;

                    const double costN = costsN[y * legsN.n + x];
                    const double cost = LEG_FACTOR * ( costP + costN ) / 2 + SKEW_FACTOR * std::abs( costP - costN );

                    if( cost < best.cost )
                        best = { cost, l, { p.y * m_nx + p.x, n.y * m_nx + n.x } };
                }

                if( best.cost < INF )
                    spots.push_back( best );
            }
        }
    }

    std::ranges::sort( spots, {}, &SPOT::cost );

    for( const SPOT& spot : spots )
    {
        const LAYER& layer = m_spec.layers[spot.layer];
        ESCAPE       escape;

        if( escapes.size() == ESCAPES || m_spec.isLate() )
            break;

        escape.layer = spot.layer;

        for( int net : { 0, 1 } )
            escape.vias[net] = nodePos( spot.nodes[net] );

        // Others, not the same moved a little
        if( std::ranges::any_of( escapes,
                                 [&]( const ESCAPE& aOther )
                                 {
                                     return ( aOther.vias[0] - escape.vias[0] ).EuclideanNorm() < m_spec.viaDiameter
                                            && ( aOther.vias[1] - escape.vias[1] ).EuclideanNorm() < m_spec.viaDiameter;
                                 } ) )
        {
            continue;
        }

        for( int net : { 0, 1 } )
        {
            double best = INF;

            for( int dir = 0; dir < 8; ++dir )
            {
                double cost = INF;
                legTo( aPads.legs[net][spot.layer], escape.vias[net], dir, false, &cost );

                if( cost < best )
                {
                    best = cost;
                    escape.tracks[net] = legTo( aPads.legs[net][spot.layer], escape.vias[net], dir, false, nullptr );
                }
            }
        }

        if( !tooClose( escape.tracks[0], escape.tracks[1], layer )
            && escape.tracks[0].Distance( escape.vias[1], true ) >= layer.viaDistance
            && escape.tracks[1].Distance( escape.vias[0], true ) >= layer.viaDistance
            && m_spec.isFree( 0, layer.id, escape.tracks[0] ) && m_spec.isFree( 1, layer.id, escape.tracks[1] ) )
        {
            escapes.push_back( std::move( escape ) );
        }
    }

    return escapes;
}


bool PAIR_SEARCH::isValid( const END& aEnd, const GATE& aGate, bool aArriving, SHAPE_LINE_CHAIN aLegs[2] ) const
{
    const LAYER&     layer = m_spec.layers[aGate.layer];
    const VECTOR2I   way = vectorOf( aArriving ? aGate.dir + 4 : aGate.dir );
    SHAPE_LINE_CHAIN tails[2];

    for( int net : { 0, 1 } )
    {
        const VECTOR2I where = nodePos( aGate.node ) + offset( aGate.layer, aGate.dir, aGate.side, net );

        if( aEnd.isOpen )
        {
            aLegs[net].Clear();
            aLegs[net].Append( where );
            continue;
        }

        const EXIT& exit = aEnd.exits[aGate.exit];

        aLegs[net] = legTo( exit.legs[net][aGate.layer], where, aGate.dir, aArriving, nullptr );
        tails[net] = aLegs[net];
        tails[net].Append( where + way.Resize( 2 * layer.width ) );

        if( passesPad( net, aGate.layer, tails[net] ) )
            return false;

        if( exit.escape )
        {
            if( tails[net].Distance( exit.escape->vias[1 - net], true ) < layer.viaDistance )
                return false;

            continue;
        }

        // The DRC takes a coupled track for uncoupled that begins right on the edge of its pad
        for( const OBSTACLE& own : m_spec.own[net] )
        {
            if( own.layer != layer.id )
                continue;

            const bool isIn = own.shape->Collide( where, 0 );

            for( int dir = 0; dir < 8; ++dir )
            {
                if( own.shape->Collide( where + vectorOf( dir ).Resize( NOTHING ), 0 ) != isIn )
                    return false;
            }
        }
    }

    // The legs' corners are a little off the grid, which the map doesn't know
    return aEnd.isOpen || ( !tooClose( tails[0], tails[1], layer ) && m_spec.isFree( 0, layer.id, aLegs[0] )
                            && m_spec.isFree( 1, layer.id, aLegs[1] ) );
}


int PAIR_SEARCH::runOf( int aLayer, int aDir ) const
{
    const LAYER& layer = m_spec.layers[aLayer];

    return (int) std::ceil( 0.45 * ( layer.width + layer.gap ) / ( m_step * stepLength( aDir ) ) );
}


int PAIR_SEARCH::viaNodes( int aDir ) const
{
    return (int) std::ceil( m_spec.viaPitch / 2.0 / ( m_step * stepLength( aDir ) ) );
}


int PAIR_SEARCH::flare( int aLayer, int aDir ) const
{
    const LAYER& layer = m_spec.layers[aLayer];
    const double off = viaNodes( aDir ) * m_step * stepLength( aDir ) - ( layer.width + layer.gap ) / 2.0;

    return (int) std::ceil( off / ( m_step * stepLength( aDir ) ) ) + 1;
}


int PAIR_SEARCH::viaRun( int aLayer, int aDir ) const
{
    const LAYER& layer = m_spec.layers[aLayer];
    const double clear = layer.viaDistance - ( layer.width + layer.gap ) / 2.0;

    return std::max( flare( aLayer, aDir ), (int) std::ceil( clear / ( m_step * stepLength( aDir ) ) ) );
}


double PAIR_SEARCH::TRACKS::Length() const
{
    double length = 0;

    for( const auto& [layer, line] : lines )
        length += line.Length();

    return length;
}


bool PAIR_SEARCH::layOut( const std::vector<int>& aWay, const SHAPE_LINE_CHAIN aStartLegs[2],
                          const SHAPE_LINE_CHAIN aEndLegs[2], RESULT& aResult ) const
{
    const int nodes = m_nx * m_ny;

    for( int net : { 0, 1 } )
    {
        TRACKS&          tracks = aResult.tracks[net];
        SHAPE_LINE_CHAIN chain = aStartLegs[net];
        int              layer = aWay.front() / 16 / nodes;
        std::vector<int> layers;    // of its lines

        tracks = {};

        for( size_t i = 1; i < aWay.size(); ++i )
        {
            const int      l = aWay[i] / 16 / nodes;
            const int      dir = aWay[i] / 2 % 8;
            const int      dirBefore = aWay[i - 1] / 2 % 8;
            const int      sideBefore = aWay[i - 1] % 2;
            const VECTOR2I middleBefore = nodePos( aWay[i - 1] / 16 % nodes );
            const VECTOR2I before = middleBefore + offset( layer, dirBefore, sideBefore, net );
            const VECTOR2I now = nodePos( aWay[i] / 16 % nodes ) + offset( l, dir, aWay[i] % 2, net );

            if( l != layer )
            {
                const VECTOR2I on = vectorOf( dirBefore );
                const VECTOR2I onward = vectorOf( dir );
                const VECTOR2I across = vectorOf( dirBefore + ( sideBefore == net ? 2 : 6 ) );
                const VECTOR2I via = middleBefore + on * viaRun( layer, dirBefore ) * m_step
                                     + across * viaNodes( dirBefore ) * m_step;

                // 45 degrees out from the coupled track and back again
                chain.Append( meet( before, on, via, on + across ) );
                chain.Append( via );
                tracks.lines.emplace_back( m_spec.layers[layer].id, chain );
                layers.push_back( layer );
                tracks.vias.push_back( via );
                chain.Clear();
                chain.Append( via );
                chain.Append( meet( now, onward, via, onward - across ) );
                layer = l;
            }
            else if( dir != dirBefore )
            {
                chain.Append( meet( before, vectorOf( dirBefore ), now, vectorOf( dir ) ) );
            }
        }

        for( int i = aEndLegs[net].PointCount() - 1; i >= 0; --i )
            chain.Append( aEndLegs[net].CPoint( i ) );

        chain.Simplify2();
        tracks.lines.emplace_back( m_spec.layers[layer].id, chain );
        layers.push_back( layer );

        for( size_t i = 0; i < layers.size(); ++i )
        {
            if( passesPad( net, layers[i], tracks.lines[i].second ) )
                return false;
        }
    }

    for( const auto& [layerP, lineP] : aResult.tracks[0].lines )
    {
        const auto layer = std::ranges::find( m_spec.layers, layerP, &LAYER::id );

        for( const auto& [layerN, lineN] : aResult.tracks[1].lines )
        {
            if( layerN == layerP && tooClose( lineP, lineN, *layer ) )
                return false;
        }
    }

    return true;
}


double PAIR_SEARCH::Beside( const SEG& aTrack, const SEG& aOther, int aDistance )
{
    const double length = aTrack.Length();

    if( !length || !aTrack.ApproxParallel( aOther )
        || std::abs( aTrack.LineDistance( aOther.A ) - aDistance ) > NOTHING )
    {
        return 0;
    }

    auto along = [&]( const VECTOR2I& aPos ) { return ( aPos - aTrack.A ).Dot( aTrack.B - aTrack.A ) / length; };

    const double from = std::min( along( aOther.A ), along( aOther.B ) );
    const double to = std::max( along( aOther.A ), along( aOther.B ) );

    return std::max( 0.0, std::min( to, length ) - std::max( from, 0.0 ) );
}


void PAIR_SEARCH::addEscape( const END& aEnd, const GATE& aGate, RESULT& aResult ) const
{
    if( aEnd.isOpen || !aEnd.exits[aGate.exit].escape )
        return;

    const ESCAPE& escape = *aEnd.exits[aGate.exit].escape;

    for( int net : { 0, 1 } )
    {
        aResult.tracks[net].lines.emplace_back( m_spec.layers[escape.layer].id, escape.tracks[net] );
        aResult.tracks[net].vias.push_back( escape.vias[net] );
    }
}


void PAIR_SEARCH::judge( RESULT& aResult ) const
{
    double coupled = 0;

    for( const auto& [layerP, lineP] : aResult.tracks[0].lines )
    {
        const LAYER& layer = *std::ranges::find( m_spec.layers, layerP, &LAYER::id );

        for( const auto& [layerN, lineN] : aResult.tracks[1].lines )
        {
            for( int i = 0; layerN == layerP && i < lineP.SegmentCount(); ++i )
            {
                for( int k = 0; k < lineN.SegmentCount(); ++k )
                    coupled += Beside( lineP.CSegment( i ), lineN.CSegment( k ), layer.width + layer.gap );
            }
        }
    }

    const double p = aResult.tracks[0].Length();
    const double n = aResult.tracks[1].Length();

    aResult.uncoupled = std::max( p, n ) - coupled;
    aResult.skew = p - n;
    aResult.excess = 0;

    if( m_spec.maxUncoupled )
        aResult.excess += std::max( 0.0, aResult.uncoupled - *m_spec.maxUncoupled );

    if( m_spec.maxSkew )
        aResult.excess += std::max( 0.0, std::abs( aResult.skew ) - *m_spec.maxSkew );
}


PAIR_SEARCH::RESULT PAIR_SEARCH::Find( const PLACE& aStart, const PLACE& aEnd ) const
{
    enum KIND : int
    {
        GATE_IN,
        STATE,
        GATE_OUT
    };

    struct ENTRY
    {
        float estimate;
        int   kind;
        int   index;

        bool operator>( const ENTRY& aOther ) const { return estimate > aOther.estimate; }
    };

    /// A way to the last waypoint
    struct ARRIVAL
    {
        float            cost;
        int              gate;      ///< at the start
        std::vector<int> way;       ///< states where it bends or has its vias, up to the one here
    };

    const int    nodes = m_nx * m_ny;
    const int    states = nodes * (int) m_spec.layers.size() * 16;
    const double mm = pcbIUScale.mmToIU( 1.0 ) / (double) m_step;
    const float  SLACK = 5 * mm;                // later arrivals at a waypoint are of no use
    const int    CANDIDATES = 2000;
    RESULT       result;

    const END start = searchEnd( aStart, false );
    const END end = searchEnd( aEnd, true );

    if( start.gates.empty() || end.gates.empty() )
    {
        result.outcome = start.gates.empty() ? OUTCOME::START_BLOCKED : OUTCOME::END_BLOCKED;
        return result;
    }

    auto indexOf = [&]( int aLayer, int aNode, int aDir, int aSide )
                   { return ( aLayer * nodes + aNode ) * 16 + aDir * 2 + aSide; };

    std::unordered_multimap<int, int> goals;    // by state, the gates there
    std::vector<std::pair<int, int>>  outs;     // of the entries GATE_OUT: the state before and the gate
    std::vector<ARRIVAL>         sources;
    std::vector<float>           left( nodes ); // by node, what is left at least to the next waypoint or the end
    std::vector<float>           cost( states );
    std::vector<int32_t>         from( states );    // a state, or -2 - i for a gate or source
    float                        nearest = INF;

    for( size_t i = 0; i < end.gates.size(); ++i )
    {
        const GATE& gate = end.gates[i];
        goals.emplace( indexOf( gate.layer, gate.node, gate.dir, gate.side ), i );
    }

    for( size_t stage = 0; stage <= m_spec.waypoints.size(); ++stage )
    {
        const bool isLast = stage == m_spec.waypoints.size();
        const int  waypoint = isLast ? -1 : m_maps.pair.NodeAt( m_spec.waypoints[stage].pos );
        const int  waypointLayer = isLast ? -1 : m_spec.waypoints[stage].layer;

        std::map<int, ARRIVAL> arrivals;
        std::priority_queue<ENTRY, std::vector<ENTRY>, std::greater<ENTRY>> open;

        std::ranges::fill( left, INF );
        std::ranges::fill( cost, INF );
        std::ranges::fill( from, -1 );
        nearest = INF;

        if( isLast )
        {
            for( const GATE& gate : end.gates )
                left[gate.node] = std::min( left[gate.node], gate.cost );
        }
        else
        {
            left[waypoint] = 0;

            if( std::ranges::none_of( m_spec.layers, [&]( const LAYER& aLayer )
                                                     { return m_maps.pair.IsOpen( waypoint, aLayer.id ); } ) )
            {
                result.outcome = OUTCOME::WAYPOINT_BLOCKED;
                result.nearest = { m_spec.waypoints[stage].pos, m_spec.layers.front().id };
                return result;
            }
        }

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

        // Where there is no way for the middle, whatever the headings, that is told at once instead of after all of the search
        std::vector<uint8_t> seen( nodes * m_spec.layers.size(), 0 );
        std::vector<int>     flood;
        bool                 isInReach = false;

        auto reach =
                [&]( int aLayer, int aNode )
                {
                    if( !seen[aLayer * nodes + aNode] && m_maps.pair.IsOpen( aNode, m_spec.layers[aLayer].id ) )
                    {
                        seen[aLayer * nodes + aNode] = 1;
                        flood.push_back( aLayer * nodes + aNode );
                    }
                };

        for( const GATE& gate : start.gates )
        {
            if( stage == 0 )
                reach( gate.layer, gate.node );
        }

        for( const ARRIVAL& source : sources )
            reach( source.way.back() / 16 / nodes, source.way.back() / 16 % nodes );

        while( !flood.empty() )
        {
            const int l = flood.back() / nodes;
            const int node = flood.back() % nodes;

            flood.pop_back();
            isInReach |= node == waypoint;

            if( left[node] < nearest )
            {
                nearest = left[node];
                result.nearest = { nodePos( node ), m_spec.layers[l].id };
            }

            for( const int* dir : DIRS )
            {
                const int x = node % m_nx + dir[0];
                const int y = node / m_nx + dir[1];

                if( x >= 0 && x < m_nx && y >= 0 && y < m_ny )
                    reach( l, y * m_nx + x );
            }

            for( int other = 0; other < (int) m_spec.layers.size() && ( m_spec.vias || node == waypoint ); ++other )
                reach( other, node );
        }

        isInReach |= isLast && std::ranges::any_of( end.gates, [&]( const GATE& aGate )
                                                               { return seen[aGate.layer * nodes + aGate.node]; } );

        if( !isInReach )
            return result;

        nearest = INF;

        auto relax =
                [&]( int aIndex, float aCost, int aFrom )
                {
                    if( aCost < cost[aIndex] )
                    {
                        cost[aIndex] = aCost;
                        from[aIndex] = aFrom;
                        open.push( { aCost + left[aIndex / 16 % nodes], STATE, aIndex } );
                    }
                };

        auto arrivalAt =
                [&]( int aIndex )
                {
                    ARRIVAL arrival = { cost[aIndex], 0, {} };
                    int     index = aIndex;

                    for( ; index >= 0; index = from[index] )
                        arrival.way.push_back( index );

                    std::ranges::reverse( arrival.way );
                    arrival.gate = -2 - index;

                    if( stage > 0 )
                    {
                        const ARRIVAL& source = sources[-2 - index];
                        arrival.gate = source.gate;
                        arrival.way.insert( arrival.way.begin(), source.way.begin(), source.way.end() - 1 );
                    }

                    return arrival;
                };

        if( stage == 0 )
        {
            for( size_t i = 0; i < start.gates.size(); ++i )
                open.push( { start.gates[i].cost + left[start.gates[i].node], GATE_IN, (int) i } );
        }
        else
        {
            for( size_t i = 0; i < sources.size(); ++i )
                relax( sources[i].way.back(), sources[i].cost, -2 - (int) i );
        }

        SHAPE_LINE_CHAIN startLegs[2];
        SHAPE_LINE_CHAIN endLegs[2];
        int              candidates = 0;
        int              steps = 0;
        float            enough = INF;

        while( !open.empty() && open.top().estimate < enough && candidates < CANDIDATES )
        {
            const ENTRY entry = open.top();
            open.pop();

            if( ++steps % 512 == 0 && m_spec.isLate() )
                break;

            if( entry.kind == GATE_IN )
            {
                const GATE& gate = start.gates[entry.index];
                const int   run = runOf( gate.layer, gate.dir );
                const int   to = go( gate.layer, gate.node, gate.dir, gate.side, run );

                if( to < 0 )
                    continue;

                const int   index = indexOf( gate.layer, to, gate.dir, gate.side );
                const float total = gate.cost + run * stepLength( gate.dir );

                if( total < cost[index] && isValid( start, gate, false, startLegs ) )
                    relax( index, total, -2 - entry.index );

                continue;
            }

            if( entry.kind == GATE_OUT )
            {
                const auto& [before, outGate] = outs[entry.index];
                const GATE& gateOut = end.gates[outGate];

                if( !isValid( end, gateOut, true, endLegs ) )
                    continue;

                const ARRIVAL arrival = arrivalAt( before );
                const GATE&   gateIn = start.gates[arrival.gate];
                RESULT        candidate;

                candidates++;
                isValid( start, gateIn, false, startLegs );

                if( !layOut( arrival.way, startLegs, endLegs, candidate ) )
                    continue;

                addEscape( start, gateIn, candidate );
                addEscape( end, gateOut, candidate );

                if( !m_spec.isAllowed( candidate ) )
                    continue;

                judge( candidate );
                candidate.outcome = OUTCOME::FOUND;

                if( candidate.excess == 0 )
                    return candidate;

                if( result.outcome != OUTCOME::FOUND || candidate.excess < result.excess )
                    result = std::move( candidate );

                continue;
            }

            const int index = entry.index;
            const int l = index / 16 / nodes;
            const int node = index / 16 % nodes;
            const int dir = index / 2 % 8;
            const int side = index % 2;

            if( entry.estimate > cost[index] + left[node] + 0.01f )
                continue;

            if( left[node] < nearest && result.outcome != OUTCOME::FOUND )
            {
                nearest = left[node];
                result.nearest = { nodePos( node ), m_spec.layers[l].id };
            }

            if( node == waypoint && waypointLayer < 0 )
            {
                arrivals.emplace( index, arrivalAt( index ) );
                enough = std::min( enough, cost[index] + SLACK );
                continue;
            }

            if( const int to = go( l, node, dir, side, runOf( l, dir ) ); isLast && to >= 0 )
            {
                const auto [first, last] = goals.equal_range( indexOf( l, to, dir, side ) );

                for( auto it = first; it != last; ++it )
                {
                    open.push( { cost[index] + end.gates[it->second].cost + runOf( l, dir ) * (float) stepLength( dir ),
                                 GATE_OUT, (int) outs.size() } );
                    outs.emplace_back( index, it->second );
                }
            }

            for( int turn : { 0, 1, 7 } )
            {
                const int d = ( dir + turn ) % 8;
                const int length = turn ? runOf( l, d ) : 1;

                if( const int to = go( l, node, d, side, length ); to >= 0 )
                {
                    const int   next = indexOf( l, to, d, side );
                    const float extra = m_maps.pair.ExtraCost( to, m_spec.layers[l].id );
                    const float total = cost[index] + length * stepLength( d ) * ( 1 + extra )
                                        + ( turn ? BEND_COST * mm : 0 );

                    if( !turn || m_maps.bends.IsOpen( node, m_spec.layers[l].id ) )
                        relax( next, total, index );
                }
            }

            if( !m_spec.vias && waypointLayer < 0 )
                continue;

            const int before = viaRun( l, dir );
            const int via = go( l, node, dir, side, before );

            if( via < 0 || ( !m_spec.vias && via != waypoint ) )
                continue;

            if( !isViaOpen( via, dir, side ) || !isFlareOpen( l, via, dir, side, dir + 4 ) )
                continue;

            for( int other = 0; other < (int) m_spec.layers.size(); ++other )
            {
                const bool isThere = via == waypoint && m_spec.layers[other].id == waypointLayer;

                if( other == l || ( !m_spec.vias && !isThere ) )
                    continue;

                // Straight on, or back the way it came, where P is on the other side
                for( int turn : { 0, 4 } )
                {
                    const int d = ( dir + turn ) % 8;
                    const int onSide = turn ? 1 - side : side;
                    const int after = viaRun( other, d );
                    const int to = go( other, via, d, onSide, after );

                    if( to < 0 || !isOpen( other, via, d, onSide ) || !isFlareOpen( other, via, d, onSide, d ) )
                        continue;

                    const int   next = indexOf( other, to, d, onSide );
                    const float extra = m_maps.pair.ExtraCost( via, m_spec.layers[l].id )
                                        + m_maps.pair.ExtraCost( via, m_spec.layers[other].id );
                    const float total = cost[index] + ( before + after ) * stepLength( d ) * ( 1 + extra )
                                        + VIAS_COST * mm;

                    if( !isThere )
                    {
                        relax( next, total, index );
                    }
                    else if( auto it = arrivals.find( next ); it == arrivals.end() || total < it->second.cost )
                    {
                        ARRIVAL arrival = arrivalAt( index );
                        arrival.cost = total;
                        arrival.way.push_back( next );
                        arrivals.insert_or_assign( next, std::move( arrival ) );
                        enough = std::min( enough, total + SLACK );
                    }
                }
            }
        }

        if( isLast || arrivals.empty() )
            break;

        sources.clear();

        for( auto& [index, arrival] : arrivals )
            sources.push_back( std::move( arrival ) );
    }

    return result;
}
