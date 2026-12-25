/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "sch_item_alignment.h"

#include <connectivity/conn_text.h>
#include <sch_item.h>
#include <sch_line.h>
#include <sch_pin.h>
#include <sch_sheet.h>
#include <sch_sheet_pin.h>
#include <sch_screen.h>
#include <sch_symbol.h>
#include <tools/ee_grid_helper.h>

#include <algorithm>
#include <map>
#include <set>


void MoveBendsOffOtherNets( SCH_SCREEN* aScreen, const SCH_SHEET_PATH& aSheet,
                            const std::vector<SCH_BENT_WIRE>& aWires, const VECTOR2I& aGrid )
{
    // A wire, or a connection point as a segment of zero length
    struct OBSTACLE
    {
        const SCH_ITEM*         m_item;
        SEG                     m_seg;
        std::optional<wxString> m_net;
    };

    // The nets as they were before the drag
    SCH_CONNECTIVITY::RENDER_SCOPE renderScope;
    std::vector<OBSTACLE>          obstacles;

    auto addObstacle =
            [&]( const SCH_ITEM* aItem, const VECTOR2I& aStart, const VECTOR2I& aEnd )
            {
                const SCH_ITEM* source = aItem;

                // The parts added by the drag have no net yet
                for( const SCH_BENT_WIRE& wire : aWires )
                {
                    if( aItem == wire.m_bend || aItem == wire.m_rest )
                        source = wire.m_line;
                }

                std::optional<wxString> net;

                // Bus entries belong to the wire as well as to the bus
                if( aItem->Type() != SCH_BUS_WIRE_ENTRY_T )
                    net = source->GetConnectionName( &aSheet );

                obstacles.push_back( { aItem, SEG( aStart, aEnd ), net } );
            };

    for( SCH_ITEM* item : aScreen->Items() )
    {
        // A wire that ends on a bus is not connected to it
        if( !item->IsConnectable() || item->GetLayer() == LAYER_BUS )
            continue;

        if( item->Type() == SCH_SYMBOL_T )
        {
            for( const SCH_PIN* pin : static_cast<SCH_SYMBOL*>( item )->GetPins( &aSheet ) )
                addObstacle( pin, pin->GetPosition(), pin->GetPosition() );
        }
        else if( item->Type() == SCH_SHEET_T )
        {
            for( const SCH_SHEET_PIN* pin : static_cast<SCH_SHEET*>( item )->GetPins() )
                addObstacle( pin, pin->GetPosition(), pin->GetPosition() );
        }
        else if( const std::vector<VECTOR2I> pts = item->GetConnectionPoints(); !pts.empty() )
        {
            addObstacle( item, pts.front(), pts.back() );
        }
    }

    // Wires are connected where one of them ends on the other
    auto touch =
            []( const SEG& a, const SEG& b )
            {
                return a.Contains( b.A ) || a.Contains( b.B ) || b.Contains( a.A ) || b.Contains( a.B );
            };

    for( const SCH_BENT_WIRE& wire : aWires )
    {
        const std::optional<wxString> net = wire.m_line->GetConnectionName( &aSheet );
        const VECTOR2I                joint = wire.m_bend->GetStartPoint();
        const VECTOR2I                corner = wire.m_bend->GetEndPoint();
        const bool                    startIsDragged = wire.m_line->GetEndPoint() == joint;
        const VECTOR2I draggedEnd = startIsDragged ? wire.m_line->GetStartPoint() : wire.m_line->GetEndPoint();
        const VECTOR2I fixedEnd = wire.m_rest->GetEndPoint();

        if( !net || joint == corner || !wire.m_line->IsWire() )
            continue;

        auto touches =
                [&]( const SEG& aSeg, const VECTOR2I& aShift )
                {
                    return touch( aSeg, SEG( draggedEnd, joint + aShift ) )
                           || touch( aSeg, SEG( joint + aShift, corner + aShift ) )
                           || touch( aSeg, SEG( corner + aShift, fixedEnd ) );
                };

        // Off all other nets, with the other connections as they are now
        auto isGood =
                [&]( const VECTOR2I& aShift )
                {
                    for( const auto& [item, seg, itemNet] : obstacles )
                    {
                        if( item == wire.m_line || item == wire.m_bend || item == wire.m_rest )
                            continue;

                        const bool otherNet = itemNet && *itemNet != *net;

                        if( touches( seg, aShift ) != ( !otherNet && touches( seg, VECTOR2I( 0, 0 ) ) ) )
                            return false;
                    }

                    return true;
                };

        if( isGood( VECTOR2I( 0, 0 ) ) )
            continue;

        const bool vertical = joint.x == corner.x;
        const int  grid = vertical ? aGrid.x : aGrid.y;
        const auto [low, high] = vertical ? std::minmax( { draggedEnd.x, fixedEnd.x } )
                                          : std::minmax( { draggedEnd.y, fixedEnd.y } );
        VECTOR2I shift;

        for( int distance = grid; distance < high - low && shift == VECTOR2I( 0, 0 ); distance += grid )
        {
            for( int offset : { distance, -distance } )
            {
                const VECTOR2I candidate = vertical ? VECTOR2I( offset, 0 ) : VECTOR2I( 0, offset );
                const int      position = vertical ? joint.x + offset : joint.y + offset;

                if( position > low && position < high && isGood( candidate ) )
                {
                    shift = candidate;
                    break;
                }
            }
        }

        if( startIsDragged )
            wire.m_line->SetEndPoint( joint + shift );
        else
            wire.m_line->SetStartPoint( joint + shift );

        wire.m_bend->Move( shift );
        wire.m_rest->SetStartPoint( corner + shift );

        for( OBSTACLE& obstacle : obstacles )
        {
            if( obstacle.m_item->Type() == SCH_LINE_T )
                obstacle.m_seg = static_cast<const SCH_LINE*>( obstacle.m_item )->GetSeg();
        }
    }
}


