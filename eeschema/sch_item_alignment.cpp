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
