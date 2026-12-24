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

#include <api/net_copper.h>

#include <algorithm>
#include <map>
#include <numeric>
#include <set>

#include <api/api_router_iface.h>
#include <connectivity/connectivity_items.h>
#include <router/pns_arc.h>
#include <router/pns_node.h>
#include <router/pns_segment.h>


/// Whether two items touch as the board's connectivity sees it: with an anchor of one on the other
static bool touch( const PNS::ITEM* aItem, const PNS::ITEM* aOther )
{
    const int layer = std::max( aItem->Layers().Start(), aOther->Layers().Start() );

    auto anchored =
            [&]( const PNS::ITEM* aAnchors, const PNS::ITEM* aShape )
            {
                for( int i = 0; i < aAnchors->AnchorCount(); ++i )
                {
                    if( aShape->Shape( layer )->Collide( aAnchors->Anchor( i ) ) )
                        return true;
                }

                return false;
            };

    return anchored( aItem, aOther ) || anchored( aOther, aItem );
}


NET_COPPER::NET_COPPER( PNS::NODE* aNode, PNS::NET_HANDLE aNet, std::vector<ISLAND> aIslands ) :
        m_islands( std::move( aIslands ) )
{
    std::set<PNS::ITEM*> items;

    aNode->AllItemsInNet( aNet, items,
                          PNS::ITEM::SOLID_T | PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T );
    std::erase_if( items, []( const PNS::ITEM* aItem ) { return aItem->IsVirtual(); } );

    m_items.assign( items.begin(), items.end() );
    std::sort( m_items.begin(), m_items.end(),
               []( const PNS::ITEM* a, const PNS::ITEM* b )
               { return API_ROUTER_IFACE::PlaceOf( *a ) < API_ROUTER_IFACE::PlaceOf( *b ); } );

    std::map<const BOARD_ITEM*, int> parts;

    for( const PNS::ITEM* item : m_items )
        m_part.push_back( parts[item->Parent()]++ );

    std::vector<int> parent( Size() );
    std::iota( parent.begin(), parent.end(), 0 );

    auto root =
            [&]( int aIndex )
            {
                while( parent[aIndex] != aIndex )
                    aIndex = parent[aIndex] = parent[parent[aIndex]];

                return aIndex;
            };

    std::vector<BOX2I> boxes;

    for( const PNS::ITEM* item : m_items )
        boxes.push_back( item->Shape( item->Layers().Start() )->BBox() );

    for( int i = 0; i < (int) m_items.size(); ++i )
    {
        for( int j = i + 1; j < (int) m_items.size(); ++j )
        {
            if( boxes[i].Intersects( boxes[j] ) && m_items[i]->Layers().Overlaps( m_items[j]->Layers() )
                && root( i ) != root( j ) && touch( m_items[i], m_items[j] ) )
            {
                parent[root( i )] = root( j );
            }
        }

        for( int j = m_items.size(); j < Size(); ++j )
        {
            const ISLAND& island = Island( j );

            if( m_items[i]->Layers().Overlaps( island.layer ) && root( i ) != root( j )
                && island.fill->BBox().Intersects( boxes[i] )
                && island.fill->Collide( const_cast<SHAPE*>( m_items[i]->Shape( island.layer ) ) ) )
            {
                parent[root( i )] = root( j );
            }
        }
    }

    m_groupCount = 0;

    for( int i = 0; i < Size(); ++i )
    {
        m_group.push_back( root( i ) );
        m_groupCount += m_group.back() == i;
    }
}


std::optional<NET_COPPER::KEY> NET_COPPER::Key( int aMember ) const
{
    const PNS::ITEM* item = Item( aMember );

    if( !item )
        return KEY( Island( aMember ).fill, 0 );

    if( item->OfKind( PNS::ITEM::SOLID_T ) )
        return KEY( item->Parent(), m_part[aMember] );

    return std::nullopt;
}


int NET_COPPER::ItemGroupCount() const
{
    return std::set<int>( m_group.begin(), m_group.begin() + m_items.size() ).size();
}


double NET_COPPER::Length() const
{
    double length = 0;

    for( const PNS::ITEM* item : m_items )
    {
        if( item->OfKind( PNS::ITEM::SEGMENT_T ) )
            length += static_cast<const PNS::SEGMENT*>( item )->Seg().Length();
        else if( item->OfKind( PNS::ITEM::ARC_T ) )
            length += static_cast<const PNS::ARC*>( item )->CArc().GetLength();
    }

    return length;
}


int NET_COPPER::ViaCount() const
{
    return std::count_if( m_items.begin(), m_items.end(),
                          []( const PNS::ITEM* aItem ) { return aItem->OfKind( PNS::ITEM::VIA_T ); } );
}
