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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <sch_wire_router.h>

#include <algorithm>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <set>

#include <fmt.h>

#include <base_units.h>
#include <core/kicad_algo.h>
#include <sch_bus_entry.h>
#include <sch_field.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_sheet_pin.h>
#include <sch_symbol.h>
#include <trigo.h>


/// What makes a drawing hard to read, in millimetres of wire
namespace COST
{
constexpr double BEND = 6.0;
constexpr double CROSSING = 10.0;
constexpr double SIDEWAYS = 8.0;    ///< From a pin, or to it, other than in its direction
constexpr double TAP = 3.0;         ///< To end on a wire
constexpr double FOURTH_WAY = 6.0;  ///< To end where three wires or more would meet with this one
constexpr double CLOSE = 0.8;       ///< Each millimetre beside something, a step of the grid away or less
constexpr double OVER_TEXT = 6.0;   ///< Each millimetre
constexpr double OVER_BODY = 100.0; ///< Each millimetre, if a poor way is better than none
constexpr double REFUSED = 1000.0;
} // namespace COST

/// When a wire is of less help than a pair of labels
namespace LIMIT
{
constexpr int    CROSSINGS = 3;
constexpr double LENGTH = 200.0;
constexpr double DETOUR = 2.0;      ///< Times the distance, and MARGIN more
constexpr double MARGIN = 30.0;     ///< How far a wire goes beyond its ends
} // namespace LIMIT


static const VECTOR2I DIRECTIONS[] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };

static constexpr double BLOCKED = std::numeric_limits<double>::infinity();

/// To cross a pin is as bad as this many wires, if a poor way is better than none
static constexpr int PIN_AS_WIRES = 10;


static double toMM( double aIU )
{
    return aIU / schIUScale.IU_PER_MM;
}


static bool isOn( const SEG& aSeg, const VECTOR2I& aPoint )
{
    return IsPointOnSegment( aSeg.A, aSeg.B, aPoint );
}


VECTOR2I SCH_WIRE_ROUTER::ExitOf( const SCH_PIN& aPin, const SCH_SYMBOL& aSymbol )
{
    // The orientation is the way from the end to the body
    switch( aPin.PinDrawOrient( aSymbol.GetTransform() ) )
    {
    case PIN_ORIENTATION::PIN_LEFT: return { 1, 0 };
    case PIN_ORIENTATION::PIN_UP:   return { 0, 1 };
    case PIN_ORIENTATION::PIN_DOWN: return { 0, -1 };
    default:                        return { -1, 0 };
    }
}


VECTOR2I SCH_WIRE_ROUTER::ExitOf( const SCH_SHEET_PIN& aPin )
{
    switch( aPin.GetSide() )
    {
    case SHEET_SIDE::RIGHT:  return { 1, 0 };
    case SHEET_SIDE::TOP:    return { 0, -1 };
    case SHEET_SIDE::BOTTOM: return { 0, 1 };
    default:                 return { -1, 0 };
    }
}


/// Split the boxes that a pin ends in, so that the way from there outwards runs along an edge.  An LED's arrows reach
/// past the end of its pin, for one.
static void openWay( std::vector<BOX2I>& aBoxes, const VECTOR2I& aPin, const VECTOR2I& aExit )
{
    std::vector<BOX2I> boxes;

    for( const BOX2I& box : aBoxes )
    {
        VECTOR2I start = box.GetOrigin();
        VECTOR2I end = box.GetEnd();

        if( aPin.x <= start.x || aPin.x >= end.x || aPin.y <= start.y || aPin.y >= end.y )
        {
            boxes.push_back( box );
            continue;
        }

        // Beside the way
        if( aExit.x )
        {
            boxes.emplace_back( start, VECTOR2I( end.x, aPin.y ) - start );
            boxes.emplace_back( VECTOR2I( start.x, aPin.y ), end - VECTOR2I( start.x, aPin.y ) );
            start.y = aPin.y - 2;
            end.y = aPin.y + 2;
        }
        else
        {
            boxes.emplace_back( start, VECTOR2I( aPin.x, end.y ) - start );
            boxes.emplace_back( VECTOR2I( aPin.x, start.y ), end - VECTOR2I( aPin.x, start.y ) );
            start.x = aPin.x - 2;
            end.x = aPin.x + 2;
        }

        // Behind the pin, a bit across the way, as the edge of a box is free
        if( aExit.x > 0 )
            end.x = aPin.x;
        else if( aExit.x < 0 )
            start.x = aPin.x;
        else if( aExit.y > 0 )
            end.y = aPin.y;
        else
            start.y = aPin.y;

        boxes.emplace_back( start, end - start );
    }

    aBoxes = std::move( boxes );
}