void MoveSchematicItem( EDA_ITEM* aItem, const VECTOR2I& aDelta )
{
    switch( aItem->Type() )
    {
    case SCH_LINE_T:
    {
        SCH_LINE* line = static_cast<SCH_LINE*>( aItem );

        if( aItem->HasFlag( STARTPOINT ) )
            line->MoveStart( aDelta );

        if( aItem->HasFlag( ENDPOINT ) )
            line->MoveEnd( aDelta );

        break;
    }

    case SCH_SHEET_PIN_T:
    {
        SCH_SHEET_PIN* pin = static_cast<SCH_SHEET_PIN*>( aItem );
        pin->SetStoredPos( pin->GetStoredPos() + aDelta );
        pin->ConstrainOnEdge( pin->GetStoredPos(), true );
        break;
    }

    default:
        static_cast<SCH_ITEM*>( aItem )->Move( aDelta );
        break;
    }
}


bool LineEndStaysInDrag( const SCH_SCREEN* aScreen, const SCH_LINE* aLine, const VECTOR2I& aPoint,
                         const SCH_ITEM* aDraggedItem )
{
    // Wires at a bus entry follow it, in particular when it is dragged along with its bus
    bool canLeaveEnd = aDraggedItem->IsType( { SCH_LABEL_LOCATE_ANY_T } )
                       || ( aLine->IsBus() && aDraggedItem->IsType( { SCH_BUS_WIRE_ENTRY_T, SCH_BUS_BUS_ENTRY_T } ) );

    if( !canLeaveEnd || !aLine->IsEndPoint( aPoint ) )
        return false;

    bool held = false;

    for( SCH_ITEM* item : aScreen->Items().Overlapping( aPoint, 1 ) )
    {
        // Skip the wires added for other items dragged off the same point, but not the new halves of split lines
        bool isAddedWire = item->IsNew() && item->HasFlag( SELECTED_BY_DRAG );

        if( item == aDraggedItem || isAddedWire || !item->IsConnected( aPoint ) )
            continue;

        bool isDragged = item->IsSelected() || item->HasFlag( SELECTED_BY_DRAG ) || item->HasSelectedAncestorGroup();

        switch( item->Type() )
        {
        case SCH_BUS_WIRE_ENTRY_T:
        case SCH_BUS_BUS_ENTRY_T:
            held |= !isDragged;
            break;

        case SCH_LINE_T:
        case SCH_SYMBOL_T:
        case SCH_SHEET_T:
            // These take the line along
            if( isDragged )
                return false;

            held |= item != aLine;
            break;

        default:
            break;
        }
    }

    return held;
}


/**
 * @return the direction in which a wire leaves the symbol or sheet pin at \a aPosition, or null if there is no pin.
 */
