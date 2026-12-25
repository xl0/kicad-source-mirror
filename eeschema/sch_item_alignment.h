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

#ifndef SCH_ITEM_ALIGNMENT_H
#define SCH_ITEM_ALIGNMENT_H

#include <functional>
#include <optional>
#include <vector>
#include <math/vector2d.h>
#include <tool/grid_helper.h>
#include <wx/string.h>

class EDA_ITEM;
class SCH_ITEM;
class SCH_LINE;
class SCH_SCREEN;
class SCH_SHEET_PATH;
class EE_GRID_HELPER;

using EDA_ITEMS = std::vector<EDA_ITEM*>;


/**
 * Callbacks for alignment operations.
 *
 * These allow the alignment logic to be separated from the tool infrastructure,
 * making it testable in isolation.
 */
struct SCH_ALIGNMENT_CALLBACKS
{
    /**
     * Callback to move an item by a delta.
     * Responsible for committing the change and updating the display.
     */
    std::function<void( EDA_ITEM* aItem, const VECTOR2I& aDelta )> m_doMoveItem;

    /**
     * Callback to get items connected to a given item at a specific point.
     * These are the "drag items" that should move along with the primary item.
     */
    std::function<void( SCH_ITEM* aItem, const VECTOR2I& aPoint, EDA_ITEMS& aList )> m_getConnectedDragItems;

    /**
     * Optional callback to update an item's display after modification.
     * Used for operations like SetSize that don't go through m_doMoveItem.
     */
    std::function<void( EDA_ITEM* aItem )> m_updateItem;
};


/**
 * The three parts of a wire that a drag has bent by moving one end of it sideways.
 */
struct SCH_BENT_WIRE
{
    SCH_LINE* m_line;   ///< What is left of the wire at the dragged end, may have no length
    SCH_LINE* m_bend;   ///< At a right angle to it, from m_line to m_rest
    SCH_LINE* m_rest;   ///< Where the wire was, from m_bend to the end that stays in place
};


/**
 * Get wires bent by a drag off the wires and pins of other nets.
 *
 * The bend is shifted along the wire to the nearest place where no part of the wire touches another net.
 * If there is none it stays.
 *
 * @param aGrid The distance between the places to try
 */
void MoveBendsOffOtherNets( SCH_SCREEN* aScreen, const SCH_SHEET_PATH& aSheet,
                            const std::vector<SCH_BENT_WIRE>& aWires, const VECTOR2I& aGrid );


/**
 * Move a schematic item by a delta.
 *
 * This function implements the move logic for different item types, matching
 * the behavior of SCH_MOVE_TOOL::moveItem in DRAG mode:
 * - SCH_LINE_T: Moves only flagged endpoints (STARTPOINT/ENDPOINT)
 * - SCH_SHEET_PIN_T: Uses SetStoredPos + ConstrainOnEdge
 * - Other items: Calls Move()
 *
 * @param aItem The item to move
 * @param aDelta The movement delta
 */
void MoveSchematicItem( EDA_ITEM* aItem, const VECTOR2I& aDelta );


/**
 * Whether the end of \a aLine at \a aPoint stays in place when a label or bus entry is dragged off it.
 *
 * It does if another line, a pin or a bus entry holds it there, unless a line or pin at that point is dragged too.
 * Wires always follow a bus entry.
 */
bool LineEndStaysInDrag( const SCH_SCREEN* aScreen, const SCH_LINE* aLine, const VECTOR2I& aPoint,
                         const SCH_ITEM* aDraggedItem );


/**
 * The three parts of a wire that a drag has bent by moving one end of it sideways.
 */
struct SCH_DRAG_BEND
{
    /**
     * Let the wire go straight out of the dragged pin to where it was before, or else out of the pin at the end that
     * stays in place to the level of the dragged end, if that way is free.
     */
    void StraightenAtPin( SCH_SCREEN* aScreen );

    /**
     * Undo StraightenAtPin(), so that the drag goes on from the bend it made itself.
     */
    void Restore() { setCorners( m_joint, m_corner ); }

    SCH_LINE* m_line;      ///< What is left of the wire at the dragged pin, may have no length
    SCH_LINE* m_bend;      ///< At a right angle to it, from m_line to m_rest
    SCH_LINE* m_rest;      ///< Where the wire was, from m_bend to the end that stays in place
    VECTOR2I  m_joint{};   ///< Where m_line and m_bend meet after Restore()
    VECTOR2I  m_corner{};  ///< Where m_bend and m_rest meet after Restore()

private:
    bool tryCorners( SCH_SCREEN* aScreen, const VECTOR2I& aJoint, const VECTOR2I& aCorner );
    void setCorners( const VECTOR2I& aJoint, const VECTOR2I& aCorner );
};


/**
 * Align a set of schematic items to the grid.
 *
 * This function implements the core alignment logic used by the "Align Items to Grid"
 * action. It handles different item types appropriately: lines align their endpoints,
 * sheets align their corners and resize, sheet pins align to grid while maintaining
 * connectivity with their connected wires, etc.
 *
 * @param aScreen The schematic screen containing the items
 * @param aItems The items to align (typically the current selection)
 * @param aGrid The grid helper used for alignment calculations
 * @param aSelectionGrid The grid type to use for alignment
 * @param aCallbacks Callbacks for moving items and getting connected drag items
 */
void AlignSchematicItemsToGrid( SCH_SCREEN* aScreen,
                                const std::vector<EDA_ITEM*>& aItems,
                                EE_GRID_HELPER& aGrid,
                                GRID_HELPER_GRIDS aSelectionGrid,
                                const SCH_ALIGNMENT_CALLBACKS& aCallbacks );


/**
 * The wires added by a drag between an item that stays in place (the anchor) and a dragged item.
 */
struct SCH_DRAG_CONNECTOR
{
    SCH_LINE*               m_wires[3];     ///< From the dragged item to the anchor.  Null lines if there is no bend
    SCH_LINE*               m_draggedLine;  ///< The dragged item if it is an orthogonal wire, else nullptr
    std::optional<wxString> m_net;          ///< Name of the net before the drag, if known

    void SetRoute( const VECTOR2I& aFirstBend, const VECTOR2I& aSecondBend );
};


/**
 * Lay out drag connectors with horizontal and vertical segments.
 *
 * A connector takes the first route that touches no other net and does not cross the symbols or sheets at its ends:
 * one of the two corners, or else bends on the way.  If there is none it becomes a straight line.
 *
 * @param aGrid The distance between alternative bends
 */
void RouteDragConnectors( SCH_SCREEN* aScreen, const SCH_SHEET_PATH& aSheet,
                          std::vector<SCH_DRAG_CONNECTOR>& aConnectors, const VECTOR2I& aGrid );


/**
 * Let dragged wires end at the bends of their connectors instead of overlapping them, or at the outermost dragged label
 * or other item on the wire beyond the bend.
 */
void JoinDragConnectors( SCH_SCREEN* aScreen, const std::vector<SCH_DRAG_CONNECTOR>& aConnectors );


#endif // SCH_ITEM_ALIGNMENT_H
