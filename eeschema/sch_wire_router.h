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

#ifndef SCH_WIRE_ROUTER_H
#define SCH_WIRE_ROUTER_H

#include <map>
#include <string>
#include <utility>
#include <vector>

#include <geometry/seg.h>
#include <math/box2.h>
#include <math/vector2d.h>

class SCH_LINE;
class SCH_PIN;
class SCH_SCREEN;
class SCH_SHEET_PATH;
class SCH_SHEET_PIN;
class SCH_SYMBOL;

/**
 * Finds ways for wires as a tidy person would draw them: along the grid, with few bends and crossings, round bodies and
 * texts, and joining nothing but the two ends.
 *
 * It works on a copy of the sheet's geometry and changes nothing.
 */
class SCH_WIRE_ROUTER
{
public:
    struct ROUTE
    {
        /// The corners, ends included.  Empty if the ends are connected already, or if there is a problem.  The ends may be
        /// other points of the wires that are at the wanted ones.
        std::vector<VECTOR2I> points;

        int    crossings = 0;
        double cost = 0.0;

        /// Why a wire is no good here
        std::string problem;
    };

    /**
     * @param aSheet is the instance of the screen whose texts and units count.
     * @param aIgnored are wires to be replaced.
     * @param aAtAnyCost is for wires that must be: if need be they are long, or go over bodies.
     */
    SCH_WIRE_ROUTER( SCH_SCREEN& aScreen, const SCH_SHEET_PATH& aSheet, int aGrid,
                     const std::vector<SCH_LINE*>& aIgnored = {}, bool aAtAnyCost = false );

    /// Finds the way of one wire.
    ROUTE Route( const VECTOR2I& aFrom, const VECTOR2I& aTo ) const;

    /// Makes a found way part of the geometry.
    void Add( const ROUTE& aRoute );

    /**
     * Finds the ways of several wires which take account of each other.  In which order they are given makes no
     * difference.  The geometry stays as it is.
     */
    std::vector<ROUTE> RouteAll( const std::vector<std::pair<VECTOR2I, VECTOR2I>>& aEnds ) const;

    /// @return the direction in which a wire leaves a pin of a symbol, or one of a sheet: (1, 0) is right, (0, 1) down.
    static VECTOR2I ExitOf( const SCH_PIN& aPin, const SCH_SYMBOL& aSymbol );
    static VECTOR2I ExitOf( const SCH_SHEET_PIN& aPin );

private:
    struct WIRE
    {
        SEG  seg;
        bool isBus;
        bool isRouted; ///< Its ends make a junction where they meet another wire
    };

    /// @return for each wire whether it is connected to @p aPoint by others.
    std::vector<bool> connectedWires( const VECTOR2I& aPoint ) const;

    int                          m_grid;
    bool                         m_atAnyCost;
    std::vector<BOX2I>           m_bodies;
    std::vector<BOX2I>           m_blocked; ///< The bodies, without the ways from pins that end inside
    std::vector<BOX2I>           m_texts;
    std::vector<SEG>             m_pinLines;
    std::vector<WIRE>            m_wires;
    std::vector<VECTOR2I>        m_points; ///< Where something other than a wire connects
    std::map<VECTOR2I, VECTOR2I> m_exits;  ///< The direction in which a wire leaves a pin
};

#endif // SCH_WIRE_ROUTER_H
