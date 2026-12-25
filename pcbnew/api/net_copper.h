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

#ifndef KICAD_NET_COPPER_H
#define KICAD_NET_COPPER_H

#include <optional>
#include <utility>
#include <vector>

#include <math/box2.h>

class CN_ZONE_LAYER;

namespace PNS
{
class ITEM;
class NODE;
typedef void* NET_HANDLE;
}

/**
 * What the copper of a net hangs together to, in a state of the router's world.
 *
 * The board's connectivity won't do, as it knows neither what is staged in a commit nor what the router is about to do.
 *
 * Members are named by an index: first the router's items, then the islands.
 */
class NET_COPPER
{
public:
    /// A piece of a zone's filled copper on one layer
    struct ISLAND
    {
        CN_ZONE_LAYER* fill;
        int            layer;    ///< the router's
    };

    /// Names a pad or an island in any state of the world: the board's item, or the fill, and which part of it
    typedef std::pair<const void*, int> KEY;

    /// The order of the members is the same each time.
    NET_COPPER( PNS::NODE* aNode, PNS::NET_HANDLE aNet, std::vector<ISLAND> aIslands = {} );

    /// Whether the copper of two items of one net touches, by the shapes that the board's connectivity collides
    static bool Touch( const PNS::ITEM* aItem, const PNS::ITEM* aOther );

    static BOX2I BBox( const PNS::ITEM* aItem );

    int Size() const { return m_items.size() + m_islands.size(); }

    /// The router's item, or null for an island
    PNS::ITEM* Item( int aMember ) const { return aMember < (int) m_items.size() ? m_items[aMember] : nullptr; }

    /// Of a member that is no item
    const ISLAND& Island( int aMember ) const { return m_islands[aMember - m_items.size()]; }

    /// None for tracks and vias
    std::optional<KEY> Key( int aMember ) const;

    /// Equal for members that hang together
    int Group( int aMember ) const { return m_group[aMember]; }

    int GroupCount() const { return m_groupCount; }

    /// Without those that are but fill
    int ItemGroupCount() const;

    /// Length of the tracks, and how many vias
    double Length() const;
    int    ViaCount() const;

private:
    std::vector<PNS::ITEM*> m_items;
    std::vector<ISLAND>     m_islands;
    std::vector<int>        m_part;      ///< by item: which of its parent's it is, in order of place
    std::vector<int>        m_group;
    int                     m_groupCount;
};

#endif