static VECTOR2I pinDirection( SCH_SCREEN* aScreen, const VECTOR2I& aPosition )
{
    // SCH_SCREEN::GetPin() does not find dragged pins: the RTree still has their items at the old places
    for( SCH_ITEM* item : aScreen->Items() )
    {
        if( item->Type() == SCH_SYMBOL_T )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            if( const SCH_PIN* pin = symbol->GetPin( aPosition ) )
            {
                // The orientation is the direction from the connection point to the body
                switch( pin->PinDrawOrient( symbol->GetTransform() ) )
                {
                case PIN_ORIENTATION::PIN_RIGHT: return VECTOR2I( -1, 0 );
                case PIN_ORIENTATION::PIN_LEFT:  return VECTOR2I( 1, 0 );
                case PIN_ORIENTATION::PIN_UP:    return VECTOR2I( 0, 1 );
                case PIN_ORIENTATION::PIN_DOWN:  return VECTOR2I( 0, -1 );
                default:                         break;
                }
            }
        }
        else if( item->Type() == SCH_SHEET_T )
        {
            if( const SCH_SHEET_PIN* pin = static_cast<SCH_SHEET*>( item )->GetPin( aPosition ) )
            {
                switch( pin->GetSide() )
                {
                case SHEET_SIDE::LEFT:   return VECTOR2I( -1, 0 );
                case SHEET_SIDE::RIGHT:  return VECTOR2I( 1, 0 );
                case SHEET_SIDE::TOP:    return VECTOR2I( 0, -1 );
                case SHEET_SIDE::BOTTOM: return VECTOR2I( 0, 1 );
                default:                 break;
                }
            }
        }
    }

    return VECTOR2I( 0, 0 );
}


void SCH_DRAG_BEND::StraightenAtPin( SCH_SCREEN* aScreen )
{
    m_joint = m_bend->GetStartPoint();
    m_corner = m_bend->GetEndPoint();

    const bool     horizontal = m_joint.y == m_corner.y;
    const VECTOR2I pin = m_line->HasFlag( STARTPOINT ) ? m_line->GetStartPoint() : m_line->GetEndPoint();
    const VECTOR2I corner = horizontal ? VECTOR2I( m_corner.x, pin.y ) : VECTOR2I( pin.x, m_corner.y );

    // Otherwise the wire would run through the symbol, or leave the pin sideways
    if( pinDirection( aScreen, pin ).Dot( corner - pin ) > 0 && tryCorners( aScreen, pin, corner ) )
        return;

    // The same at the end that stays in place
    const VECTOR2I end = m_rest->GetEndPoint();
    const VECTOR2I joint = horizontal ? VECTOR2I( m_joint.x, end.y ) : VECTOR2I( end.x, m_joint.y );

    if( pinDirection( aScreen, end ).Dot( joint - end ) > 0 )
        tryCorners( aScreen, joint, end );
}


bool SCH_DRAG_BEND::tryCorners( SCH_SCREEN* aScreen, const VECTOR2I& aJoint, const VECTOR2I& aCorner )
{
    const VECTOR2I start = m_line->HasFlag( STARTPOINT ) ? m_line->GetStartPoint() : m_line->GetEndPoint();
    const VECTOR2I end = m_rest->GetEndPoint();
    const SEG      newWay[] = { { start, aJoint }, { aJoint, aCorner }, { aCorner, end } };
    const SEG      oldWay[] = { { start, m_joint }, { m_joint, m_corner }, { m_corner, end } };

    auto contains =
            []( const SEG ( &aWay )[3], const VECTOR2I& aPt )
            {
                return aWay[0].Contains( aPt ) || aWay[1].Contains( aPt ) || aWay[2].Contains( aPt );
            };

    auto crosses =
            []( const SEG ( &aWay )[3], const BOX2I& aBox )
            {
                return aBox.Intersects( aWay[0].A, aWay[0].B ) || aBox.Intersects( aWay[1].A, aWay[1].B )
                       || aBox.Intersects( aWay[2].A, aWay[2].B );
            };

    BOX2I area = BOX2I::ByCorners( start, end );
    area.Merge( m_joint );
    area.Merge( m_corner );
    area.Merge( aJoint );
    area.Merge( aCorner );

    auto isInTheWay =
            [&]( SCH_ITEM* aItem )
            {
                if( aItem->Type() != SCH_SYMBOL_T && aItem->Type() != SCH_SHEET_T )
                    return false;

                BOX2I body = aItem->Type() == SCH_SYMBOL_T ? static_cast<SCH_SYMBOL*>( aItem )->GetBodyBoundingBox()
                                                           : static_cast<SCH_SHEET*>( aItem )->GetBodyBoundingBox();

                // Wires along the outline are fine
                body.Inflate( -1 );

                return crosses( newWay, body ) && !crosses( oldWay, body );
            };

    // The RTree still has the dragged items at their old places, so these are checked below
    for( SCH_ITEM* item : aScreen->Items().Overlapping( area ) )
    {
        if( isInTheWay( item ) )
            return false;
    }

    // Don't connect to anything on the new way, nor leave a label or bus entry behind on the old one
    for( SCH_ITEM* item : aScreen->Items() )
    {
        if( !item->IsConnectable() || item == m_line || item == m_bend || item == m_rest )
            continue;

        if( item->IsMoving() && isInTheWay( item ) )
            return false;

        // The new corner would connect to the middle of another wire
        if( item->Type() == SCH_LINE_T )
        {
            const SEG seg = static_cast<SCH_LINE*>( item )->GetSeg();

            if( ( seg.Contains( aJoint ) && !contains( oldWay, aJoint ) )
                || ( seg.Contains( aCorner ) && !contains( oldWay, aCorner ) ) )
            {
                return false;
            }
        }

        const bool staysOnWire = item->IsType( { SCH_LABEL_LOCATE_ANY_T, SCH_BUS_WIRE_ENTRY_T, SCH_BUS_BUS_ENTRY_T } );

        for( const VECTOR2I& pt : item->GetConnectionPoints() )
        {
            if( !area.Contains( pt ) )
                continue;

            const bool onNewWay = contains( newWay, pt );
            const bool onOldWay = contains( oldWay, pt );

            if( onNewWay ? !onOldWay : onOldWay && staysOnWire )
                return false;
        }
    }

    setCorners( aJoint, aCorner );
    return true;
}