SCH_WIRE_ROUTER::SCH_WIRE_ROUTER( SCH_SCREEN& aScreen, const SCH_SHEET_PATH& aSheet, int aGrid,
                                  const std::vector<SCH_LINE*>& aIgnored, bool aAtAnyCost ) :
        m_grid( aGrid ),
        m_atAnyCost( aAtAnyCost )
{
    auto addText =
            [&]( const SCH_ITEM& aItem )
            {
                // Many a text sits right on its wire, or a bit in it
                BOX2I     box = aItem.GetBoundingBox();
                const int margin = schIUScale.mmToIU( 0.3 );
                box.Inflate( -margin, -std::max<int>( margin, box.GetHeight() / 5 ) );
                m_texts.push_back( box );
            };

    auto addFields =
            [&]( const std::vector<SCH_FIELD>& aFields )
            {
                for( const SCH_FIELD& field : aFields )
                {
                    if( field.IsVisible() && !field.GetShownText( FOR_CANVAS ).IsEmpty() )
                        addText( field );
                }
            };

    for( SCH_ITEM* item : aScreen.Items() )
    {
        switch( item->Type() )
        {
        case SCH_LINE_T:
        {
            SCH_LINE* line = static_cast<SCH_LINE*>( item );

            if( line->IsConnectable() && line->GetLength() > 0 && !alg::contains( aIgnored, line ) )
                m_wires.push_back( { SEG( line->GetStartPoint(), line->GetEndPoint() ), line->IsBus(), false } );

            break;
        }

        case SCH_SYMBOL_T:
        {
            const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( item );

            // Without the width of the lines, which may reach over the end of a pin
            BOX2I body = symbol->GetBodyBoundingBox();
            body.Inflate( -schIUScale.mmToIU( 0.2 ) );
            m_bodies.push_back( body );
            addFields( symbol->GetFields() );

            std::vector<BOX2I> parts = { body };

            for( const SCH_PIN* pin : symbol->GetPins( &aSheet ) )
            {
                m_points.push_back( pin->GetPosition() );

                if( pin->IsVisible() )
                    m_pinLines.emplace_back( pin->GetPosition(), pin->GetPinRoot() );

                if( pin->IsVisible() || symbol->IsPower() )
                {
                    m_exits.emplace( pin->GetPosition(), ExitOf( *pin, *symbol ) );
                    openWay( parts, pin->GetPosition(), ExitOf( *pin, *symbol ) );
                }
            }

            m_blocked.insert( m_blocked.end(), parts.begin(), parts.end() );
            break;
        }

        case SCH_SHEET_T:
        {
            const SCH_SHEET* sheet = static_cast<const SCH_SHEET*>( item );

            // Without the width of the border, on which the pins are
            m_bodies.emplace_back( sheet->GetPosition(), sheet->GetSize() );
            m_blocked.push_back( m_bodies.back() );
            addFields( sheet->GetFields() );

            for( const SCH_SHEET_PIN* pin : sheet->GetPins() )
            {
                m_points.push_back( pin->GetPosition() );
                m_exits[pin->GetPosition()] = ExitOf( *pin );
            }

            break;
        }

        case SCH_BUS_WIRE_ENTRY_T:
        case SCH_BUS_BUS_ENTRY_T:
            m_pinLines.emplace_back( item->GetPosition(), static_cast<SCH_BUS_ENTRY_BASE*>( item )->GetEnd() );
            break;

        case SCH_BITMAP_T:
        case SCH_TABLE_T:
            m_bodies.push_back( item->GetBoundingBox() );
            m_blocked.push_back( m_bodies.back() );
            break;

        case SCH_TEXT_T:
        case SCH_TEXTBOX_T:
            addText( *item );
            break;

        default:
            if( item->IsType( { SCH_LABEL_LOCATE_ANY_T } ) )
            {
                const SCH_LABEL_BASE* label = static_cast<const SCH_LABEL_BASE*>( item );

                addText( *label );
                addFields( label->GetFields() );
            }

            break;
        }

        if( item->Type() != SCH_LINE_T && item->Type() != SCH_SYMBOL_T && item->Type() != SCH_SHEET_T )
        {
            for( const VECTOR2I& point : item->GetConnectionPoints() )
                m_points.push_back( point );
        }
    }
}


