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

#include <api/plane_check.h>

#include <algorithm>
#include <functional>
#include <numeric>

#include <advanced_config.h>
#include <api/api_router_iface.h>
#include <api/net_copper.h>
#include <base_units.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_algo.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/connectivity_items.h>
#include <project/net_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_provider.h>
#include <drc/drc_rule.h>
#include <footprint.h>
#include <ki_exception.h>
#include <geometry/shape_circle.h>
#include <geometry/shape_poly_tri_index.h>
#include <geometry/shape_segment.h>
#include <geometry/shape_simple.h>
#include <pad.h>
#include <pcb_track.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>
#include <zone.h>
#include <zone_filler.h>


/// The DRC providers are there once for the whole program and work for the engine that was set up last.
struct PROVIDERS_LOAN
{
    PROVIDERS_LOAN( DRC_ENGINE* aOwner ) :
            m_owner( aOwner )
    {
    }

    ~PROVIDERS_LOAN()
    {
        for( DRC_PROVIDER* provider : DRC_PROVIDER_REGISTRY::Instance().GetTestProviders() )
            provider->SetDRCEngine( m_owner );
    }

    DRC_ENGINE* m_owner;
};


PLANE_CHECK::PLANE_CHECK( BOARD* aBoard, BOARD_COMMIT* aCommit, const API_ROUTER_IFACE* aIface ) :
        m_board( aBoard ),
        m_commit( aCommit ),
        m_iface( aIface )
{
}


std::vector<ZONE*> PLANE_CHECK::filledZones() const
{
    std::vector<ZONE*> zones;

    for( ZONE* zone : m_board->Zones() )
    {
        if( !zone->GetIsRuleArea() && !zone->IsTeardropArea() && zone->GetNetCode() > 0 && zone->IsFilled()
            && ( m_commit->GetStatus( zone ) & CHT_TYPE ) != CHT_REMOVE )
        {
            zones.push_back( zone );
        }
    }

    return zones;
}


int PLANE_CHECK::gapOf( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem, bool aHole ) const
{
    // As ZONE_FILLER::buildCopperItemClearances() does
    static const std::vector<DRC_CONSTRAINT_T> COPPER = { CLEARANCE_CONSTRAINT, PHYSICAL_CLEARANCE_CONSTRAINT };
    static const std::vector<DRC_CONSTRAINT_T> HOLE = { CLEARANCE_CONSTRAINT, PHYSICAL_CLEARANCE_CONSTRAINT,
                                                        HOLE_CLEARANCE_CONSTRAINT, PHYSICAL_HOLE_CLEARANCE_CONSTRAINT };

    const std::vector<DRC_CONSTRAINT_T>& types = aHole ? HOLE : COPPER;
    DRC_ENGINE*                          engine = m_board->GetDesignSettings().m_DRCEngine.get();
    int*                                 known = nullptr;

    // Tracks and vias that differ but in their place have the same clearance, unless a rule asks for the place
    if( !aItem->OfKind( PNS::ITEM::SOLID_T )
        && std::ranges::none_of( types, [&]( DRC_CONSTRAINT_T aType ) { return engine->HasGeometryDependentRules( aType ); } ) )
    {
        GAP_KEY key = { aZone, aItem->Net(), { aLayer, aHole, aItem->Kind(), aItem->Layers().Start(), aItem->Layers().End() } };

        if( aItem->OfKind( PNS::ITEM::VIA_T ) )
        {
            const PNS::VIA* via = static_cast<const PNS::VIA*>( aItem );
            std::get<2>( key ).insert( std::get<2>( key ).end(),
                                       { via->Diameter( 0 ), via->Drill(), static_cast<int>( via->ViaType() ) } );
        }
        else
        {
            std::get<2>( key ).push_back( static_cast<const PNS::LINKED_ITEM*>( aItem )->Width() );
        }

        auto [it, isNew] = m_gaps.try_emplace( key, 0 );

        if( !isNew )
            return it->second;

        known = &it->second;
    }

    const std::unique_ptr<PCB_TRACK> standIn = m_iface->StandInFor( *aItem );
    const BOARD_ITEM*                item = standIn ? standIn.get() : aItem->BoardItem();
    int                              gap = 0;

    for( DRC_CONSTRAINT_T type : types )
    {
        const DRC_CONSTRAINT rule = engine->EvalRules( type, aZone, item, aLayer );

        if( !rule.IsNull() )
            gap = std::max( gap, rule.GetValue().Min() );
    }

    if( known )
        *known = gap;

    return gap;
}