void SCH_DRAG_BEND::setCorners( const VECTOR2I& aJoint, const VECTOR2I& aCorner )
{
    if( m_line->HasFlag( STARTPOINT ) )
        m_line->SetEndPoint( aJoint );
    else
        m_line->SetStartPoint( aJoint );

    m_bend->SetStartPoint( aJoint );
    m_bend->SetEndPoint( aCorner );
    m_rest->SetStartPoint( aCorner );
}


void AlignSchematicItemsToGrid( SCH_SCREEN* aScreen,
                                const std::vector<EDA_ITEM*>& aItems,
                                EE_GRID_HELPER& aGrid,
                                GRID_HELPER_GRIDS aSelectionGrid,
                                const SCH_ALIGNMENT_CALLBACKS& aCallbacks )
{
    // When both sheets are selected, wires drag with pins. When only one sheet is selected,
    // pins stay at the original Y so wires stretch horizontally without skewing. When wires
    // are also selected, they align independently and pins follow their endpoints.
    //
    // We record original wire endpoints and query the R-tree before moving each sheet, then
    // update storedPos after the move to prevent double-movement.
    struct WireEndpoint
    {
        SCH_LINE* wire;
        int       endpointFlag;  // STARTPOINT or ENDPOINT
    };
    std::map<VECTOR2I, std::vector<WireEndpoint>> pinPosToWires;

    // Wires may move while processing earlier sheets, so we save their original positions.
    struct OriginalWireEndpoints
    {
        VECTOR2I start;
        VECTOR2I end;
    };
    std::map<SCH_LINE*, OriginalWireEndpoints> originalWireEndpoints;

    for( SCH_ITEM* item : aScreen->Items().OfType( SCH_LINE_T ) )
    {
        SCH_LINE* line = static_cast<SCH_LINE*>( item );
        originalWireEndpoints[line] = { line->GetStartPoint(), line->GetEndPoint() };
    }

    std::set<VECTOR2I> selectedSheetPinPositions;

    for( EDA_ITEM* item : aItems )
    {
        if( item->Type() == SCH_SHEET_T )
        {
            SCH_SHEET* sheet = static_cast<SCH_SHEET*>( item );

            for( SCH_SHEET_PIN* pin : sheet->GetPins() )
                selectedSheetPinPositions.insert( pin->GetPosition() );
        }
    }

    for( EDA_ITEM* item : aItems )
    {
        if( item->Type() == SCH_LINE_T )
        {
            SCH_LINE* line = static_cast<SCH_LINE*>( item );

            if( selectedSheetPinPositions.count( line->GetStartPoint() ) )
                pinPosToWires[line->GetStartPoint()].push_back( { line, STARTPOINT } );

            if( selectedSheetPinPositions.count( line->GetEndPoint() ) )
                pinPosToWires[line->GetEndPoint()].push_back( { line, ENDPOINT } );
        }
    }

    for( EDA_ITEM* item : aItems )
    {
        if( item->Type() == SCH_LINE_T )
        {
            SCH_LINE*             line = static_cast<SCH_LINE*>( item );
            std::vector<int>      flags{ STARTPOINT, ENDPOINT };
            std::vector<VECTOR2I> pts{ line->GetStartPoint(), line->GetEndPoint() };

            for( int ii = 0; ii < 2; ++ii )
            {
                EDA_ITEMS drag_items{ item };
                line->ClearFlags();
                line->SetFlags( SELECTED );
                line->SetFlags( flags[ii] );

                if( aCallbacks.m_getConnectedDragItems )
                    aCallbacks.m_getConnectedDragItems( line, pts[ii], drag_items );

                std::set<EDA_ITEM*> unique_items( drag_items.begin(), drag_items.end() );

                VECTOR2I delta = aGrid.AlignGrid( pts[ii], aSelectionGrid ) - pts[ii];

                if( delta != VECTOR2I( 0, 0 ) )
                {
                    for( EDA_ITEM* dragItem : unique_items )
                    {
                        if( dragItem->GetParent() && dragItem->GetParent()->IsSelected() )
                            continue;

                        aCallbacks.m_doMoveItem( dragItem, delta );
                    }
                }
            }
        }
        else if( item->Type() == SCH_FIELD_T || item->Type() == SCH_TEXT_T )
        {
            VECTOR2I delta = aGrid.AlignGrid( item->GetPosition(), aSelectionGrid )
                             - item->GetPosition();

            if( delta != VECTOR2I( 0, 0 ) )
                aCallbacks.m_doMoveItem( item, delta );
        }
        else if( item->Type() == SCH_SHEET_T )
        {
            SCH_SHEET* sheet = static_cast<SCH_SHEET*>( item );
            VECTOR2I   topLeft = sheet->GetPosition();
            VECTOR2I   bottomRight = topLeft + sheet->GetSize();
            VECTOR2I   tl_delta = aGrid.AlignGrid( topLeft, aSelectionGrid ) - topLeft;
            VECTOR2I   br_delta = aGrid.AlignGrid( bottomRight, aSelectionGrid ) - bottomRight;

            // Query connected items before moving the sheet since R-tree needs original positions.
            std::map<SCH_SHEET_PIN*, VECTOR2I> originalPinPositions;
            std::map<SCH_SHEET_PIN*, EDA_ITEMS> pinDragItems;

            for( SCH_SHEET_PIN* pin : sheet->GetPins() )
            {
                originalPinPositions[pin] = pin->GetPosition();

                if( aCallbacks.m_getConnectedDragItems )
                    aCallbacks.m_getConnectedDragItems( pin, pin->GetPosition(), pinDragItems[pin] );
            }

            if( tl_delta != VECTOR2I( 0, 0 ) || br_delta != VECTOR2I( 0, 0 ) )
            {
                aCallbacks.m_doMoveItem( sheet, tl_delta );

                VECTOR2I newSize = (VECTOR2I) sheet->GetSize() - tl_delta + br_delta;
                sheet->SetSize( VECTOR2I( newSize.x, newSize.y ) );

                if( aCallbacks.m_updateItem )
                    aCallbacks.m_updateItem( sheet );
            }

            for( SCH_SHEET_PIN* pin : sheet->GetPins() )
            {
                pin->SetStoredPos( pin->GetPosition() );
            }

            for( SCH_SHEET_PIN* pin : sheet->GetPins() )
            {
                VECTOR2I originalPos = originalPinPositions[pin];
                VECTOR2I pinPos = pin->GetPosition();
                VECTOR2I targetPos;
                bool     canDragWires = true;

                // If the pin was connected to a selected wire, follow that wire's aligned position.
                auto it = pinPosToWires.find( originalPos );

                if( it != pinPosToWires.end() && !it->second.empty() )
                {
                    WireEndpoint& we = it->second[0];

                    if( we.endpointFlag == STARTPOINT )
                        targetPos = we.wire->GetStartPoint();
                    else
                        targetPos = we.wire->GetEndPoint();
                }
                else
                {
                    // Check if any connected wire has its other end at an unselected item.
                    for( EDA_ITEM* dragItem : pinDragItems[pin] )
                    {
                        if( dragItem->Type() != SCH_LINE_T )
                            continue;

                        SCH_LINE* wire = static_cast<SCH_LINE*>( dragItem );
                        auto      origIt = originalWireEndpoints.find( wire );

                        if( origIt == originalWireEndpoints.end() )
                            continue;

                        VECTOR2I otherEnd = ( origIt->second.start == originalPos )
                                                    ? origIt->second.end
                                                    : origIt->second.start;

                        if( selectedSheetPinPositions.find( otherEnd )
                            == selectedSheetPinPositions.end() )
                        {
                            canDragWires = false;
                            break;
                        }
                    }

                    if( !canDragWires && !pinDragItems[pin].empty() )
                    {
                        // Keep pin at original Y so the wire stretches horizontally without skewing.
                        targetPos = VECTOR2I( pinPos.x, originalPos.y );
                    }
                    else
                    {
                        targetPos = aGrid.AlignGrid( pinPos, aSelectionGrid );
                    }
                }

                VECTOR2I delta = targetPos - pinPos;
                VECTOR2I totalDelta = targetPos - originalPos;

                if( delta != VECTOR2I( 0, 0 ) )
                    aCallbacks.m_doMoveItem( pin, delta );

                for( EDA_ITEM* dragItem : pinDragItems[pin] )
                {
                    if( dragItem->GetParent() && dragItem->GetParent()->IsSelected() )
                        continue;

                    if( totalDelta != VECTOR2I( 0, 0 ) )
                        aCallbacks.m_doMoveItem( dragItem, totalDelta );
                }
            }
        }
        else
        {
            SCH_ITEM*             schItem = static_cast<SCH_ITEM*>( item );
            std::vector<VECTOR2I> connections = schItem->GetConnectionPoints();
            EDA_ITEMS             drag_items;

            if( aCallbacks.m_getConnectedDragItems )
            {
                for( const VECTOR2I& point : connections )
                    aCallbacks.m_getConnectedDragItems( schItem, point, drag_items );
            }

            std::map<VECTOR2I, int> shifts;
            VECTOR2I                most_common( 0, 0 );
            int                     max_count = 0;

            for( const VECTOR2I& conn : connections )
            {
                VECTOR2I gridpt = aGrid.AlignGrid( conn, aSelectionGrid ) - conn;

                shifts[gridpt]++;

                if( shifts[gridpt] > max_count )
                {
                    most_common = gridpt;
                    max_count = shifts[most_common];
                }
            }

            if( most_common != VECTOR2I( 0, 0 ) )
            {
                aCallbacks.m_doMoveItem( item, most_common );

                for( EDA_ITEM* dragItem : drag_items )
                {
                    if( dragItem->GetParent() && dragItem->GetParent()->IsSelected() )
                        continue;

                    aCallbacks.m_doMoveItem( dragItem, most_common );
                }
            }
        }
    }
}