std::vector<bool> SCH_WIRE_ROUTER::connectedWires( const VECTOR2I& aPoint ) const
{
    std::vector<bool>   connected( m_wires.size(), false );
    std::vector<size_t> toDo;

    auto add =
            [&]( size_t aIndex )
            {
                connected[aIndex] = true;
                toDo.push_back( aIndex );
            };

    for( size_t ii = 0; ii < m_wires.size(); ++ii )
    {
        if( !m_wires[ii].isBus && isOn( m_wires[ii].seg, aPoint ) )
            add( ii );
    }

    while( !toDo.empty() )
    {
        const WIRE wire = m_wires[toDo.back()];
        toDo.pop_back();

        for( size_t ii = 0; ii < m_wires.size(); ++ii )
        {
            const WIRE& other = m_wires[ii];

            if( connected[ii] || other.isBus )
                continue;

            auto meets =
                    []( const WIRE& aWire, const WIRE& aOther )
                    {
                        for( const VECTOR2I& end : { aWire.seg.A, aWire.seg.B } )
                        {
                            if( end == aOther.seg.A || end == aOther.seg.B
                                || ( ( aWire.isRouted || aOther.isRouted ) && isOn( aOther.seg, end ) ) )
                            {
                                return true;
                            }
                        }

                        return false;
                    };

            if( meets( wire, other ) || meets( other, wire ) )
                add( ii );
        }
    }

    return connected;
}


