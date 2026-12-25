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
#include <drc/drc_item.h>
#include <drc/drc_provider.h>
#include <drc/drc_rule.h>
#include <footprint.h>
#include <ki_exception.h>
#include <geometry/convex_hull.h>
#include <geometry/shape_arc.h>
#include <geometry/shape_circle.h>
#include <geometry/shape_poly_tri_index.h>
#include <geometry/shape_segment.h>
#include <geometry/shape_simple.h>
#include <pad.h>
#include <pcb_field.h>
#include <pcb_shape.h>
#include <pcb_text.h>
#include <pcb_track.h>
#include <router/pns_arc.h>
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


PLANE_CHECK::PAD_GAPS PLANE_CHECK::gapsOf( const ZONE* aZone, PCB_LAYER_ID aLayer, const PAD* aPad ) const
{
    // As ZONE_FILLER::knockoutThermalReliefs() and buildCopperItemClearances() do
    DRC_ENGINE* engine = m_board->GetDesignSettings().m_DRCEngine.get();
    const bool  hasHole = aPad->GetDrillSize().x > 0;
    const bool  npth = aPad->GetAttribute() == PAD_ATTRIB::NPTH;

    // What a pad in a new place is connected to is not known yet
    const bool flashed = aPad->FlashLayer( aLayer, ( aPad->GetFlags() & ROUTER_TRANSIENT ) != 0 );
    PAD_GAPS   gaps;

    if( !aPad->IsOnLayer( aLayer ) && !( npth && hasHole ) )
        return gaps;

    auto ruleGap =
            [&]( DRC_CONSTRAINT_T aType )
            {
                const DRC_CONSTRAINT rule = engine->EvalRules( aType, aZone, aPad, aLayer );
                return rule.IsNull() ? -1 : rule.GetValue().Min();
            };

    const bool sameNet = aPad->GetNetCode() == aZone->GetNetCode()
                         && aPad->GetZoneLayerOverride( aLayer ) != ZLO_FORCE_NO_ZONE_CONNECTION
                         && !aPad->IsBackdrilledOrPostMachined( aLayer );

    if( sameNet )
    {
        const ZONE_CONNECTION connection = engine->EvalZoneConnection( aPad, aZone, aLayer ).m_ZoneConnection;

        if( connection == ZONE_CONNECTION::NONE
            || ( connection == ZONE_CONNECTION::THERMAL && !aPad->FlashLayer( aLayer, true ) ) )
        {
            const int gap = std::max( ruleGap( PHYSICAL_CLEARANCE_CONSTRAINT ),
                                      aZone->GetLocalClearance().value_or( 0 ) );

            if( flashed )
                gaps.copper = gap;
            else if( hasHole )
                gaps.hole = std::max( gap, ruleGap( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT ) );
        }

        return gaps;
    }

    const int physical = ruleGap( PHYSICAL_CLEARANCE_CONSTRAINT );
    int       gap = physical;

    if( flashed || ( hasHole && !npth ) )
        gap = std::max( gap, ruleGap( CLEARANCE_CONSTRAINT ) );

    if( flashed )
        gaps.copper = gap;

    if( hasHole )
    {
        gaps.hole = std::max( { npth ? physical : gap, ruleGap( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT ),
                                ruleGap( HOLE_CLEARANCE_CONSTRAINT ) } );
    }

    return gaps;
}


void PLANE_CHECK::addPadClearance( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aSolid, int aMargin,
                                   ERROR_LOC aErrorLoc, SHAPE_POLY_SET& aHoles ) const
{
    const PAD*           pad = static_cast<const PAD*>( aSolid->Parent() );
    const VECTOR2I       pos = static_cast<const PNS::SOLID*>( aSolid )->Pos();
    const int            maxError = m_board->GetDesignSettings().m_MaxError;
    std::unique_ptr<PAD> moved;

    auto [gaps, isNew] = m_padGaps.try_emplace( { aZone, aLayer, pos, pad } );

    if( pos != pad->GetPosition() )
    {
        moved.reset( static_cast<PAD*>( pad->Clone() ) );
        moved->SetFlags( ROUTER_TRANSIENT );
        moved->SetPosition( pos );
        pad = moved.get();
    }

    if( isNew )
        gaps->second = gapsOf( aZone, aLayer, pad );

    const auto [copperGap, holeGap] = gaps->second;

    if( copperGap >= 0 )
    {
        SHAPE_POLY_SET hole;
        pad->TransformShapeToPolygon( hole, aLayer, std::max( 0, copperGap + aMargin ), maxError, aErrorLoc );

        if( pad->GetShape( aLayer ) == PAD_SHAPE::CUSTOM
            && pad->GetCustomShapeInZoneOpt() == CUSTOM_SHAPE_ZONE_MODE::CONVEXHULL )
        {
            std::vector<VECTOR2I> hull;
            BuildConvexHull( hull, hole );
            hole.RemoveAllContours();
            hole.AddOutline( SHAPE_LINE_CHAIN( hull, true ) );
        }

        aHoles.Append( hole );
    }

    if( holeGap >= 0 )
        pad->TransformHoleToPolygon( aHoles, std::max( 0, holeGap + aMargin ), maxError, aErrorLoc );
}