void PLANE_CHECK::addClearance( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem,
                                SHAPE_POLY_SET& aHoles ) const
{
    // A bit more than the filler, for the roundings on the way
    const int margin = pcbIUScale.mmToIU( ADVANCED_CFG::GetCfg().m_ExtraClearance + 0.005 );
    const int maxError = m_board->GetDesignSettings().m_MaxError;
    const int layer = m_iface->GetPNSLayerFromBoardLayer( aLayer );

    auto add =
            [&]( const SHAPE* aShape, int aGap )
            {
                SHAPE_POLY_SET hole;
                aShape->TransformToPolygon( hole, maxError, ERROR_OUTSIDE );
                hole.Inflate( aGap + margin, CORNER_STRATEGY::ROUND_ALL_CORNERS, maxError );
                aHoles.Append( hole );
            };

    if( aItem->Layers().Overlaps( layer ) )
        add( aItem->Shape( layer ), gapOf( aZone, aLayer, aItem, false ) );

    if( const PNS::HOLE* hole = aItem->Hole(); hole && hole->Layers().Overlaps( layer ) )
        add( hole->Shape( layer ), gapOf( aZone, aLayer, aItem, true ) );
}


bool PLANE_CHECK::isUnknownTo( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem ) const
{
    const std::shared_ptr<CN_CONNECTIVITY_ALGO> connectivity = m_board->GetConnectivity()->GetConnectivityAlgo();
    const int                                   layer = m_iface->GetPNSLayerFromBoardLayer( aLayer );
    const int                                   tolerance = pcbIUScale.mmToIU( 0.002 );
    const BOX2I                                 reach = aItem->Shape( layer )->BBox( m_board->GetMaxClearanceValue() );
    std::unique_ptr<SHAPE>                      kept;   // what the filler keeps free

    if( !connectivity->ItemExists( aZone ) )
        return false;

    for( CN_ITEM* item : connectivity->ItemEntry( aZone ).GetItems() )
    {
        const CN_ZONE_LAYER* fill = dynamic_cast<const CN_ZONE_LAYER*>( item );

        if( !fill || fill->GetLayer() != aLayer || !item->BBox().Intersects( reach ) )
            continue;

        if( !kept )
        {
            const int gap = gapOf( aZone, aLayer, aItem, false ) - tolerance;

            if( aItem->OfKind( PNS::ITEM::SEGMENT_T ) )
            {
                const PNS::SEGMENT* segment = static_cast<const PNS::SEGMENT*>( aItem );
                kept = std::make_unique<SHAPE_SEGMENT>( segment->Seg(), std::max( 0, segment->Width() + 2 * gap ) );
            }
            else if( aItem->OfKind( PNS::ITEM::VIA_T ) )
            {
                const PNS::VIA* via = static_cast<const PNS::VIA*>( aItem );
                const int       holeGap = gapOf( aZone, aLayer, aItem, true ) - tolerance;

                kept = std::make_unique<SHAPE_CIRCLE>( via->Pos(), std::max( via->Diameter( layer ) / 2 + gap,
                                                                             via->Drill() / 2 + holeGap ) );
            }
            else
            {
                const int      maxError = m_board->GetDesignSettings().m_MaxError;
                SHAPE_POLY_SET polygon;

                aItem->Shape( layer )->TransformToPolygon( polygon, maxError, ERROR_INSIDE );
                polygon.Inflate( gap, CORNER_STRATEGY::ROUND_ALL_CORNERS, maxError );

                if( polygon.IsEmpty() )
                    return false;

                kept = std::make_unique<SHAPE_SIMPLE>( polygon.Outline( 0 ) );
            }
        }

        if( fill->Collide( kept.get() ) )
            return true;
    }

    return false;
}


