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
#include <footprint.h>
#include <geometry/shape_circle.h>
#include <pad.h>
#include <pcb_track.h>
#include <router/pns_arc.h>
#include <router/pns_node.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>


/// PNS_KICAD_IFACE_BASE::GetBoardLayerFromPNSLayer()
static PCB_LAYER_ID boardLayer( const BOARD_ITEM* aItem, int aLayer )
{
    if( aLayer == 0 )
        return F_Cu;

    return aLayer == aItem->BoardCopperLayerCount() - 1 ? B_Cu : static_cast<PCB_LAYER_ID>( ( aLayer + 1 ) * 2 );
}


/// The pad as the board has it, where the router's item is; the router's own shape is a polygon around it.
/// @return null if the pad is not on the layer.
static std::shared_ptr<SHAPE> shapeOf( const PNS::ITEM* aSolid, const PAD* aPad, PCB_LAYER_ID aLayer, FLASHING aFlash )
{
    if( !aPad->IsOnLayer( aLayer ) )
        return nullptr;

    std::shared_ptr<SHAPE> shape = aPad->GetEffectiveShape( aLayer, aFlash );
    const VECTOR2I         moved = static_cast<const PNS::SOLID*>( aSolid )->Pos() - aPad->GetPosition();

    if( moved != VECTOR2I() )
    {
        shape.reset( shape->Clone() );
        shape->Move( moved );
    }

    return shape;
}


/// What of an item connects it to others on a layer, as in ItemsTouchOnLayer()
static std::shared_ptr<SHAPE> shapeOn( const PNS::ITEM* aItem, int aLayer )
{
    if( const PAD* pad = dynamic_cast<const PAD*>( aItem->Parent() ) )
    {
        const PCB_LAYER_ID layer = boardLayer( pad, aLayer );

        return shapeOf( aItem, pad, layer,
                        pad->ConditionallyFlashed( layer ) ? FLASHING::NEVER_FLASHED : FLASHING::ALWAYS_FLASHED );
    }

    if( const PNS::VIA* via = dyn_cast<const PNS::VIA*>( aItem );
        via && via->UnconnectedLayerMode() != UNCONNECTED_LAYER_MODE::KEEP_ALL )
    {
        const bool outer = aLayer == via->Layers().Start() || aLayer == via->Layers().End();

        if( !outer || via->UnconnectedLayerMode() == UNCONNECTED_LAYER_MODE::REMOVE_ALL )
            return std::make_shared<SHAPE_CIRCLE>( via->Pos(), via->Drill() / 2 );
    }

    // Not owned
    return std::shared_ptr<SHAPE>( std::shared_ptr<SHAPE>(), const_cast<SHAPE*>( aItem->Shape( aLayer ) ) );
}


/// What of an item connects it to a fill, as in CN_VISITOR::checkZoneItemConnection(); null if nothing may.
static std::shared_ptr<SHAPE> shapeForFill( const PNS::ITEM* aItem, int aLayer )
{
    auto barred =
            []( const auto* aParent, PCB_LAYER_ID aBoardLayer )
            {
                return ( aParent->ConditionallyFlashed( aBoardLayer )
                         && aParent->GetZoneLayerOverride( aBoardLayer ) == ZLO_FORCE_NO_ZONE_CONNECTION )
                       || aParent->IsBackdrilledOrPostMachined( aBoardLayer );
            };

    if( const PAD* pad = dynamic_cast<const PAD*>( aItem->Parent() ) )
    {
        const PCB_LAYER_ID layer = boardLayer( pad, aLayer );
        return barred( pad, layer ) ? nullptr : shapeOf( aItem, pad, layer, FLASHING::ALWAYS_FLASHED );
    }

    if( const PCB_VIA* via = dynamic_cast<const PCB_VIA*>( aItem->Parent() );
        via && aItem->OfKind( PNS::ITEM::VIA_T ) && barred( via, boardLayer( via, aLayer ) ) )
    {
        return nullptr;
    }

    return std::shared_ptr<SHAPE>( std::shared_ptr<SHAPE>(), const_cast<SHAPE*>( aItem->Shape( aLayer ) ) );
}