void PLANE_CHECK::addClearance( const ZONE* aZone, PCB_LAYER_ID aLayer, const PNS::ITEM* aItem,
                                SHAPE_POLY_SET& aHoles ) const
{
    // A bit more than the filler, for the roundings on the way
    const int margin = pcbIUScale.mmToIU( ADVANCED_CFG::GetCfg().m_ExtraClearance + 0.005 );
    const int maxError = m_board->GetDesignSettings().m_MaxError;
    const int layer = m_iface->GetPNSLayerFromBoardLayer( aLayer );

    if( aItem->OfKind( PNS::ITEM::SOLID_T ) )
    {
        addPadClearance( aZone, aLayer, aItem, margin, ERROR_OUTSIDE, aHoles );
        return;
    }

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


std::vector<SHAPE_POLY_SET> PLANE_CHECK::clearancesOf( const ZONE* aZone, PCB_LAYER_ID aLayer,
                                                       const FOOTPRINT* aFootprint ) const
{
    // As ZONE_FILLER::buildCopperItemClearances() does
    const int                   margin = pcbIUScale.mmToIU( ADVANCED_CFG::GetCfg().m_ExtraClearance );
    const int                   maxError = m_board->GetDesignSettings().m_MaxError;
    DRC_ENGINE*                 engine = m_board->GetDesignSettings().m_DRCEngine.get();
    const bool                  physical = engine->HasRulesForConstraintType( PHYSICAL_CLEARANCE_CONSTRAINT );
    std::vector<SHAPE_POLY_SET> clearances;

    auto ruleGap =
            [&]( DRC_CONSTRAINT_T aType, const BOARD_ITEM* aItem )
            {
                const DRC_CONSTRAINT rule = engine->EvalRules( aType, aZone, aItem, aLayer );
                return rule.IsNull() ? -1 : rule.GetValue().Min();
            };

    auto add =
            [&]( const SHAPE_POLY_SET& aClearance )
            {
                if( !aClearance.IsEmpty() )
                    clearances.push_back( aClearance );
            };

    // Graphics that tie the zone's net to another
    std::set<const PAD*> tiePads;

    if( aFootprint->IsNetTie() )
    {
        for( PAD* pad : aFootprint->Pads() )
        {
            if( pad->GetNetCode() != aZone->GetNetCode() )
                continue;

            tiePads.insert( pad );

            for( const PAD* other : aFootprint->GetNetTiePads( pad ) )
                tiePads.insert( other );
        }
    }

    auto isTied =
            [&]( const BOARD_ITEM* aItem )
            {
                return aItem->Type() != PCB_FIELD_T && aItem->IsOnLayer( aLayer )
                       && std::ranges::any_of( tiePads,
                                               [&]( const PAD* aPad )
                                               {
                                                   return aPad->IsOnLayer( aLayer )
                                                          && aPad->GetEffectiveShape( aLayer )->Collide(
                                                                  aItem->GetEffectiveShape().get() );
                                               } );
            };

    auto addItem =
            [&]( const BOARD_ITEM* aItem )
            {
                const bool edge = aItem->IsOnLayer( Edge_Cuts );

                if( ( !edge && !aItem->IsOnLayer( aLayer ) && !aItem->IsOnLayer( Margin ) ) || isTied( aItem ) )
                    return;

                if( const PCB_TEXT* text = dynamic_cast<const PCB_TEXT*>( aItem ); text && !text->IsVisible() )
                    return;

                const PCB_SHAPE* shape = dynamic_cast<const PCB_SHAPE*>( aItem );
                int              gap = physical ? ruleGap( PHYSICAL_CLEARANCE_CONSTRAINT, aItem ) : -1;

                if( !aItem->IsOnLayer( aLayer ) )
                    gap = std::max( gap, ruleGap( EDGE_CLEARANCE_CONSTRAINT, aItem ) );
                else if( !shape || shape->GetNetCode() != aZone->GetNetCode() )
                    gap = std::max( gap, ruleGap( CLEARANCE_CONSTRAINT, aItem ) );

                if( gap < 0 )
                    return;

                SHAPE_POLY_SET hole;

                if( shape )
                {
                    shape->TransformWithLineEndingsToPolygon( hole, gap + margin, maxError, ERROR_OUTSIDE, edge );
                }
                else if( const PCB_TEXT* text = dynamic_cast<const PCB_TEXT*>( aItem ); text && text->IsKnockout() )
                {
                    PCB_TEXT plain = *text;
                    plain.SetIsKnockout( false );
                    plain.TransformTextToPolySet( hole, 0, maxError, ERROR_INSIDE );
                }
                else
                    aItem->TransformShapeToPolygon( hole, aLayer, gap + margin, maxError, ERROR_OUTSIDE, edge );

                add( hole );
            };

    for( const BOARD_ITEM* item : aFootprint->GraphicalItems() )
        addItem( item );

    for( const PCB_FIELD* field : aFootprint->GetFields() )
    {
        if( field->IsVisible() )
            addItem( field );
    }

    for( const ZONE* area : aFootprint->Zones() )
    {
        if( area->GetIsRuleArea() && area->GetDoNotAllowZoneFills() && area->GetLayerSet().test( aLayer ) )
        {
            SHAPE_POLY_SET hole;
            area->TransformSmoothedOutlineToPolygon( hole, aLayer, 0, maxError, ERROR_OUTSIDE, nullptr );
            add( hole );
        }
    }

    if( const int gap = physical ? ruleGap( PHYSICAL_CLEARANCE_CONSTRAINT, aFootprint ) : -1; gap >= 0 )
    {
        SHAPE_POLY_SET hole = aFootprint->GetCourtyard( IsInnerCopperLayer( aLayer ) ? aFootprint->GetLayer() : aLayer );
        hole.Inflate( gap, CORNER_STRATEGY::ROUND_ALL_CORNERS, maxError );
        add( hole );
    }

    return clearances;
}


bool PLANE_CHECK::isUnknownTo( const ZONE* aZone, PCB_LAYER_ID aLayer, const SHAPE_POLY_SET& aClearance ) const
{
    const std::shared_ptr<CN_CONNECTIVITY_ALGO> connectivity = m_board->GetConnectivity()->GetConnectivityAlgo();
    SHAPE_POLY_SET                              kept = aClearance;

    kept.Deflate( pcbIUScale.mmToIU( 0.005 ), CORNER_STRATEGY::CHAMFER_ALL_CORNERS, m_board->GetDesignSettings().m_MaxError );
    kept.Fracture();

    if( kept.IsEmpty() || !connectivity->ItemExists( aZone ) )
        return false;

    for( CN_ITEM* item : connectivity->ItemEntry( aZone ).GetItems() )
    {
        const CN_ZONE_LAYER* fill = dynamic_cast<const CN_ZONE_LAYER*>( item );

        if( !fill || fill->GetLayer() != aLayer || !item->BBox().Intersects( kept.BBox() ) )
            continue;

        for( int i = 0; i < kept.OutlineCount(); ++i )
        {
            const SHAPE_SIMPLE outline( kept.Outline( i ) );

            if( fill->Collide( const_cast<SHAPE_SIMPLE*>( &outline ) ) )
                return true;
        }
    }

    return false;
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

    if( aItem->OfKind( PNS::ITEM::SOLID_T ) )
    {
        const PAD_KEY key( aZone, aLayer, static_cast<const PNS::SOLID*>( aItem )->Pos(), aItem->Parent() );
        auto [it, isNew] = m_unknownPads.try_emplace( key );

        if( isNew )
        {
            SHAPE_POLY_SET clearance;
            addPadClearance( aZone, aLayer, aItem, 0, ERROR_INSIDE, clearance );
            it->second = !clearance.IsEmpty() && isUnknownTo( aZone, aLayer, clearance );
        }

        return it->second;
    }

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

                // Without a ring where nothing is connected to it
                const PCB_VIA*  parent = dynamic_cast<const PCB_VIA*>( aItem->Parent() );
                const int       ring = !parent || parent->FlashLayer( aLayer ) ? via->Diameter( layer ) / 2 + gap : 0;

                kept = std::make_unique<SHAPE_CIRCLE>( via->Pos(), std::max( ring, via->Drill() / 2 + holeGap ) );
            }
            else
            {
                const SHAPE_ARC& arc = static_cast<const PNS::ARC*>( aItem )->CArc();
                kept = std::make_unique<SHAPE_ARC>( arc, std::max( 0, arc.GetWidth() + 2 * gap ) );
            }
        }

        if( fill->Collide( kept.get() ) )
            return true;
    }

    return false;
}