SHAPE_POLY_SET PLANE_CHECK::cut( const ZONE* aZone, PCB_LAYER_ID aLayer, const SHAPE_POLY_SET& aHoles,
                                 PNS::NODE* aNode ) const
{
    const int      maxError = m_board->GetDesignSettings().m_MaxError;
    const int      epsilon = pcbIUScale.mmToIU( 0.001 );
    const int      half = aZone->GetMinThickness() / 2 - epsilon;
    DRC_ENGINE*    engine = m_board->GetDesignSettings().m_DRCEngine.get();
    SHAPE_POLY_SET fill = aZone->GetFilledPolysList( aLayer )->CloneDropTriangulation();

    fill.Simplify();

    // A thermal spoke is there or not: the filler drops it when the place it leads to is taken
    std::set<PNS::ITEM*> ownItems;
    SHAPE_POLY_SET       lost;

    aNode->AllItemsInNet( aZone->GetNet(), ownItems, PNS::ITEM::SOLID_T );

    for( const PNS::ITEM* item : ownItems )
    {
        const PAD* pad = dynamic_cast<const PAD*>( item->Parent() );

        if( !pad || !item->Layers().Overlaps( m_iface->GetPNSLayerFromBoardLayer( aLayer ) ) )
            continue;

        const int    gap = aZone->GetThermalReliefGap( const_cast<PAD*>( pad ), aLayer );
        const int    reach = gap + 2 * std::max( aZone->GetMinThickness(), aZone->GetHatchThickness() );
        const SHAPE* shape = item->Shape( m_iface->GetPNSLayerFromBoardLayer( aLayer ) );

        if( !shape->BBox( reach ).Intersects( aHoles.BBox() )
            || engine->EvalZoneConnection( pad, aZone, aLayer ).m_ZoneConnection == ZONE_CONNECTION::FULL )
        {
            continue;
        }

        SHAPE_POLY_SET copper;
        shape->TransformToPolygon( copper, maxError, ERROR_INSIDE );

        SHAPE_POLY_SET ring = copper;
        ring.Inflate( gap * 3 / 4, CORNER_STRATEGY::ROUND_ALL_CORNERS, maxError );
        ring.BooleanSubtract( copper );
        ring.BooleanIntersection( fill );

        for( int i = 0; i < ring.OutlineCount(); ++i )
        {
            SHAPE_POLY_SET spoke( ring.UnitSet( i ) );
            SHAPE_POLY_SET taken = spoke;
            taken.Inflate( reach - gap * 3 / 4, CORNER_STRATEGY::ROUND_ALL_CORNERS, maxError );
            taken.BooleanIntersection( aHoles );

            if( taken.OutlineCount() )
                lost.Append( spoke );
        }
    }

    if( lost.OutlineCount() )
        fill.BooleanSubtract( lost );

    fill.BooleanSubtract( aHoles );

    // Then as ZONE_FILLER::fillCopperZone()
    if( half > 0 )
    {
        fill.Deflate( half, CORNER_STRATEGY::CHAMFER_ALL_CORNERS, maxError );
        fill.Inflate( half, CORNER_STRATEGY::ROUND_ALL_CORNERS, maxError, true );
        fill.BooleanSubtract( aHoles );
    }

    return fill;
}