bool NET_COPPER::Touch( const PNS::ITEM* aItem, const PNS::ITEM* aOther )
{
    const int first = std::max( aItem->Layers().Start(), aOther->Layers().Start() );
    const int last = std::min( aItem->Layers().End(), aOther->Layers().End() );

    for( int layer = first; layer <= last; ++layer )
    {
        const std::shared_ptr<SHAPE> shape = shapeOn( aItem, layer );
        const std::shared_ptr<SHAPE> other = shapeOn( aOther, layer );

        if( shape && other && shape->Collide( other.get() ) )
            return true;
    }

    return false;
}


BOX2I NET_COPPER::BBox( const PNS::ITEM* aItem )
{
    BOX2I box = aItem->Shape( aItem->Layers().Start() )->BBox();

    // The others are the same on all layers
    if( aItem->OfKind( PNS::ITEM::VIA_T ) )
    {
        for( int layer = aItem->Layers().Start() + 1; layer <= aItem->Layers().End(); ++layer )
            box.Merge( aItem->Shape( layer )->BBox() );
    }

    return box;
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

    auto join = [&]( int aMember, int aOther ) { parent[root( aMember )] = root( aOther ); };

    // A pad that differs by layer is several items, and what the part joins needs no tracks: updateJumperPads()
    std::map<const BOARD_ITEM*, int>                      firstOf;
    std::map<std::pair<const FOOTPRINT*, wxString>, int>  numbered;
    std::map<std::pair<const FOOTPRINT*, int>, int>       jumpers;

    for( int i = 0; i < (int) m_items.size(); ++i )
    {
        if( !m_items[i]->OfKind( PNS::ITEM::SOLID_T ) || !m_items[i]->Parent() )
            continue;

        join( i, firstOf.try_emplace( m_items[i]->Parent(), i ).first->second );

        const PAD*       pad = dynamic_cast<const PAD*>( m_items[i]->Parent() );
        const FOOTPRINT* footprint = pad ? pad->GetParentFootprint() : nullptr;

        if( !footprint )
            continue;

        if( footprint->GetDuplicatePadNumbersAreJumpers() )
            join( i, numbered.try_emplace( { footprint, pad->GetNumber() }, i ).first->second );

        int group = 0;

        for( const JUMPER_GROUP& jumper : footprint->JumperPadGroups().GetAll() )
        {
            if( jumper.Contains( pad->GetNumber() ) )
                join( i, jumpers.try_emplace( { footprint, group }, i ).first->second );

            ++group;
        }
    }

    // Zones that border on each other
    std::map<const CN_ITEM*, int> islandOf;

    for( int i = m_items.size(); i < Size(); ++i )
        islandOf[Island( i ).fill] = i;

    for( const auto& [fill, i] : islandOf )
    {
        for( const CN_ITEM* neighbour : fill->ConnectedItems() )
        {
            if( auto it = islandOf.find( neighbour ); it != islandOf.end() )
                join( i, it->second );
        }
    }

    std::vector<BOX2I> boxes;

    for( const PNS::ITEM* item : m_items )
        boxes.push_back( BBox( item ) );

    for( int i = 0; i < (int) m_items.size(); ++i )
    {
        for( int j = i + 1; j < (int) m_items.size(); ++j )
        {
            if( boxes[i].Intersects( boxes[j] ) && root( i ) != root( j ) && Touch( m_items[i], m_items[j] ) )
                join( i, j );
        }

        for( int j = m_items.size(); j < Size(); ++j )
        {
            const ISLAND& island = Island( j );

            if( !m_items[i]->Layers().Overlaps( island.layer ) || root( i ) == root( j )
                || !island.fill->BBox().Intersects( boxes[i] ) )
            {
                continue;
            }

            if( const std::shared_ptr<SHAPE> shape = shapeForFill( m_items[i], island.layer );
                shape && island.fill->Collide( shape.get() ) )
            {
                join( i, j );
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