void PLANE_CHECK::findKnownPads( const ZONE* aZone, PCB_LAYER_ID aLayer,
                                 const std::vector<const PNS::ITEM*>& aSolids ) const
{
    std::vector<std::pair<PAD_KEY, BOX2I>> pads;
    SHAPE_POLY_SET                         reached;

    for( const PNS::ITEM* solid : aSolids )
    {
        const PAD_KEY key( aZone, aLayer, static_cast<const PNS::SOLID*>( solid )->Pos(), solid->Parent() );

        if( m_unknownPads.contains( key ) )
            continue;

        SHAPE_POLY_SET clearance;
        addPadClearance( aZone, aLayer, solid, 0, ERROR_INSIDE, clearance );
        pads.emplace_back( key, clearance.BBox() );
        reached.Append( clearance );
    }

    if( pads.empty() )
        return;

    // As in isUnknownTo()
    reached.Deflate( pcbIUScale.mmToIU( 0.005 ), CORNER_STRATEGY::CHAMFER_ALL_CORNERS,
                     m_board->GetDesignSettings().m_MaxError );
    reached.BooleanIntersection( *aZone->GetFilledPolysList( aLayer ) );

    for( const auto& [key, box] : pads )
    {
        bool known = true;

        for( int i = 0; i < reached.OutlineCount() && known; ++i )
            known = !reached.Outline( i ).BBox().Intersects( box );

        if( known )
            m_unknownPads[key] = false;
    }
}