void SCH_DRAG_CONNECTOR::SetRoute( const VECTOR2I& aFirstBend, const VECTOR2I& aSecondBend )
{
    m_wires[0]->SetEndPoint( aFirstBend );
    m_wires[1]->SetStartPoint( aFirstBend );
    m_wires[1]->SetEndPoint( aSecondBend );
    m_wires[2]->SetStartPoint( aSecondBend );
}


void RouteDragConnectors( SCH_SCREEN* aScreen, const SCH_SHEET_PATH& aSheet,
                          std::vector<SCH_DRAG_CONNECTOR>& aConnectors, const VECTOR2I& aGrid )
{
    // The nets as they were before the drag
    SCH_CONNECTIVITY::RENDER_SCOPE renderScope;

    // Wires with their nets, and connection points as segments of zero length
    std::vector<std::pair<SEG, std::optional<wxString>>> obstacles;
    std::vector<std::pair<SEG, std::optional<wxString>>> routes;
    std::set<const SCH_ITEM*>                            connectorWires;
    bool                                                 allStraight = false;

    for( const SCH_DRAG_CONNECTOR& connector : aConnectors )
    {
        connectorWires.insert( std::begin( connector.m_wires ), std::end( connector.m_wires ) );
        connectorWires.insert( connector.m_draggedLine );

        // A dragged wire may be routed later, but most of it stays where it is
        if( const SCH_LINE* line = connector.m_draggedLine )
            obstacles.emplace_back( SEG( line->GetStartPoint(), line->GetEndPoint() ), connector.m_net );
    }

    auto addObstacle =
            [&]( const SCH_ITEM* aItem, const VECTOR2I& aStart, const VECTOR2I& aEnd )
            {
                obstacles.emplace_back( SEG( aStart, aEnd ), aItem->GetConnectionName( &aSheet ) );
            };

    for( SCH_ITEM* item : aScreen->Items() )
    {
        if( !item->IsConnectable() || connectorWires.contains( item ) )
            continue;

        if( item->Type() == SCH_SYMBOL_T )
        {
            for( const SCH_PIN* pin : static_cast<SCH_SYMBOL*>( item )->GetPins( &aSheet ) )
                addObstacle( pin, pin->GetPosition(), pin->GetPosition() );
        }
        else if( item->Type() == SCH_SHEET_T )
        {
            for( const SCH_SHEET_PIN* pin : static_cast<SCH_SHEET*>( item )->GetPins() )
                addObstacle( pin, pin->GetPosition(), pin->GetPosition() );
        }
        else if( const std::vector<VECTOR2I> pts = item->GetConnectionPoints(); !pts.empty() )
        {
            addObstacle( item, pts.front(), pts.back() );
        }
    }

    // Wires are connected where one of them ends on the other
    auto touch =
            []( const SEG& a, const SEG& b )
            {
                return a.Contains( b.A ) || a.Contains( b.B ) || b.Contains( a.A ) || b.Contains( a.B );
            };

    const VECTOR2I dragDelta = aConnectors.front().m_wires[0]->GetStartPoint()
                               - aConnectors.front().m_wires[2]->GetEndPoint();

    // Neighbours don't cross each other if the foremost one in the direction of the drag bends first
    std::sort( aConnectors.begin(), aConnectors.end(),
               [&]( const SCH_DRAG_CONNECTOR& a, const SCH_DRAG_CONNECTOR& b )
               {
                   return dragDelta.Dot( a.m_wires[2]->GetEndPoint() ) > dragDelta.Dot( b.m_wires[2]->GetEndPoint() );
               } );

    for( SCH_DRAG_CONNECTOR& connector : aConnectors )
    {
        const VECTOR2I     start = connector.m_wires[0]->GetStartPoint();
        const VECTOR2I     anchor = connector.m_wires[2]->GetEndPoint();
        const VECTOR2I     delta = start - anchor;
        const SCH_LINE*    line = connector.m_draggedLine;
        const VECTOR2I     lineEnd = line ? line->GetStartPoint() + line->GetEndPoint() - start : start;
        std::vector<BOX2I> bodies;
        std::vector<SEG>   otherNets;
        VECTOR2I           pinInward;    // 0,0 if the anchor is not a pin

        for( SCH_ITEM* item : aScreen->Items() )
        {
            if( ( item->Type() != SCH_SYMBOL_T && item->Type() != SCH_SHEET_T )
                || ( !item->IsConnected( start ) && !item->IsConnected( anchor ) ) )
            {
                continue;
            }

            BOX2I body = item->Type() == SCH_SYMBOL_T ? static_cast<SCH_SYMBOL*>( item )->GetBodyBoundingBox()
                                                      : static_cast<SCH_SHEET*>( item )->GetBodyBoundingBox();

            // Wires along the outline are fine
            body.Inflate( -aGrid.x / 4, -aGrid.y / 4 );

            if( item->IsConnected( anchor ) )
            {
                pinInward = body.GetCenter() - anchor;
                ( anchor.y > body.GetTop() && anchor.y < body.GetBottom() ? pinInward.y : pinInward.x ) = 0;
            }

            // A wire that ends inside can't avoid it
            if( !body.Contains( start ) && !body.Contains( anchor ) )
                bodies.push_back( body );
        }

        // All routes stay in here.  Those of a wire bend up to half its length from the anchor
        BOX2I area = BOX2I::ByCorners( start, anchor );
        area.Merge( anchor + lineEnd - start );

        auto isInTheWay =
                [&]( const SEG& aSeg, const std::optional<wxString>& aNet )
                {
                    return ( !aNet || aNet != connector.m_net )
                           && area.Intersects( BOX2I::ByCorners( aSeg.A, aSeg.B ) );
                };

        // What the ends are dropped on can't be avoided
        for( const auto& [seg, net] : obstacles )
        {
            if( isInTheWay( seg, net ) && !seg.Contains( start ) && !seg.Contains( anchor ) )
                otherNets.push_back( seg );
        }

        for( const auto& [seg, net] : routes )
        {
            if( isInTheWay( seg, net ) )
                otherNets.push_back( seg );
        }

        // Where the dragged wire will end, see JoinDragConnectors()
        VECTOR2I joint = start;

        // A route leaves the anchor along one axis and crosses over to the dragged item after aOffset
        auto tryRoute =
                [&]( bool aHorizontal, int aOffset )
                {
                    VECTOR2I bends[] = { start, anchor };

                    for( VECTOR2I& bend : bends )
                        ( aHorizontal ? bend.x : bend.y ) = ( aHorizontal ? anchor.x : anchor.y ) + aOffset;

                    VECTOR2I from = start;

                    if( line && SEG( line->GetStartPoint(), line->GetEndPoint() ).Contains( bends[0] ) )
                        from = bends[0];

                    for( const SEG& seg :
                         { SEG( from, bends[0] ), SEG( bends[0], bends[1] ), SEG( bends[1], anchor ) } )
                    {
                        for( const BOX2I& body : bodies )
                        {
                            if( body.Intersects( seg.A, seg.B ) )
                                return false;
                        }

                        for( const SEG& other : otherNets )
                        {
                            if( touch( seg, other ) )
                                return false;
                        }
                    }

                    connector.SetRoute( bends[0], bends[1] );
                    joint = from;
                    return true;
                };

        // Tries bends at each grid step from the anchor
        auto tryBends =
                [&]( bool aHorizontal, int aLength )
                {
                    const int grid = aHorizontal ? aGrid.x : aGrid.y;

                    for( int offset = grid; offset <= std::abs( aLength ); offset += grid )
                    {
                        if( tryRoute( aHorizontal, aLength > 0 ? offset : -offset ) )
                            return true;
                    }

                    return false;
                };

        bool routed = false;

        if( line )
        {
            // Shift the wire sideways.  Half of it is left for the connector at its other end
            const bool     horizontal = line->Angle().IsHorizontal();
            const bool     fromPin = ( horizontal ? pinInward.x : pinInward.y ) != 0;
            const VECTOR2I length = lineEnd - start;

            routed = ( !fromPin && tryRoute( horizontal, 0 ) )
                     || tryBends( horizontal, ( horizontal ? length.x : length.y ) / 2 ) || tryRoute( horizontal, 0 );
        }
        else
        {
            bool horizontal = connector.m_wires[0]->GetStoredAngle().IsHorizontal();

            // Out of the pin if possible, else sideways
            if( pinInward != VECTOR2I( 0, 0 ) )
                horizontal = ( pinInward.x != 0 ) == ( pinInward.Dot( delta ) <= 0 );

            routed = tryRoute( horizontal, horizontal ? delta.x : delta.y ) || tryRoute( horizontal, 0 )
                     || tryBends( horizontal, horizontal ? delta.x : delta.y )
                     || tryBends( !horizontal, horizontal ? delta.y : delta.x );
        }

        if( !routed )
        {
            connector.SetRoute( anchor, anchor );

            // Straight lines never touch each other, but one may hit the bend of a neighbour
            for( const auto& [seg, net] : routes )
                allStraight |= isInTheWay( seg, net ) && touch( seg, SEG( start, anchor ) );
        }

        for( const SEG& seg : { SEG( lineEnd, joint ), SEG( joint, connector.m_wires[1]->GetStartPoint() ),
                                SEG( connector.m_wires[1]->GetStartPoint(), connector.m_wires[1]->GetEndPoint() ),
                                SEG( connector.m_wires[1]->GetEndPoint(), anchor ) } )
        {
            routes.emplace_back( seg, connector.m_net );
        }
    }

    if( allStraight )
    {
        for( SCH_DRAG_CONNECTOR& connector : aConnectors )
            connector.SetRoute( connector.m_wires[2]->GetEndPoint(), connector.m_wires[2]->GetEndPoint() );
    }
}