PLANE_CHECK::PARTITION PLANE_CHECK::partitionOf( PNS::NODE* aNode, NETINFO_ITEM* aNet,
                                                 const std::vector<PIECE>& aPieces ) const
{
    const NET_COPPER   copper( aNode, aNet );
    const int          items = copper.Size();
    std::vector<int>   parent( items + aPieces.size() );
    std::vector<BOX2I> boxes;
    PARTITION          partition;

    std::iota( parent.begin(), parent.end(), 0 );

    auto root =
            [&]( int aIndex )
            {
                while( parent[aIndex] != aIndex )
                    aIndex = parent[aIndex] = parent[parent[aIndex]];

                return aIndex;
            };

    for( int i = 0; i < items; ++i )
        parent[i] = copper.Group( i );

    for( const PIECE& piece : aPieces )
        boxes.push_back( piece.shape.BBox() );

    for( size_t p = 0; p < aPieces.size(); ++p )
    {
        const int layer = m_iface->GetPNSLayerFromBoardLayer( aPieces[p].layer );

        // SHAPE_POLY_SET::Collide() takes these for most pads, but hashes all of the polygon for each, to see if they are
        // up to date
        std::vector<std::unique_ptr<SHAPE_POLY_SET::TRIANGULATED_POLYGON>> triangles;
        std::unique_ptr<TRIANGULATION_INDEX>                               index;

        auto collides =
                [&]( const SHAPE* aShape )
                {
                    if( aShape->Type() == SH_SEGMENT || aShape->Type() == SH_CIRCLE )
                        return aPieces[p].shape.Collide( aShape, 0 );

                    if( !index )
                    {
                        SHAPE_POLY_SET shape( aPieces[p].shape );
                        shape.CacheTriangulation();

                        for( unsigned int t = 0; t < shape.TriangulatedPolyCount(); ++t )
                        {
                            triangles.push_back( std::make_unique<SHAPE_POLY_SET::TRIANGULATED_POLYGON>(
                                    *shape.TriangulatedPolygon( t ) ) );
                        }

                        index = std::make_unique<TRIANGULATION_INDEX>( triangles );
                    }

                    return AnyTriangleHit( index.get(), triangles, aShape );
                };

        for( int i = 0; i < items; ++i )
        {
            const PNS::ITEM* item = copper.Item( i );

            if( root( i ) != root( items + p ) && item->Layers().Overlaps( layer )
                && item->Shape( layer )->BBox().Intersects( boxes[p] )
                && collides( item->Shape( layer ) ) )
            {
                parent[root( i )] = root( items + p );
            }
        }

        // Zones of one net that border on each other; pieces of one zone don't
        for( size_t q = p + 1; q < aPieces.size(); ++q )
        {
            if( aPieces[p].layer == aPieces[q].layer && aPieces[p].zone != aPieces[q].zone && root( items + p ) != root( items + q )
                && boxes[p].Intersects( boxes[q] ) && aPieces[p].shape.Collide( &aPieces[q].shape, 0 ) )
            {
                parent[root( items + p )] = root( items + q );
            }
        }
    }

    for( int i = 0; i < items; ++i )
    {
        if( const std::optional<NET_COPPER::KEY> key = copper.Key( i ) )
            partition[*key] = root( i );
    }

    return partition;
}


void PLANE_CHECK::addPieces( const SHAPE_POLY_SET& aFill, PCB_LAYER_ID aLayer, const ZONE* aZone,
                             std::vector<PIECE>& aPieces )
{
    SHAPE_POLY_SET fill = aFill.CloneDropTriangulation();

    // It has its holes cut open to the outside
    fill.Simplify();

    for( int i = 0; i < fill.OutlineCount(); ++i )
        aPieces.push_back( { fill.UnitSet( i ), aLayer, aZone } );
}


std::vector<PLANE_CHECK::PIECE> PLANE_CHECK::piecesOf( const std::vector<ZONE*>& aZones, int aNetCode )
{
    std::vector<PIECE> pieces;

    for( const ZONE* zone : aZones )
    {
        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
        {
            if( zone->GetNetCode() == aNetCode && zone->HasFilledPolysForLayer( layer ) )
                addPieces( *zone->GetFilledPolysList( layer ), layer, zone, pieces );
        }
    }

    return pieces;
}


bool PLANE_CHECK::isParted( const PARTITION& aBefore, const PARTITION& aAfter )
{
    std::map<int, int> now;     // where the first pad of a set is

    for( const auto& [pad, group] : aBefore )
    {
        if( auto it = aAfter.find( pad ); it != aAfter.end() && now.try_emplace( group, it->second ).first->second != it->second )
            return true;
    }

    return false;
}


