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

#ifndef SCH_WIRING_EDIT_H
#define SCH_WIRING_EDIT_H

#include <deque>
#include <set>
#include <vector>
#include <math/vector2d.h>

class EDA_ITEM;
class SCH_COMMIT;
class SCH_EDIT_FRAME;
class SCH_ITEM;
class SCH_LINE;
class SCH_SCREEN;

/**
 * The wiring edits of #SCH_LINE_WIRE_BUS_TOOL for any sheet, shown or not, and without an editor window.
 *
 * Everything is applied to the screen at once and recorded in the commit.
 */
class SCH_WIRING_EDIT
{
public:
    /// @param aFrame is the editor that has the schematic open, or null.
    SCH_WIRING_EDIT( SCH_COMMIT& aCommit, SCH_SCREEN* aScreen, SCH_EDIT_FRAME* aFrame );

    void Add( SCH_ITEM* aItem );
    void Remove( SCH_ITEM* aItem );

    /// @return the new part, from @p aPoint to where the line ended.
    SCH_LINE* BreakLine( SCH_LINE* aLine, const VECTOR2I& aPoint );

    /**
     * Turns slanted lines into ones with right angles, by ways that join nothing else (see #SCH_WIRE_ROUTER).  Lines whose
     * ends are connected without them are removed.  One stays as it is if there is no such way.
     *
     * @return the added parts.
     */
    std::vector<SCH_LINE*> SquareLines( const std::vector<SCH_LINE*>& aLines, int aGrid );

    /// Adds the wires between these corners, without junctions.
    std::vector<SCH_LINE*> AddWires( const std::vector<VECTOR2I>& aCorners );

    /// Adds a junction and breaks the wires and buses that pass through it.
    void AddJunction( const VECTOR2I& aPoint );

    /// Adds the junctions needed where @p aItems connect, except at the points @p aExcept.
    void AddNeededJunctions( const std::deque<EDA_ITEM*>& aItems, const std::set<VECTOR2I>& aExcept = {} );

    /// Takes out the piece of wire between the two connection points of an item that lies on it.
    void TrimWires( const std::vector<SCH_ITEM*>& aItems );

private:
    SCH_COMMIT&     m_commit;
    SCH_SCREEN*     m_screen;
    SCH_EDIT_FRAME* m_frame;
};

#endif // SCH_WIRING_EDIT_H