void JoinDragConnectors( SCH_SCREEN* aScreen, const std::vector<SCH_DRAG_CONNECTOR>& aConnectors )
{
    // All are found before any wire is changed, as the new ends don't count
    std::vector<std::pair<const SCH_DRAG_CONNECTOR*, VECTOR2I>> joints;

    for( const SCH_DRAG_CONNECTOR& connector : aConnectors )
    {
        const SCH_LINE* line = connector.m_draggedLine;
        const SCH_LINE* wire = connector.m_wires[0];

        if( !line || !line->IsEndPoint( wire->GetStartPoint() ) || !line->IsParallel( wire ) )
            continue;

        const VECTOR2I start = wire->GetStartPoint();
        const VECTOR2I otherEnd = line->GetStartPoint() + line->GetEndPoint() - start;
        VECTOR2I       joint = wire->GetEndPoint();

        // Not a search by position: during a drag the RTree still has the dragged items at their old places
        for( const SCH_ITEM* item : aScreen->Items() )
        {
            if( item == line || item == wire || !( item->IsSelected() || item->HasSelectedAncestorGroup() ) )
                continue;

            std::vector<VECTOR2I> points;

            if( item->Type() == SCH_LINE_T )
                static_cast<const SCH_LINE*>( item )->GetSelectedPoints( points );
            else
                points = item->GetConnectionPoints();

            for( const VECTOR2I& pt : points )
            {
                if( pt != otherEnd && SEG( start, otherEnd ).Contains( pt ) && SEG( start, joint ).Contains( pt ) )
                    joint = pt;
            }
        }

        joints.emplace_back( &connector, joint );
    }

    for( const auto& [connector, joint] : joints )
    {
        SCH_LINE* line = connector->m_draggedLine;
        SCH_LINE* wire = connector->m_wires[0];

        if( line->GetStartPoint() == wire->GetStartPoint() )
            line->SetStartPoint( joint );
        else
            line->SetEndPoint( joint );

        wire->SetStartPoint( joint );
    }
}