SCH_WIRE_ROUTER::ROUTE SCH_WIRE_ROUTER::Route( const VECTOR2I& aFrom, const VECTOR2I& aTo ) const
{
    const std::vector<bool> fromWires = connectedWires( aFrom );
    const std::vector<bool> toWires = connectedWires( aTo );

    if( aFrom == aTo )
        return {};

    for( size_t ii = 0; ii < m_wires.size(); ++ii )
    {
        if( fromWires[ii] && ( toWires[ii] || isOn( m_wires[ii].seg, aTo ) ) )
            return {};
    }

    //-------------------------------------------------------------------- the grid, and what is on it

    BOX2I area( aFrom );
    area.Merge( aTo );
    area.Inflate( schIUScale.mmToIU( LIMIT::MARGIN ) );

    std::set<int> xSet;
    std::set<int> ySet;

    // None outside of the area, where what is in the way isn't looked for
    for( int x = ( area.GetLeft() / m_grid + 1 ) * m_grid; x <= area.GetRight(); x += m_grid )
        xSet.insert( x );

    for( int y = ( area.GetTop() / m_grid + 1 ) * m_grid; y <= area.GetBottom(); y += m_grid )
        ySet.insert( y );

    // With every point and wire on a line of it, nothing falls between them
    auto addToGrid =
            [&]( const VECTOR2I& aPoint )
            {
                if( area.Contains( aPoint ) )
                {
                    xSet.insert( aPoint.x );
                    ySet.insert( aPoint.y );
                }
            };

    for( const VECTOR2I& point : m_points )
        addToGrid( point );

    for( const WIRE& wire : m_wires )
    {
        addToGrid( wire.seg.A );
        addToGrid( wire.seg.B );

        if( wire.seg.A.x == wire.seg.B.x && wire.seg.A.x > area.GetLeft() && wire.seg.A.x < area.GetRight() )
            xSet.insert( wire.seg.A.x );

        if( wire.seg.A.y == wire.seg.B.y && wire.seg.A.y > area.GetTop() && wire.seg.A.y < area.GetBottom() )
            ySet.insert( wire.seg.A.y );
    }

    const std::vector<int> xs( xSet.begin(), xSet.end() );
    const std::vector<int> ys( ySet.begin(), ySet.end() );
    const int              nx = xs.size();
    const int              ny = ys.size();

    struct NODE
    {
        double right = 0.0;     // cost of each millimetre of the way to the next one
        double down = 0.0;
        int    crossedX = 0;    // wires crossed when passing it in a direction
        int    crossedY = 0;
        bool   blocked = false;
        bool   noBend = false;  // on a wire of another net
        int    from = 0;        // wire ends of the own nets here, or a sign that it's on one of their wires
        int    to = 0;
    };

    std::vector<NODE> nodes( nx * ny );

    auto node =
            [&]( int aX, int aY ) -> NODE&
            {
                return nodes[aY * nx + aX];
            };

    auto indexOf =
            []( const std::vector<int>& aLines, int aWhere )
            {
                return static_cast<int>( std::ranges::lower_bound( aLines, aWhere ) - aLines.begin() );
            };

    // The first line at or after the start, and the one after the last at or before the end
    auto range =
            []( const std::vector<int>& aLines, int aStart, int aEnd )
            {
                return std::pair<int, int>( std::ranges::lower_bound( aLines, aStart ) - aLines.begin(),
                                            std::ranges::upper_bound( aLines, aEnd ) - aLines.begin() );
            };

    auto addCost =
            [&]( const BOX2I& aBox, double aCost )
            {
                // Inside only, along the edge is free
                auto [left, right] = range( xs, aBox.GetLeft() + 1, aBox.GetRight() - 1 );
                auto [top, bottom] = range( ys, aBox.GetTop() + 1, aBox.GetBottom() - 1 );

                for( int y = top; y < bottom; ++y )
                {
                    for( int x = std::max( left - 1, 0 ); x < right; ++x )
                        node( x, y ).right += aCost;
                }

                for( int x = left; x < right; ++x )
                {
                    for( int y = std::max( top - 1, 0 ); y < bottom; ++y )
                        node( x, y ).down += aCost;
                }
            };

    auto addCostAround =
            [&]( BOX2I aBox )
            {
                addCost( aBox.Inflate( m_grid + 1 ), COST::CLOSE );
            };

    // Lines that don't fit in the drawing's grid are there to be crossed, except those of the ends
    for( int x = 0; x < nx; ++x )
    {
        if( xs[x] % m_grid && xs[x] != aFrom.x && xs[x] != aTo.x )
        {
            for( int y = 0; y < ny; ++y )
                node( x, y ).down = BLOCKED;
        }
    }

    for( int y = 0; y < ny; ++y )
    {
        if( ys[y] % m_grid && ys[y] != aFrom.y && ys[y] != aTo.y )
        {
            for( int x = 0; x < nx; ++x )
                node( x, y ).right = BLOCKED;
        }
    }

    for( const BOX2I& blocked : m_blocked )
        addCost( blocked, m_atAnyCost ? COST::OVER_BODY : BLOCKED );

    for( const BOX2I& body : m_bodies )
        addCostAround( body );

    for( const BOX2I& text : m_texts )
        addCost( text, COST::OVER_TEXT );

    // Along it nothing else can go; the ends are among the points
    auto blockLine =
            [&]( const SEG& aSeg )
            {
                BOX2I box( aSeg.A );
                box.Merge( aSeg.B );

                auto [left, right] = range( xs, box.GetLeft(), box.GetRight() );
                auto [top, bottom] = range( ys, box.GetTop(), box.GetBottom() );

                if( box.GetHeight() == 0 )
                {
                    for( int x = left; x + 1 < right && top < bottom; ++x )
                        node( x, top ).right = BLOCKED;
                }
                else if( box.GetWidth() == 0 )
                {
                    for( int y = top; y + 1 < bottom && left < right; ++y )
                        node( left, y ).down = BLOCKED;
                }
                else
                {
                    addCost( box, BLOCKED );
                }
            };

    auto forEachOn =
            [&]( const SEG& aSeg, const std::function<void( NODE&, const VECTOR2I& )>& aFunction )
            {
                auto [left, right] = range( xs, std::min( aSeg.A.x, aSeg.B.x ), std::max( aSeg.A.x, aSeg.B.x ) );
                auto [top, bottom] = range( ys, std::min( aSeg.A.y, aSeg.B.y ), std::max( aSeg.A.y, aSeg.B.y ) );

                for( int y = top; y < bottom; ++y )
                {
                    for( int x = left; x < right; ++x )
                    {
                        if( isOn( aSeg, { xs[x], ys[y] } ) )
                            aFunction( node( x, y ), { xs[x], ys[y] } );
                    }
                }
            };

    for( const SEG& line : m_pinLines )
    {
        blockLine( line );

        // Nor across it, other than at its end
        forEachOn( line,
                   [&]( NODE& aNode, const VECTOR2I& aPoint )
                   {
                       if( aPoint == line.A || ( m_atAnyCost && ( aPoint == aFrom || aPoint == aTo ) ) )
                           return;

                       if( m_atAnyCost )
                       {
                           aNode.noBend = true;
                           aNode.crossedX += PIN_AS_WIRES;
                           aNode.crossedY += PIN_AS_WIRES;
                       }
                       else
                       {
                           aNode.blocked = true;
                       }
                   } );
    }

    std::vector<SEG> ownWires;

    for( size_t ii = 0; ii < m_wires.size(); ++ii )
    {
        const SEG& seg = m_wires[ii].seg;

        blockLine( seg );

        if( fromWires[ii] || toWires[ii] )
        {
            ownWires.push_back( seg );
            forEachOn( seg,
                       [&]( NODE& aNode, const VECTOR2I& aPoint )
                       {
                           int& ways = fromWires[ii] ? aNode.from : aNode.to;
                           ways += aPoint == seg.A || aPoint == seg.B ? 1 : 2;
                       } );
            continue;
        }

        forEachOn( seg,
                   [&]( NODE& aNode, const VECTOR2I& aPoint )
                   {
                       if( aPoint == seg.A || aPoint == seg.B )
                           aNode.blocked = true;

                       aNode.noBend = true;
                       ( seg.A.y == seg.B.y ? aNode.crossedY : aNode.crossedX )++;
                   } );

        if( seg.A.x == seg.B.x || seg.A.y == seg.B.y )
        {
            BOX2I box( seg.A );
            addCostAround( box.Merge( seg.B ) );
        }
    }

    for( const VECTOR2I& point : m_points )
    {
        if( !area.Contains( point ) || point == aFrom || point == aTo
            || std::ranges::any_of( ownWires, [&]( const SEG& aSeg ) { return isOn( aSeg, point ); } ) )
        {
            continue;
        }

        node( indexOf( xs, point.x ), indexOf( ys, point.y ) ).blocked = true;
        addCostAround( BOX2I( point ) );
    }

    const int fromX = indexOf( xs, aFrom.x );
    const int fromY = indexOf( ys, aFrom.y );
    const int toX = indexOf( xs, aTo.x );
    const int toY = indexOf( ys, aTo.y );

    //-------------------------------------------------------------------- the cheapest way

    // A state is a node and the direction in which it was reached; the last one is the end
    const int           end = nodes.size() * 4;
    std::vector<double> costs( end + 1, BLOCKED );
    std::vector<int>    previous( end + 1, -1 );

    using COST_AND_STATE = std::pair<double, int>;
    std::priority_queue<COST_AND_STATE, std::vector<COST_AND_STATE>, std::greater<>> queue;

    auto reach =
            [&]( int aState, double aCost, int aPrevious )
            {
                if( aCost < costs[aState] )
                {
                    costs[aState] = aCost;
                    previous[aState] = aPrevious;
                    queue.emplace( aCost, aState );
                }
            };

    // To begin or end somewhere, with a wire that goes away in a direction
    auto endCost =
            [&]( const VECTOR2I& aEnd, int aX, int aY, int aWays, int aDirection )
            {
                const VECTOR2I point( xs[aX], ys[aY] );
                double         cost = 0.0;

                if( auto exit = m_exits.find( point ); exit != m_exits.end() && exit->second != DIRECTIONS[aDirection] )
                    cost += COST::SIDEWAYS;

                if( point != aEnd )
                    cost += COST::TAP;

                if( aWays >= 3 )
                    cost += COST::FOURTH_WAY;

                return cost;
            };

    for( int y = 0; y < ny; ++y )
    {
        for( int x = 0; x < nx; ++x )
        {
            const NODE& start = node( x, y );
            const bool  isEnd = x == fromX && y == fromY;

            if( ( !start.from && !isEnd ) || start.blocked || start.noBend )
                continue;

            for( int direction = 0; direction < 4; ++direction )
                reach( ( y * nx + x ) * 4 + direction, endCost( aFrom, x, y, start.from, direction ), -1 );
        }
    }

    while( !queue.empty() )
    {
        auto [cost, state] = queue.top();
        queue.pop();

        if( state == end )
            break;

        if( cost > costs[state] )
            continue;

        const int   x = state / 4 % nx;
        const int   y = state / 4 / nx;
        const int   direction = state % 4;
        const NODE& here = node( x, y );
        const bool  isStart = previous[state] == -1;

        if( !isStart && !here.noBend && ( here.to || ( x == toX && y == toY ) ) )
        {
            reach( end, cost + endCost( aTo, x, y, here.to, ( direction + 2 ) % 4 ), state );
            continue;
        }

        for( int turn : { 0, 1, 3 } )
        {
            const int next = ( direction + turn ) % 4;
            double    nextCost = cost;

            if( turn && ( isStart || here.noBend ) )
                continue;

            if( turn )
                nextCost += COST::BEND;
            else if( !isStart )
                nextCost += COST::CROSSING * ( DIRECTIONS[next].x ? here.crossedX : here.crossedY );

            const int nextX = x + DIRECTIONS[next].x;
            const int nextY = y + DIRECTIONS[next].y;

            if( nextX < 0 || nextX >= nx || nextY < 0 || nextY >= ny || node( nextX, nextY ).blocked )
                continue;

            const double each = DIRECTIONS[next].x ? node( std::min( x, nextX ), y ).right
                                                   : node( x, std::min( y, nextY ) ).down;

            if( each == BLOCKED )
                continue;

            nextCost += ( 1.0 + each ) * toMM( std::abs( xs[nextX] - xs[x] ) + std::abs( ys[nextY] - ys[y] ) );
            reach( ( nextY * nx + nextX ) * 4 + next, nextCost, state );
        }
    }

    ROUTE route;

    if( previous[end] < 0 )
    {
        route.problem = "there is no way between the bodies and other nets";
        route.cost = COST::REFUSED;
        return route;
    }

    double length = 0.0;

    for( int state = previous[end]; state >= 0; state = previous[state] )
    {
        const VECTOR2I point( xs[state / 4 % nx], ys[state / 4 / nx] );

        // Passed, neither the start nor the end
        if( state != previous[end] && previous[state] >= 0 )
            route.crossings += DIRECTIONS[state % 4].x ? nodes[state / 4].crossedX : nodes[state / 4].crossedY;

        if( !route.points.empty() )
            length += toMM( ( point - route.points.back() ).EuclideanNorm() );

        // Straight on
        if( route.points.size() > 1 )
        {
            const VECTOR2I before = route.points[route.points.size() - 2];

            if( ( before.x == point.x && route.points.back().x == point.x )
                || ( before.y == point.y && route.points.back().y == point.y ) )
            {
                route.points.pop_back();
            }
        }

        route.points.push_back( point );
    }

    std::ranges::reverse( route.points );
    route.cost = costs[end];

    if( m_atAnyCost )
        return route;

    const VECTOR2I across = aTo - aFrom;
    const double   distance = toMM( std::abs( across.x ) + std::abs( across.y ) );

    if( route.crossings > LIMIT::CROSSINGS )
        route.problem = fmt::format( "a wire would cross {} others", route.crossings );
    else if( length > LIMIT::LENGTH || length > LIMIT::DETOUR * distance + LIMIT::MARGIN )
        route.problem = fmt::format( "a wire would be {:.0f} mm long, for a distance of {:.0f} mm", length, distance );

    if( !route.problem.empty() )
    {
        route.points.clear();
        route.cost = COST::REFUSED;
    }

    return route;
}