std::vector<PLANE_CHECK::PIECE> PLANE_CHECK::estimate( NETINFO_ITEM* aNet, PNS::NODE* aNode,
                                                       const std::vector<PNS::ITEM*>& aNew,
                                                       const std::vector<PNS::ITEM*>& aOld, bool aOthersGrow,
                                                       bool& aOutdated ) const
{
    const std::vector<ZONE*> zones = filledZones();
    std::vector<PIECE>       pieces;

    for( const ZONE* zone : zones )
    {
        if( zone->GetNet() != aNet )
            continue;

        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
        {
            if( !zone->HasFilledPolysForLayer( layer ) || zone->GetFilledPolysList( layer )->IsEmpty() )
                continue;

            const int      routerLayer = m_iface->GetPNSLayerFromBoardLayer( layer );
            const BOX2I    box = zone->GetFilledPolysList( layer )->BBox( m_board->GetMaxClearanceValue() );
            SHAPE_POLY_SET holes;
            bool           outdated = false;

            auto concerns =
                    [&]( const PNS::ITEM* aItem )
                    {
                        return aItem->Net() != aNet && aItem->Layers().Overlaps( routerLayer )
                               && aItem->Shape( routerLayer )->BBox().Intersects( box );
                    };

            for( const PNS::ITEM* item : aNew )
            {
                if( concerns( item ) )
                    addClearance( zone, layer, item, holes );
            }

            for( const PNS::ITEM* item : aOld )
            {
                if( concerns( item ) && isUnknownTo( zone, layer, item ) )
                {
                    addClearance( zone, layer, item, holes );
                    outdated = true;
                }
            }

            // Where tracks went away, now or since the last fill, a zone that comes first may take up all its outline
            for( const ZONE* other : zones )
            {
                if( ( aOthersGrow || outdated ) && other->GetNet() != aNet && other->IsOnLayer( layer )
                    && other->HigherPriority( zone ) && other->GetBoundingBox().Intersects( box ) )
                {
                    const DRC_CONSTRAINT rule = m_board->GetDesignSettings().m_DRCEngine->EvalRules(
                            CLEARANCE_CONSTRAINT, zone, other, layer );
                    SHAPE_POLY_SET       outline = other->GetBoardOutline();

                    outline.ClearArcs();
                    outline.Inflate( rule.GetValue().Min() + pcbIUScale.mmToIU( 0.005 ),
                                     CORNER_STRATEGY::ROUND_ALL_CORNERS, m_board->GetDesignSettings().m_MaxError );
                    holes.Append( outline );
                }
            }

            aOutdated |= outdated;

            if( holes.IsEmpty() )
            {
                addPieces( *zone->GetFilledPolysList( layer ), layer, zone, pieces );
                continue;
            }

            holes.Simplify();
            addPieces( cut( zone, layer, holes, aNode ), layer, zone, pieces );
        }
    }

    return pieces;
}


PLANE_CHECK::VERDICT PLANE_CHECK::Suspects( PNS::NODE* aWorld, PNS::NODE* aNode ) const
{
    const std::vector<ZONE*> zones = filledZones();
    PNS::NODE::ITEM_VECTOR   removed;
    PNS::NODE::ITEM_VECTOR   added;
    std::vector<PNS::ITEM*>  old;       // in the world
    std::vector<PNS::ITEM*>  kept;      // of these, in the branch
    std::set<NETINFO_ITEM*>  touched;
    VERDICT                  verdict;

    aNode->GetUpdatedItems( removed, added );

    auto isCopper =
            []( const PNS::ITEM* aItem )
            {
                return !aItem->IsVirtual()
                       && ( aItem->OfKind( PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T )
                            || ( aItem->OfKind( PNS::ITEM::SOLID_T ) && dynamic_cast<const PAD*>( aItem->Parent() ) ) );
            };

    std::erase_if( removed, std::not_fn( isCopper ) );
    std::erase_if( added, std::not_fn( isCopper ) );

    for( ZONE* zone : zones )
    {
        for( const PNS::NODE::ITEM_VECTOR* items : { &added, &removed } )
        {
            for( const PNS::ITEM* item : *items )
            {
                if( zone->GetBoundingBox().Intersects(
                            item->Shape( item->Layers().Start() )->BBox( m_board->GetMaxClearanceValue() ) ) )
                {
                    touched.insert( zone->GetNet() );
                }
            }
        }
    }

    if( touched.empty() )
        return verdict;

    const std::set<PNS::ITEM*> gone( removed.begin(), removed.end() );

    for( PNS::ITEM* item : aWorld->AllItems() )
    {
        if( !isCopper( item ) )
            continue;

        old.push_back( item );

        if( !gone.count( item ) )
            kept.push_back( item );
    }

    for( NETINFO_ITEM* net : touched )
    {
        const PARTITION after = partitionOf(
                aNode, net, estimate( net, aNode, added, kept, !removed.empty(), verdict.outdated ) );

        if( !isParted( partitionOf( aWorld, net, piecesOf( zones, net->GetNetCode() ) ), after ) )
            continue;

        // With no trial to follow, what older tracks may have cut already is not held against this one
        if( !CanRefill() && verdict.outdated
            && !isParted( partitionOf( aWorld, net, estimate( net, aWorld, {}, old, false, verdict.outdated ) ), after ) )
        {
            continue;
        }

        verdict.nets.insert( net );
    }

    return verdict;
}


