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

#include <sch_wiring_edit.h>

#include <map>
#include <optional>

#include <geometry/seg.h>
#include <sch_commit.h>
#include <sch_edit_frame.h>
#include <sch_junction.h>
#include <sch_line.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_symbol.h>
#include <tool/tool_manager.h>
#include <tools/sch_selection_tool.h>
#include <trigo.h>


SCH_WIRING_EDIT::SCH_WIRING_EDIT( SCH_COMMIT& aCommit, SCH_SCREEN* aScreen, SCH_EDIT_FRAME* aFrame ) :
        m_commit( aCommit ),
        m_screen( aScreen ),
        m_frame( aFrame )
{
}


void SCH_WIRING_EDIT::Add( SCH_ITEM* aItem )
{
    if( m_frame )
        m_frame->AddToScreen( aItem, m_screen );
    else
        m_screen->Append( aItem );

    m_commit.Added( aItem, m_screen );
}


void SCH_WIRING_EDIT::Remove( SCH_ITEM* aItem )
{
    if( m_frame )
        m_frame->RemoveFromScreen( aItem, m_screen );
    else
        m_screen->Remove( aItem );

    m_commit.Removed( aItem, m_screen );
}


SCH_LINE* SCH_WIRING_EDIT::BreakLine( SCH_LINE* aLine, const VECTOR2I& aPoint )
{
    m_commit.Modify( aLine, m_screen );

    SCH_LINE* rest = aLine->BreakAt( &m_commit, aPoint );

    aLine->SetFlags( IS_CHANGED | IS_BROKEN );
    rest->SetFlags( IS_NEW | IS_BROKEN );
    m_screen->Update( aLine );
    Add( rest );

    return rest;
}


/// @return how bad it is to lay a wire along @p aPath, or nothing if that would join something between its ends.
static std::optional<int> pathCost( const SCH_SCREEN* aScreen, const SCH_LINE* aLine,
                                    const std::vector<VECTOR2I>& aPath )
{
    int   cost = aPath.size();
    BOX2I area( aPath.front() );

    for( const VECTOR2I& point : aPath )
        area.Merge( point );

    auto onPath =
            [&]( const VECTOR2I& aPoint )
            {
                for( size_t i = 1; i < aPath.size(); ++i )
                {
                    if( IsPointOnSegment( aPath[i - 1], aPath[i], aPoint ) )
                        return true;
                }

                return false;
            };

    for( SCH_ITEM* item : aScreen->Items().Overlapping( area.GetInflated( 1 ) ) )
    {
        if( item == aLine )
            continue;

        for( const VECTOR2I& point : item->GetConnectionPoints() )
        {
            if( point != aPath.front() && point != aPath.back() && onPath( point ) )
                return std::nullopt;
        }

        if( item->Type() == SCH_LINE_T && item->IsConnectable() )
        {
            const SCH_LINE* line = static_cast<const SCH_LINE*>( item );

            for( size_t i = 1; i < aPath.size(); ++i )
            {
                if( i + 1 < aPath.size() && IsPointOnSegment( line->GetStartPoint(), line->GetEndPoint(), aPath[i] ) )
                    return std::nullopt;

                if( SEG( aPath[i - 1], aPath[i] ).Intersects( SEG( line->GetStartPoint(), line->GetEndPoint() ) ) )
                    cost += 2;
            }
        }
        else if( item->Type() == SCH_SYMBOL_T || item->Type() == SCH_SHEET_T )
        {
            const BOX2I body = item->Type() == SCH_SYMBOL_T
                                       ? static_cast<const SCH_SYMBOL*>( item )->GetBodyBoundingBox()
                                       : static_cast<const SCH_SHEET*>( item )->GetBodyBoundingBox();

            for( size_t i = 1; i < aPath.size(); ++i )
            {
                if( body.GetInflated( -1 ).Intersects( aPath[i - 1], aPath[i] ) )
                    cost += 10;
            }
        }
    }

    return cost;
}


std::vector<SCH_LINE*> SCH_WIRING_EDIT::SquareLine( SCH_LINE* aLine, int aGrid )
{
    const VECTOR2I start = aLine->GetStartPoint();
    const VECTOR2I end = aLine->GetEndPoint();
    const VECTOR2I delta = end - start;

    if( delta.x == 0 || delta.y == 0 )
        return {};

    std::vector<VECTOR2I> best;
    int                   bestCost = 0;

    // Along one axis up to some point, along the other all the way, then the rest
    auto tryBend =
            [&]( const VECTOR2I& aFirst, const VECTOR2I& aSecond )
            {
                std::vector<VECTOR2I> path = { start };

                for( const VECTOR2I& point : { aFirst, aSecond, end } )
                {
                    if( point != path.back() )
                        path.push_back( point );
                }

                std::optional<int> cost = pathCost( m_screen, aLine, path );

                if( cost && ( best.empty() || *cost < bestCost ) )
                {
                    best = path;
                    bestCost = *cost;
                }
            };

    for( int along = 0;; along += aGrid )
    {
        const int x = std::min( along, std::abs( delta.x ) ) * sign( delta.x );
        const int y = std::min( along, std::abs( delta.y ) ) * sign( delta.y );

        tryBend( start + VECTOR2I( x, 0 ), start + VECTOR2I( x, delta.y ) );
        tryBend( start + VECTOR2I( 0, y ), start + VECTOR2I( delta.x, y ) );

        if( along >= std::max( std::abs( delta.x ), std::abs( delta.y ) ) )
            break;
    }

    std::vector<SCH_LINE*> parts;

    for( size_t i = 1; i + 1 < best.size(); ++i )
        parts.push_back( BreakLine( parts.empty() ? aLine : parts.back(), best[i] ) );

    return parts;
}