void SCH_WIRE_ROUTER::Add( const ROUTE& aRoute )
{
    for( size_t ii = 1; ii < aRoute.points.size(); ++ii )
        m_wires.push_back( { SEG( aRoute.points[ii - 1], aRoute.points[ii] ), false, true } );
}


std::vector<SCH_WIRE_ROUTER::ROUTE>
SCH_WIRE_ROUTER::RouteAll( const std::vector<std::pair<VECTOR2I, VECTOR2I>>& aEnds ) const
{
    // What is drawn first has the choice, so try some orders and take the best.  They depend on the places only.
    std::vector<size_t> order( aEnds.size() );
    std::iota( order.begin(), order.end(), 0 );

    auto distance =
            [&]( size_t aIndex )
            {
                const VECTOR2I across = aEnds[aIndex].second - aEnds[aIndex].first;
                return std::abs( across.x ) + std::abs( across.y );
            };

    std::ranges::sort( order,
                       [&]( size_t aFirst, size_t aSecond )
                       {
                           return std::make_tuple( distance( aFirst ), std::minmax( aEnds[aFirst].first, aEnds[aFirst].second ) )
                                  < std::make_tuple( distance( aSecond ),
                                                     std::minmax( aEnds[aSecond].first, aEnds[aSecond].second ) );
                       } );

    // None may run over the end of another
    SCH_WIRE_ROUTER withEnds( *this );

    for( const auto& [first, second] : aEnds )
    {
        withEnds.m_points.push_back( first );
        withEnds.m_points.push_back( second );
    }

    std::vector<ROUTE>            best;
    double                        bestCost = BLOCKED;
    std::set<std::vector<size_t>> tried;

    auto attempt =
            [&]( const std::vector<size_t>& aOrder )
            {
                std::vector<ROUTE> routes( aEnds.size() );
                SCH_WIRE_ROUTER    router( withEnds );
                double             cost = 0.0;

                for( size_t index : aOrder )
                {
                    routes[index] = router.Route( aEnds[index].first, aEnds[index].second );
                    router.Add( routes[index] );
                    cost += routes[index].cost;
                }

                if( cost < bestCost )
                {
                    best = routes;
                    bestCost = cost;
                }

                return routes;
            };

    attempt( { order.rbegin(), order.rend() } );

    for( int round = 0; round < 6 && tried.insert( order ).second; ++round )
    {
        const std::vector<ROUTE> routes = attempt( order );

        // Those that came off worst go first
        std::ranges::stable_sort( order, std::greater<>(),
                                  [&]( size_t aIndex )
                                  {
                                      return routes[aIndex].cost - toMM( distance( aIndex ) );
                                  } );
    }

    // Whether others may hang on this wire: they end on it, or have none of their own, as they were connected by the rest
    auto isTapped =
            [&]( size_t aIndex )
            {
                const std::vector<VECTOR2I>& way = best[aIndex].points;

                for( size_t other = 0; other < best.size(); ++other )
                {
                    if( other == aIndex )
                        continue;

                    if( best[other].points.empty() )
                    {
                        if( best[other].problem.empty() )
                            return true;

                        continue;
                    }

                    for( const VECTOR2I& end : { best[other].points.front(), best[other].points.back() } )
                    {
                        if( end == aEnds[other].first || end == aEnds[other].second )
                            continue;

                        for( size_t ii = 1; ii < way.size(); ++ii )
                        {
                            if( isOn( SEG( way[ii - 1], way[ii] ), end ) )
                                return true;
                        }
                    }
                }

                return false;
            };

    auto areConnected =
            []( const SCH_WIRE_ROUTER& aRouter, const std::pair<VECTOR2I, VECTOR2I>& aPair )
            {
                const std::vector<bool> connected = aRouter.connectedWires( aPair.first );

                for( size_t ii = 0; ii < connected.size(); ++ii )
                {
                    if( connected[ii] && isOn( aRouter.m_wires[ii].seg, aPair.second ) )
                        return true;
                }

                return aPair.first == aPair.second;
            };

    // Each was drawn without knowing those after it: draw it again among all the others.  So several of a net come to
    // share a straight line.
    for( int round = 0; round < 3; ++round )
    {
        bool isChanged = false;

        for( size_t index : order )
        {
            SCH_WIRE_ROUTER router( withEnds );

            for( size_t other = 0; other < best.size(); ++other )
            {
                if( other != index )
                    router.Add( best[other] );
            }

            const ROUTE route = router.Route( aEnds[index].first, aEnds[index].second );

            if( route.points == best[index].points )
                continue;

            const bool mayDisconnect = isTapped( index );
            router.Add( route );

            // Others may have ended on the wire that is gone
            if( mayDisconnect )
            {
                bool isLost = false;

                for( size_t other = 0; other < best.size() && !isLost; ++other )
                    isLost = best[other].problem.empty() && !areConnected( router, aEnds[other] );

                if( isLost )
                    continue;
            }

            best[index] = route;
            isChanged = true;
        }

        if( !isChanged )
            break;
    }

    return best;
}