bool PLANE_CHECK::CanRefill() const
{
    int corners = 0;

    for( const ZONE* zone : filledZones() )
    {
        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
        {
            if( zone->HasFilledPolysForLayer( layer ) )
                corners += zone->GetFilledPolysList( layer )->TotalVertices();
        }
    }

    return corners <= s_maxCorners;
}


std::set<NETINFO_ITEM*> PLANE_CHECK::Refill( PNS::NODE* aWorld, PNS::NODE* aNode,
                                             const std::set<NETINFO_ITEM*>& aNets ) const
{
    PNS::NODE::ITEM_VECTOR            removed;
    PNS::NODE::ITEM_VECTOR            added;
    std::map<NETINFO_ITEM*, PARTITION> before;
    std::set<NETINFO_ITEM*>           parted;

    aNode->GetUpdatedItems( removed, added );

    std::map<NETINFO_ITEM*, PARTITION> after = fillCopy( aWorld, aNode, removed, added, aNets );

    for( NETINFO_ITEM* net : aNets )
    {
        if( isParted( partitionOf( aWorld, net, piecesOf( filledZones(), net->GetNetCode() ) ), after[net] ) )
            parted.insert( net );
    }

    // The fills may be old, and the zones cut apart before
    if( !parted.empty() )
    {
        before = fillCopy( aWorld, aWorld, {}, {}, parted );
        std::erase_if( parted, [&]( NETINFO_ITEM* aNet ) { return !isParted( before[aNet], after[aNet] ); } );
    }

    return parted;
}