void SCH_WIRING_EDIT::AddJunction( const VECTOR2I& aPoint )
{
    SCH_JUNCTION* junction = new SCH_JUNCTION( aPoint );

    if( m_screen->GetBus( aPoint ) )
        junction->SetLayer( LAYER_BUS_JUNCTION );

    Add( junction );

    for( SCH_LINE* line : m_screen->GetBusesAndWires( aPoint, true ) )
        BreakLine( line, aPoint );
}


void SCH_WIRING_EDIT::AddNeededJunctions( const std::deque<EDA_ITEM*>& aItems, const std::set<VECTOR2I>& aExcept )
{
    for( const VECTOR2I& point : m_screen->GetNeededJunctions( aItems ) )
    {
        if( !aExcept.contains( point ) )
            AddJunction( point );
    }
}


void SCH_WIRING_EDIT::TrimWires( const std::vector<SCH_ITEM*>& aItems )
{
    for( SCH_ITEM* item : aItems )
    {
        if( !item->IsConnectable() || item->Type() == SCH_LINE_T )
            continue;

        const std::vector<VECTOR2I> points = item->GetConnectionPoints();
        std::vector<SCH_LINE*>      wires;

        for( SCH_ITEM* wire : m_screen->Items().Overlapping( SCH_LINE_T, item->GetBoundingBox() ) )
        {
            if( wire->GetLayer() == LAYER_WIRE && !( wire->GetEditFlags() & ( STRUCT_DELETED | IS_MOVING ) ) )
                wires.push_back( static_cast<SCH_LINE*>( wire ) );
        }

        for( SCH_LINE* wire : wires )
        {
            std::vector<VECTOR2I> on;

            for( const VECTOR2I& point : points )
            {
                if( IsPointOnSegment( wire->GetStartPoint(), wire->GetEndPoint(), point ) )
                    on.push_back( point );
            }

            // Not a wire laid from the one point to the other on purpose
            if( on.size() != 2 || on[0] == on[1] || ( wire->IsEndPoint( on[0] ) && wire->IsEndPoint( on[1] ) ) )
                continue;

            if( ( on[1] - on[0] ).Dot( wire->GetEndPoint() - wire->GetStartPoint() ) < 0 )
                std::swap( on[0], on[1] );

            SCH_LINE* middle = wire->GetStartPoint() == on[0] ? wire : BreakLine( wire, on[0] );

            if( middle->GetEndPoint() != on[1] )
                BreakLine( middle, on[1] );

            Remove( middle );
        }
    }
}


void SCH_COMMIT::ApplyStaged()
{
    SCH_EDIT_FRAME*     frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );
    SCH_SELECTION_TOOL* selTool = m_toolMgr->GetTool<SCH_SELECTION_TOOL>();

    for( COMMIT_LINE& entry : m_entries )
    {
        SCH_ITEM*   item = static_cast<SCH_ITEM*>( entry.m_item );
        SCH_SCREEN* screen = static_cast<SCH_SCREEN*>( entry.m_screen );

        if( entry.m_type & CHT_DONE )
            continue;

        if( ( entry.m_type & CHT_TYPE ) == CHT_ADD )
        {
            if( frame )
                frame->AddToScreen( item, screen );
            else
                screen->Append( item );
        }
        else if( ( entry.m_type & CHT_TYPE ) == CHT_REMOVE )
        {
            if( selTool && item->IsSelected() )
                selTool->RemoveItemFromSel( item, true /* quiet mode */ );

            if( frame )
                frame->RemoveFromScreen( item, screen );
            else
                screen->Remove( item );
        }
        else
        {
            continue;
        }

        entry.m_type = entry.m_type | CHT_DONE;
    }
}


void SCH_COMMIT::finishEdit( const std::vector<COMMIT_LINE>& aPushed )
{
    SCH_EDIT_FRAME* frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );

    std::map<SCH_SCREEN*, std::deque<EDA_ITEM*>> changed;
    std::map<SCH_SCREEN*, std::set<VECTOR2I>>    withoutJunction;

    for( const COMMIT_LINE& entry : aPushed )
    {
        SCH_SCREEN* screen = static_cast<SCH_SCREEN*>( entry.m_screen );

        // SCH_ITEM::Duplicate() stages groups without one
        if( !screen )
            continue;

        if( ( entry.m_type & CHT_TYPE ) != CHT_REMOVE )
            changed[screen].push_back( entry.m_item );
        else if( entry.m_item->Type() == SCH_JUNCTION_T )
            withoutJunction[screen].insert( entry.m_item->GetPosition() );
    }

    for( const auto& [screen, items] : changed )
        SCH_WIRING_EDIT( *this, screen, frame ).AddNeededJunctions( items, withoutJunction[screen] );

    for( const auto& [screen, items] : changed )
    {
        for( EDA_ITEM* edaItem : items )
        {
            SCH_ITEM* item = static_cast<SCH_ITEM*>( edaItem );

            if( m_autoplaceOnPush.contains( item ) && item->GetFieldsAutoplaced() != AUTOPLACE_NONE )
            {
                Modify( item, screen );
                item->AutoplaceFields( screen, AUTOPLACE_MANUAL );
            }
        }
    }

    m_autoplaceOnPush.clear();
}