SHAPE_POLY_SET PLANE_CHECK::cut( const ZONE* aZone, PCB_LAYER_ID aLayer, const SHAPE_POLY_SET& aHoles,
                                 PNS::NODE* aNode, std::set<THERMAL>& aStarved ) const
{
    const int      maxError = m_board->GetDesignSettings().m_MaxError;
    const int      epsilon = pcbIUScale.mmToIU( 0.001 );
    const int      half = aZone->GetMinThickness() / 2 - epsilon;
    DRC_ENGINE*    engine = m_board->GetDesignSettings().m_DRCEngine.get();
    SHAPE_POLY_SET fill = aZone->GetFilledPolysList( aLayer )->CloneDropTriangulation();

    fill.Simplify();

    // A thermal spoke is there or not: the filler drops it when the place it leads to is taken
    std::set<PNS::ITEM*>       ownItems;
    std::map<const PAD*, int> spokes;       // of the pads near the holes, before
    SHAPE_POLY_SET             lost;

    aNode->AllItemsInNet( aZone->GetNet(), ownItems, PNS::ITEM::SOLID_T );

    for( const PNS::ITEM* item : ownItems )
    {
        const PAD* pad = dynamic_cast<const PAD*>( item->Parent() );

        if( !pad || !item->Layers().Overlaps( m_iface->GetPNSLayerFromBoardLayer( aLayer ) ) )
            continue;

        const int    gap = thermalGapOf( pad, aZone, aLayer );
        const int    tip = std::max( aZone->GetMinThickness(), aZone->GetHatchThickness() ) / 2;
        const int    reach = gap + 2 * tip;
        const SHAPE* shape = item->Shape( m_iface->GetPNSLayerFromBoardLayer( aLayer ) );

        if( !shape->BBox( reach ).Intersects( aHoles.BBox() )
            || engine->EvalZoneConnection( pad, aZone, aLayer ).m_ZoneConnection == ZONE_CONNECTION::FULL )
        {
            continue;
        }

        // One that is being dragged has no spokes yet
        if( static_cast<const PNS::SOLID*>( item )->Pos() == pad->GetPosition() )
            spokes[pad] = spokesOf( pad, aZone, aLayer, fill ).all;

        SHAPE_POLY_SET copper;
        shape->TransformToPolygon( copper, maxError, ERROR_INSIDE );

        SHAPE_POLY_SET ring = copper;
        ring.Inflate( gap * 3 / 4, CORNER_STRATEGY::ROUND_ALL_CORNERS, maxError );
        ring.BooleanSubtract( copper );
        ring.BooleanIntersection( fill );

        for( int i = 0; i < ring.OutlineCount(); ++i )
        {
            // A piece reaches from the pad to 3/4 of the gap
            const SHAPE_POLY_SET spoke( ring.UnitSet( i ) );
            const VECTOR2I       middle = spoke.BBox().GetCenter();
            const VECTOR2I       end = middle + ( middle - shape->Centre() ).Resize( gap * 5 / 8 + tip );

            if( aHoles.Collide( end, tip ) )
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

    if( !m_board->GetDesignSettings().Ignore( DRCE_STARVED_THERMAL ) )
    {
        for( const auto& [pad, before] : spokes )
        {
            const int left = spokesOf( pad, aZone, aLayer, fill ).fewest;

            if( left < before && left < spokesNeeded( pad, aZone, aLayer ) )
                aStarved.insert( { pad->m_Uuid, aZone->m_Uuid, aLayer } );
        }
    }

    return fill;
}


int PLANE_CHECK::thermalGapOf( const PAD* aPad, const ZONE* aZone, PCB_LAYER_ID aLayer ) const
{
    // Not the zone's own, as a rule may set another
    return m_board->GetDesignSettings().m_DRCEngine->EvalRules( THERMAL_RELIEF_GAP_CONSTRAINT, aPad, aZone, aLayer )
            .GetValue()
            .Min();
}


int PLANE_CHECK::spokesNeeded( const PAD* aPad, const ZONE* aZone, PCB_LAYER_ID aLayer ) const
{
    if( aPad->GetShape( aLayer ) == PAD_SHAPE::CUSTOM )
    {
        const int custom = std::ranges::count_if( aPad->GetPrimitives( aLayer ),
                                                  []( const std::shared_ptr<PCB_SHAPE>& aShape )
                                                  {
                                                      return aShape->IsProxyItem() && aShape->GetShape() == SHAPE_T::SEGMENT;
                                                  } );

        if( custom > 0 )
            return custom;
    }

    const DRC_CONSTRAINT rule = m_board->GetDesignSettings().m_DRCEngine->EvalRules( MIN_RESOLVED_SPOKES_CONSTRAINT, aPad,
                                                                                    aZone, aLayer );

    return rule.GetSeverity() == RPT_SEVERITY_IGNORE ? 0 : rule.GetValue().Min();
}


PLANE_CHECK::SPOKES PLANE_CHECK::spokesOf( const PAD* aPad, const ZONE* aZone, PCB_LAYER_ID aLayer,
                                           const SHAPE_POLY_SET& aFill ) const
{
    // As DRC_PROVIDER_ZONE_CONNECTIONS::testZoneLayer() does, but for a fill whose holes are not cut open
    SHAPE_POLY_SET relief;
    SPOKES         count;

    aPad->TransformShapeToPolygon( relief, aLayer, thermalGapOf( aPad, aZone, aLayer ) / 2, ARC_LOW_DEF, ERROR_OUTSIDE );

    const SHAPE_LINE_CHAIN& outline = relief.Outline( 0 );
    BOX2I                   box = outline.BBox();

    for( int i = 0; i < aFill.OutlineCount(); ++i )
    {
        std::set<VECTOR2I> crossings;

        for( const SHAPE_LINE_CHAIN& contour : aFill.CPolygon( i ) )
        {
            std::vector<SHAPE_LINE_CHAIN::INTERSECTION> found;
            contour.Intersect( outline, found, true, &box );

            for( const SHAPE_LINE_CHAIN::INTERSECTION& crossing : found )
                crossings.insert( crossing.p );
        }

        if( const int spokes = crossings.size() / 2; spokes > 0 )
        {
            count.fewest = count.all ? std::min( count.fewest, spokes ) : spokes;
            count.all += spokes;
        }
    }

    return count;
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
                        SHAPE_POLY_SET& fill = *aPieces[p].fill;
                        fill.CacheTriangulation();

                        for( unsigned int t = 0; t < fill.TriangulatedPolyCount(); ++t )
                        {
                            const SHAPE_POLY_SET::TRIANGULATED_POLYGON& polygon = *fill.TriangulatedPolygon( t );

                            if( polygon.GetSourceOutlineIndex() == aPieces[p].outline )
                                triangles.push_back( std::make_unique<SHAPE_POLY_SET::TRIANGULATED_POLYGON>( polygon ) );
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


void PLANE_CHECK::addPieces( const std::shared_ptr<SHAPE_POLY_SET>& aFill, PCB_LAYER_ID aLayer, const ZONE* aZone,
                             std::vector<PIECE>& aPieces )
{
    for( int i = 0; i < aFill->OutlineCount(); ++i )
        aPieces.push_back( { aFill->UnitSet( i ), aLayer, aZone, aFill, i } );
}


std::vector<PLANE_CHECK::PIECE> PLANE_CHECK::piecesOf( const std::vector<ZONE*>& aZones, int aNetCode )
{
    std::vector<PIECE> pieces;

    for( const ZONE* zone : aZones )
    {
        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
        {
            if( zone->GetNetCode() == aNetCode && zone->HasFilledPolysForLayer( layer ) )
                addPieces( zone->GetFilledPolysList( layer ), layer, zone, pieces );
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
                                                       const std::vector<PNS::ITEM*>& aOld, const MOVE& aMove,
                                                       std::optional<bool> aOthersGrow, bool& aOutdated,
                                                       std::set<THERMAL>& aStarved ) const
{
    const std::vector<ZONE*>                zones = filledZones();
    std::vector<std::unique_ptr<FOOTPRINT>> moved;
    std::vector<PIECE>                      pieces;

    // The rules may ask for the place
    for( const FOOTPRINT* footprint : aMove.footprints )
    {
        moved.emplace_back( static_cast<FOOTPRINT*>( footprint->Clone() ) );
        moved.back()->SetFlags( ROUTER_TRANSIENT );
        moved.back()->RunOnChildren( []( BOARD_ITEM* aItem ) { aItem->SetFlags( ROUTER_TRANSIENT ); },
                                     RECURSE_MODE::RECURSE );
        moved.back()->Move( aMove.offset );
    }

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
                        // Pads of its own may be kept clear of, too
                        return ( aItem->Net() != aNet || aItem->OfKind( PNS::ITEM::SOLID_T ) )
                               && aItem->Layers().Overlaps( routerLayer )
                               && aItem->Shape( routerLayer )->BBox().Intersects( box );
                    };

            for( const PNS::ITEM* item : aNew )
            {
                if( concerns( item ) )
                    addClearance( zone, layer, item, holes );
            }

            std::vector<const PNS::ITEM*> pads;

            std::ranges::copy_if( aOld, std::back_inserter( pads ),
                                  [&]( const PNS::ITEM* aItem )
                                  { return aItem->OfKind( PNS::ITEM::SOLID_T ) && concerns( aItem ); } );
            findKnownPads( zone, layer, pads );

            for( const PNS::ITEM* item : aOld )
            {
                if( concerns( item ) && isUnknownTo( zone, layer, item ) )
                {
                    addClearance( zone, layer, item, holes );
                    outdated = true;
                }
            }

            for( const FOOTPRINT* footprint : m_board->Footprints() )
            {
                if( std::ranges::find( aMove.footprints, footprint ) != aMove.footprints.end()
                    || !footprint->GetBoundingBox().Intersects( box ) )
                {
                    continue;
                }

                auto [it, isNew] = m_unknownParts.try_emplace( { zone, layer, footprint } );

                if( isNew )
                {
                    it->second = clearancesOf( zone, layer, footprint );
                    std::erase_if( it->second, [&]( const SHAPE_POLY_SET& aClearance )
                                               { return !isUnknownTo( zone, layer, aClearance ); } );
                }

                for( const SHAPE_POLY_SET& clearance : it->second )
                {
                    holes.Append( clearance );
                    outdated = true;
                }
            }

            for( const std::unique_ptr<FOOTPRINT>& footprint : moved )
            {
                if( footprint->GetBoundingBox().Intersects( box ) )
                {
                    for( const SHAPE_POLY_SET& clearance : clearancesOf( zone, layer, footprint.get() ) )
                        holes.Append( clearance );
                }
            }

            // Where tracks went away, now or since the last fill, a zone that comes first may take up all its outline
            for( const ZONE* other : zones )
            {
                if( aOthersGrow.value_or( outdated ) && other->GetNet() != aNet && other->IsOnLayer( layer )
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
                addPieces( zone->GetFilledPolysList( layer ), layer, zone, pieces );
                continue;
            }

            holes.Simplify();

            SHAPE_POLY_SET left = cut( zone, layer, holes, aNode, aStarved );
            left.Fracture();
            addPieces( std::make_shared<SHAPE_POLY_SET>( std::move( left ) ), layer, zone, pieces );
        }
    }

    return pieces;
}


PLANE_CHECK::VERDICT PLANE_CHECK::Suspects( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove ) const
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

        for( const FOOTPRINT* footprint : aMove.footprints )
        {
            BOX2I box = footprint->GetBoundingBox();
            BOX2I moved = box;

            moved.Move( aMove.offset );
            box.Merge( moved );
            box.Inflate( m_board->GetMaxClearanceValue() );

            if( zone->GetBoundingBox().Intersects( box ) )
                touched.insert( zone->GetNet() );
        }
    }

    const bool freed = !removed.empty() || !aMove.footprints.empty();

    // What went away may let a zone grow at its far end, too, and cut others there
    for( bool more = freed; more; )
    {
        more = false;

        for( const ZONE* zone : zones )
        {
            for( ZONE* other : zones )
            {
                if( touched.count( zone->GetNet() ) && !touched.count( other->GetNet() )
                    && zone->HigherPriority( other )
                    && ( zone->GetLayerSet() & other->GetLayerSet() ).any()
                    && zone->GetBoundingBox().Intersects( other->GetBoundingBox() ) )
                {
                    more = touched.insert( other->GetNet() ).second;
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
        auto before =
                [&]( bool aOthersGrow, std::set<THERMAL>& aStarved )
                {
                    return partitionOf( aWorld, net, estimate( net, aWorld, {}, old, {}, aOthersGrow, verdict.outdated,
                                                               aStarved ) );
                };

        auto after =
                [&]( std::optional<bool> aOthersGrow, std::set<THERMAL>& aStarved )
                {
                    return partitionOf( aNode, net, estimate( net, aNode, added, kept, aMove, aOthersGrow,
                                                              verdict.outdated, aStarved ) );
                };

        std::set<THERMAL> starved;
        bool              parted = isParted( partitionOf( aWorld, net, piecesOf( zones, net->GetNetCode() ) ),
                                             after( freed ? std::optional( true ) : std::nullopt, starved ) );

        // With no trial to follow, what older tracks may have done already is not held against this one.  But where
        // zones that may grow would have parted the net already, only a look without them shows what the new track does.
        if( ( parted || !starved.empty() ) && !CanRefill() && verdict.outdated )
        {
            parted = false;
            starved.clear();

            for( const bool othersGrow : { false, true } )
            {
                std::set<THERMAL> starvedBefore;
                std::set<THERMAL> starvedAfter;

                parted |= isParted( before( othersGrow, starvedBefore ), after( othersGrow, starvedAfter ) );
                std::ranges::set_difference( starvedAfter, starvedBefore, std::inserter( starved, starved.end() ) );
            }
        }

        if( parted )
            verdict.harm.parted.insert( net );

        verdict.harm.starved.merge( starved );
    }

    return verdict;
}


PLANE_CHECK::VERDICT PLANE_CHECK::Judge( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove ) const
{
    PNS::NODE::ITEM_VECTOR  removed;
    PNS::NODE::ITEM_VECTOR  added;
    std::set<NETINFO_ITEM*> changed;

    aNode->GetUpdatedItems( removed, added );

    for( const PNS::NODE::ITEM_VECTOR* items : { &removed, &added } )
    {
        for( const PNS::ITEM* item : *items )
        {
            if( NETINFO_ITEM* net = static_cast<NETINFO_ITEM*>( item->Net() ); net && net->GetNetCode() > 0 )
                changed.insert( net );
        }
    }

    const std::vector<ZONE*> zones = filledZones();

    if( CanRefill() )
    {
        HARM all;
        all.parted = changed;

        for( const ZONE* zone : zones )
            all.parted.insert( zone->GetNet() );

        return { Refill( aWorld, aNode, aMove, all ), false };
    }

    VERDICT verdict = Suspects( aWorld, aNode, aMove );

    for( NETINFO_ITEM* net : changed )
    {
        const std::vector<PIECE> pieces = piecesOf( zones, net->GetNetCode() );

        if( isParted( partitionOf( aWorld, net, pieces ), partitionOf( aNode, net, pieces ) ) )
            verdict.harm.parted.insert( net );
    }

    return verdict;
}


int PLANE_CHECK::ReachOf( const THERMAL& aThermal, int aTrackWidth ) const
{
    const auto& [padId, zoneId, layer] = aThermal;
    const PAD*  pad = static_cast<const PAD*>( m_board->ResolveItem( padId ) );
    const ZONE* zone = static_cast<const ZONE*>( m_board->ResolveItem( zoneId ) );

    // The filler leaves out what is narrower than the zone's minimum
    return pad->GetBoundingRadius() + thermalGapOf( pad, zone, layer ) + zone->GetMinThickness()
           + zone->GetOwnClearance( layer ) + aTrackWidth / 2;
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


PLANE_CHECK::HARM PLANE_CHECK::Refill( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove,
                                       const HARM& aSuspected ) const
{
    PNS::NODE::ITEM_VECTOR removed;
    PNS::NODE::ITEM_VECTOR added;
    HARM                   harm;

    aNode->GetUpdatedItems( removed, added );

    FILLED after = fillCopy( aWorld, aNode, removed, added, aMove, aSuspected );

    for( NETINFO_ITEM* net : aSuspected.parted )
    {
        if( isParted( partitionOf( aWorld, net, piecesOf( filledZones(), net->GetNetCode() ) ), after.partitions[net] ) )
            harm.parted.insert( net );
    }

    harm.starved = after.starved;

    // The fills may be old, and the zones cut apart before, or the pads starved
    if( !harm.IsNone() )
    {
        FILLED before = fillCopy( aWorld, aWorld, {}, {}, {}, harm );

        std::erase_if( harm.parted, [&]( NETINFO_ITEM* aNet )
                                    { return !isParted( before.partitions[aNet], after.partitions[aNet] ); } );
        std::erase_if( harm.starved, [&]( const THERMAL& aThermal ) { return before.starved.count( aThermal ); } );
    }

    return harm;
}


std::set<PLANE_CHECK::THERMAL> PLANE_CHECK::starvedOf( BOARD& aBoard )
{
    std::set<THERMAL> starved;
    DRC_ENGINE*       engine = aBoard.GetDesignSettings().m_DRCEngine.get();

    // What DRC_CACHE_GENERATOR prepares for this provider
    for( ZONE* zone : aBoard.Zones() )
    {
        if( zone->GetIsRuleArea() || !zone->IsOnCopperLayer() )
            continue;

        aBoard.m_DRCCopperZones.push_back( zone );

        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
            aBoard.m_ZoneIsolatedIslandsMap[zone][layer] = ISOLATED_ISLANDS();
    }

    aBoard.GetConnectivity()->Build( &aBoard );
    aBoard.GetConnectivity()->FillIsolatedIslandsMap( aBoard.m_ZoneIsolatedIslandsMap, true );

    engine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int aLayer, const std::function<void( PCB_MARKER* )>& )
            {
                starved.insert( { aItem->GetAuxItemID(), aItem->GetMainItemID(), ToLAYER_ID( aLayer ) } );
            } );

    for( DRC_PROVIDER* provider : DRC_PROVIDER_REGISTRY::Instance().GetTestProviders() )
    {
        if( provider->GetName() == wxS( "zone connections" ) )
            provider->Run();
    }

    engine->ClearViolationHandler();
    return starved;
}


PLANE_CHECK::FILLED PLANE_CHECK::fillCopy( PNS::NODE* aWorld, PNS::NODE* aNode, const PNS::NODE::ITEM_VECTOR& aRemoved,
                                           const PNS::NODE::ITEM_VECTOR& aAdded, const MOVE& aMove,
                                           const HARM& aSuspected ) const
{
    // Without a project, view, listeners or undo list: nobody else knows of it
    BOARD                  copy;
    BOARD_DESIGN_SETTINGS& settings = copy.GetDesignSettings();
    PROVIDERS_LOAN         loan( m_board->GetDesignSettings().m_DRCEngine.get() );

    settings = m_board->GetDesignSettings();
    copy.SetCopperLayerCount( m_board->GetCopperLayerCount() );
    copy.SetEnabledLayers( m_board->GetEnabledLayers() );

    std::map<int, const NETINFO_ITEM*> nets;

    for( const NETINFO_ITEM* net : m_board->GetNetInfo() )
    {
        if( net->GetNetCode() > 0 )
            nets[net->GetNetCode()] = net;
    }

    // Everything finds its net by the code it has on the original board, but a board gives out the codes in the order
    // in which nets are added: hence in that order, and with a stand-in for each code that is not in use
    for( int code = 1; !nets.empty() && code <= nets.rbegin()->first; ++code )
    {
        const auto     it = nets.find( code );
        const wxString name = it == nets.end() ? wxString::Format( wxS( "\x01%d" ), code ) : it->second->GetNetname();
        NETINFO_ITEM*  added = new NETINFO_ITEM( &copy, name, code );

        copy.Add( added );
        added->SetNetClass( settings.m_NetSettings->GetEffectiveNetClass( name ) );
        wxASSERT( added->GetNetCode() == code );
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

    for( const auto& [item, change] : m_commit->StagedItems() )
    {
        if( change == CHT_ADD && ( item->Type() == PCB_FOOTPRINT_T || item->Type() == PCB_SHAPE_T ) )
            add( static_cast<BOARD_ITEM*>( item ) );
    }

    for( FOOTPRINT* footprint : copy.Footprints() )
    {
        if( std::ranges::any_of( aMove.footprints,
                                 [&]( const FOOTPRINT* aMoved ) { return aMoved->m_Uuid == footprint->m_Uuid; } ) )
        {
            footprint->Move( aMove.offset );
        }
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

    FILLED filled;

    for( NETINFO_ITEM* net : aSuspected.parted )
        filled.partitions[net] = partitionOf( aNode, net, piecesOf( zones, net->GetNetCode() ) );

    if( !m_board->GetDesignSettings().Ignore( DRCE_STARVED_THERMAL ) )
        filled.starved = starvedOf( copy );

    return filled;
}