std::map<NETINFO_ITEM*, PLANE_CHECK::PARTITION>
PLANE_CHECK::fillCopy( PNS::NODE* aWorld, PNS::NODE* aNode, const PNS::NODE::ITEM_VECTOR& aRemoved,
                       const PNS::NODE::ITEM_VECTOR& aAdded, const std::set<NETINFO_ITEM*>& aNets ) const
{
    // Without a project, view, listeners or undo list: nobody else knows of it
    BOARD                  copy;
    BOARD_DESIGN_SETTINGS& settings = copy.GetDesignSettings();
    PROVIDERS_LOAN         loan( m_board->GetDesignSettings().m_DRCEngine.get() );

    settings = m_board->GetDesignSettings();
    copy.SetCopperLayerCount( m_board->GetCopperLayerCount() );
    copy.SetEnabledLayers( m_board->GetEnabledLayers() );

    for( const NETINFO_ITEM* net : m_board->GetNetInfo() )
    {
        if( net->GetNetCode() <= 0 )
            continue;

        NETINFO_ITEM* added = new NETINFO_ITEM( &copy, net->GetNetname(), net->GetNetCode() );
        copy.Add( added );
        added->SetNetClass( settings.m_NetSettings->GetEffectiveNetClass( net->GetNetname() ) );
    }

    auto add =
            [&]( const BOARD_ITEM* aItem )
            {
                BOARD_ITEM* item = static_cast<BOARD_ITEM*>( aItem->Clone() );

                auto adopt =
                        [&]( BOARD_ITEM* aPart )
                        {
                            aPart->SetParentGroup( nullptr );

                            // The net still is the one of the original board
                            if( BOARD_CONNECTED_ITEM* connected = dynamic_cast<BOARD_CONNECTED_ITEM*>( aPart ) )
                                connected->SetNet( copy.FindNet( connected->GetNetCode() ) );
                        };

                item->SetParent( &copy );
                adopt( item );
                item->RunOnChildren( adopt, RECURSE_MODE::RECURSE );
                copy.Add( item, ADD_MODE::APPEND, true );
            };

    auto isThere =
            [&]( const BOARD_ITEM* aItem )
            { return ( m_commit->GetStatus( const_cast<BOARD_ITEM*>( aItem ) ) & CHT_TYPE ) != CHT_REMOVE; };

    for( const ZONE* zone : m_board->Zones() )
    {
        if( isThere( zone ) && !zone->IsTeardropArea() )
            add( zone );
    }

    for( const BOARD_ITEM* drawing : m_board->Drawings() )
    {
        if( isThere( drawing ) )
            add( drawing );
    }

    for( const FOOTPRINT* footprint : m_board->Footprints() )
    {
        if( isThere( footprint ) )
            add( footprint );
    }

    // Those that were dragged, by their pads
    std::set<const FOOTPRINT*> moved;

    for( const PNS::ITEM* item : aAdded )
    {
        const PAD* pad = item->OfKind( PNS::ITEM::SOLID_T ) ? dynamic_cast<const PAD*>( item->Parent() ) : nullptr;

        if( pad && moved.insert( pad->GetParentFootprint() ).second )
        {
            for( FOOTPRINT* footprint : copy.Footprints() )
            {
                if( footprint->m_Uuid == pad->GetParentFootprint()->m_Uuid )
                    footprint->Move( static_cast<const PNS::SOLID*>( item )->Pos() - pad->GetPosition() );
            }
        }
    }

    for( const auto& [item, change] : m_commit->StagedItems() )
    {
        if( change == CHT_ADD && ( item->Type() == PCB_FOOTPRINT_T || item->Type() == PCB_SHAPE_T ) )
            add( static_cast<BOARD_ITEM*>( item ) );
    }

    // Tracks as the router has them
    const std::set<PNS::ITEM*> gone( aRemoved.begin(), aRemoved.end() );
    std::vector<PNS::ITEM*>    tracks( aAdded.begin(), aAdded.end() );

    for( PNS::ITEM* item : aWorld->AllItems() )
    {
        if( !gone.count( item ) )
            tracks.push_back( item );
    }

    for( const PNS::ITEM* item : tracks )
    {
        std::unique_ptr<PCB_TRACK> track = item->IsVirtual() ? nullptr : m_iface->StandInFor( *item );

        if( !track )
            continue;

        track->ClearFlags( ROUTER_TRANSIENT );
        track->SetParent( &copy );
        track->SetNet( item->Net() ? copy.FindNet( static_cast<NETINFO_ITEM*>( item->Net() )->GetNetCode() ) : nullptr );
        copy.Add( track.release(), ADD_MODE::APPEND, true );
    }

    settings.m_DRCEngine = std::make_shared<DRC_ENGINE>( &copy, &settings );

    try
    {
        settings.m_DRCEngine->InitEngine( wxFileName( m_board->GetDesignRulesPath() ) );
    }
    catch( PARSE_ERROR& )
    {
        // The board does without them too then: InitEngine() has loaded the implicit ones
    }

    copy.BuildConnectivity();

    std::vector<ZONE*> zones( copy.Zones().begin(), copy.Zones().end() );
    ZONE_FILLER( &copy, nullptr ).Fill( zones );

    std::map<NETINFO_ITEM*, PARTITION> partitions;

    for( NETINFO_ITEM* net : aNets )
        partitions[net] = partitionOf( aNode, net, piecesOf( zones, net->GetNetCode() ) );

    return partitions;
}
