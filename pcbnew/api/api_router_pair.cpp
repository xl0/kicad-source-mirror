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

#include <api/api_router.h>
#include <api/api_router_iface.h>
#include <api/pair_search.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>

#include <base_units.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_rule.h>
#include <footprint.h>
#include <netclass.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <router/pns_joint.h>
#include <router/pns_router.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>
#include <zone.h>

using namespace kiapi::board::commands;

/// How far to keep from the middles of a way that would have cut a zone apart
static const int AVOIDED = pcbIUScale.mmToIU( 0.3 );

/// Ways that break a rule the maps don't know: after so many, no other will be better
constexpr int WAYS_TO_TRY = 200;

/// A difference in length that is worth telling
static const int NOTABLE = pcbIUScale.mmToIU( 0.5 );


/// Tracks of a pair for the design rules to be asked about
static std::array<PCB_TRACK, 2> probesFor( BOARD* aBoard, NETINFO_ITEM* const aNets[2], const SEG& aTrack,
                                           const SEG& aOther, PCB_LAYER_ID aLayer, int aWidth )
{
    std::array<PCB_TRACK, 2> probes = { PCB_TRACK( aBoard ), PCB_TRACK( aBoard ) };

    for( int net : { 0, 1 } )
    {
        probes[net].SetFlags( ROUTER_TRANSIENT );
        probes[net].SetNet( aNets[net] );
        probes[net].SetStart( net ? aOther.A : aTrack.A );
        probes[net].SetEnd( net ? aOther.B : aTrack.B );
        probes[net].SetLayer( aLayer );
        probes[net].SetWidth( aWidth );
    }

    return probes;
}


void API_ROUTER::fitPairToRules( const VECTOR2I& aPos )
{
    DRC_ENGINE*         engine = m_board->GetDesignSettings().m_DRCEngine.get();
    NETINFO_ITEM* const nets[2] = { m_net, static_cast<NETINFO_ITEM*>( m_iface->GetRuleResolver()->DpCoupledNet( m_net ) ) };

    for( auto& [layer, sizes] : m_sizes )
    {
        const auto probes = probesFor( m_board, nets, { aPos, aPos }, { aPos, aPos }, boardLayer( layer ),
                                       sizes.DiffPairWidth() );

        auto fit =
                [&]( DRC_CONSTRAINT_T aType, const PCB_TRACK* aOther, int aValue )
                {
                    const DRC_CONSTRAINT rule = engine->EvalRules( aType, &probes[0], aOther, probes[0].GetLayer() );

                    if( rule.IsNull() || rule.GetSeverity() == RPT_SEVERITY_IGNORE )
                        return aValue;

                    if( rule.GetValue().HasMin() )
                        aValue = std::max( aValue, rule.GetValue().Min() );

                    return rule.GetValue().HasMax() ? std::min( aValue, rule.GetValue().Max() ) : aValue;
                };

        if( engine )
        {
            sizes.SetDiffPairWidth( fit( TRACK_WIDTH_CONSTRAINT, nullptr, sizes.DiffPairWidth() ) );
            sizes.SetDiffPairGap( fit( DIFF_PAIR_GAP_CONSTRAINT, &probes[1], sizes.DiffPairGap() ) );
        }
    }
}


std::optional<wxString> API_ROUTER::gapViolation( const SEG& aTrack, const SEG& aOther, int aLayer, int aGap ) const
{
    const BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    NETINFO_ITEM* const nets[2] = { m_net, static_cast<NETINFO_ITEM*>( m_iface->GetRuleResolver()->DpCoupledNet( m_net ) ) };

    if( !bds.m_DRCEngine )
        return std::nullopt;

    const auto            probes = probesFor( m_board, nets, aTrack, aOther, boardLayer( aLayer ),
                                              m_sizes.at( aLayer ).DiffPairWidth() );
    const DRC_CONSTRAINT  rule = bds.m_DRCEngine->EvalRules( DIFF_PAIR_GAP_CONSTRAINT, &probes[0], &probes[1],
                                                             probes[0].GetLayer() );
    const MINOPTMAX<int>& allowed = rule.GetValue();

    if( rule.IsNull() || rule.GetSeverity() == RPT_SEVERITY_IGNORE
        || ( ( !allowed.HasMin() || aGap >= allowed.Min() - bds.GetDRCEpsilon() )
             && ( !allowed.HasMax() || aGap <= allowed.Max() + bds.GetDRCEpsilon() ) ) )
    {
        return std::nullopt;
    }

    return rule.GetName();
}


std::vector<std::pair<PNS::ITEM*, PAIR_SEARCH::PAD>> API_ROUTER::looseEnds( const std::vector<PNS::ITEM*>& aTracks ) const
{
    std::vector<std::pair<PNS::ITEM*, PAIR_SEARCH::PAD>> ends;

    for( PNS::ITEM* item : aTracks )
    {
        const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( item );

        if( !segment )
            continue;

        for( const SEG& way : { segment->Seg(), segment->Seg().Reversed() } )
        {
            const PNS::JOINT* joint = m_router->GetWorld()->FindJoint( way.B, item->Layer(), item->Net() );

            if( joint && joint->LinkCount() > 1 )
                continue;

            const VECTOR2I along = way.B - way.A;
            const int      heading = KiROUND( std::atan2( along.y, along.x ) / ( M_PI / 4 ) );

            ends.push_back( { item, { way.B, item->Layers(), ( heading + 8 ) % 8 } } );
        }
    }

    return ends;
}


tl::expected<API_ROUTER::PAIR_PLACE, wxString> API_ROUTER::resolvePairEnd( const PAIR_END& aEnd,
                                                                           NETINFO_ITEM* const aNets[2] ) const
{
    typedef std::pair<PNS::ITEM*, PAIR_SEARCH::PAD> SPOT;

    PNS::NODE* world = m_router->GetWorld();
    PAIR_PLACE result;

    // Where a pair can go on from an item of the board
    auto placesOf =
            [&]( const BOARD_CONNECTED_ITEM* aItem ) -> std::vector<SPOT>
            {
                const std::vector<PNS::ITEM*> items = world->FindItemsByParent( aItem );

                if( aItem->Type() == PCB_TRACE_T )
                    return looseEnds( items );

                std::vector<SPOT> places;

                for( PNS::ITEM* item : items )
                {
                    if( item->OfKind( PNS::ITEM::SOLID_T | PNS::ITEM::VIA_T ) )
                        places.push_back( { item, { item->Anchor( 0 ), item->Layers() } } );
                }

                return places;
            };

    auto nearest =
            []( const std::vector<SPOT>& aPlaces, const VECTOR2I& aTo )
            {
                return std::ranges::min_element( aPlaces, {}, [&]( const SPOT& aPlace )
                                                              { return ( aPlace.second.pos - aTo ).SquaredEuclideanNorm(); } );
            };

    auto take =
            [&]( int aNet, const SPOT& aPlace )
            {
                result.items[aNet] = aPlace.first;
                result.place.pads[aNet] = aPlace.second;
            };

    auto copperOf =
            [&]( int aNet )
            {
                std::set<PNS::ITEM*> items;
                world->AllItemsInNet( aNets[aNet], items );
                return std::vector<PNS::ITEM*>( items.begin(), items.end() );
            };

    if( aEnd.item )
    {
        const int                    net = aEnd.item->GetNet() == aNets[0] ? 0 : 1;
        const std::vector<SPOT> places = placesOf( aEnd.item );

        if( places.empty() )
            return tl::unexpected( _( "A pair can begin and end at pads, vias, loose ends of straight tracks and points." ) );

        const SPOT&       own = *nearest( places, aEnd.position.value_or( places.front().second.pos ) );
        std::vector<SPOT> others;

        if( aEnd.partner )
        {
            others = placesOf( aEnd.partner );
        }
        else if( aEnd.item->Type() == PCB_PAD_T )
        {
            for( const PAD* pad : aEnd.item->GetParentFootprint()->Pads() )
            {
                if( pad->GetNet() == aNets[1 - net] )
                    std::ranges::copy( placesOf( pad ), std::back_inserter( others ) );
            }

            // Two resistors, say
            for( PNS::ITEM* item : others.empty() ? copperOf( 1 - net ) : std::vector<PNS::ITEM*>() )
            {
                if( item->OfKind( PNS::ITEM::SOLID_T ) )
                    others.push_back( { item, { item->Anchor( 0 ), item->Layers() } } );
            }
        }
        else if( aEnd.item->Type() == PCB_VIA_T )
        {
            for( PNS::ITEM* item : copperOf( 1 - net ) )
            {
                if( item->OfKind( PNS::ITEM::VIA_T ) )
                    others.push_back( { item, { item->Anchor( 0 ), item->Layers() } } );
            }
        }
        else
        {
            others = looseEnds( copperOf( 1 - net ) );
        }

        std::erase_if( others, [&]( const SPOT& aOther ) { return !aOther.second.layers.Overlaps( own.second.layers ); } );

        if( others.empty() )
        {
            return tl::unexpected( wxString::Format( _( "There is nothing of net %s beside an end of the pair; name it." ),
                                                     aNets[1 - net]->GetNetname() ) );
        }

        take( net, own );
        take( 1 - net, *nearest( others, own.second.pos ) );

        for( PAIR_SEARCH::PAD& pad : result.place.pads )
        {
            if( aEnd.layer == UNDEFINED_LAYER )
                break;

            const PNS_LAYER_RANGE asked( m_iface->GetPNSLayerFromBoardLayer( aEnd.layer ) );

            if( !pad.layers.Overlaps( asked ) )
                return tl::unexpected( _( "An end of the pair is not on the layer that is asked for there." ) );

            pad.layers = asked;
        }

        result.place.middle = ( result.place.pads[0].pos + result.place.pads[1].pos ) / 2;
        return result;
    }

    // Two loose ends beside each other with their middle there, or nothing
    const std::vector<SPOT> negative = looseEnds( copperOf( 1 ) );
    int64_t                 closest = pcbIUScale.mmToIU( 0.1 );

    result.place.isOpen = true;
    result.place.middle = *aEnd.position;

    for( const SPOT& p : looseEnds( copperOf( 0 ) ) )
    {
        std::vector<SPOT> beside;

        std::ranges::copy_if( negative, std::back_inserter( beside ),
                              [&]( const SPOT& aOther )
                              {
                                  return aOther.second.layers.Overlaps( p.second.layers )
                                         && ( aEnd.layer == UNDEFINED_LAYER
                                              || aOther.second.layers.Overlaps(
                                                      m_iface->GetPNSLayerFromBoardLayer( aEnd.layer ) ) );
                              } );

        if( beside.empty() )
            continue;

        const SPOT&    n = *nearest( beside, p.second.pos );
        const VECTOR2I middle = ( p.second.pos + n.second.pos ) / 2;
        const int64_t  distance = ( middle - *aEnd.position ).EuclideanNorm();

        if( distance >= closest )
            continue;

        closest = distance;
        take( 0, p );
        take( 1, n );
        result.place.isOpen = false;
        result.place.middle = middle;
    }

    if( result.place.isOpen )
    {
        result.place.layers = aEnd.layer == UNDEFINED_LAYER
                                      ? PNS_LAYER_RANGE::All()
                                      : PNS_LAYER_RANGE( m_iface->GetPNSLayerFromBoardLayer( aEnd.layer ) );
    }

    return result;
}


std::vector<SHAPE_POLY_SET> API_ROUTER::maskOpenings( PCB_LAYER_ID aLayer, const PAIR_PLACE aEnds[2],
                                                      NETINFO_ITEM* const aNets[2] ) const
{
    const BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    const PCB_LAYER_ID           mask = aLayer == F_Cu ? F_Mask : B_Mask;
    std::vector<SHAPE_POLY_SET>  openings;

    auto add =
            [&]( SHAPE_POLY_SET aShape )
            {
                // One that is there for the pads of the pair can't be kept out of
                for( int end : { 0, 1 } )
                {
                    for( const PAIR_SEARCH::PAD& pad : aEnds[end].place.pads )
                    {
                        if( !aEnds[end].place.isOpen && aShape.Contains( pad.pos ) )
                            return;
                    }
                }

                aShape.Simplify();
                aShape.CacheTriangulation();

                if( aShape.OutlineCount() )
                    openings.push_back( std::move( aShape ) );
            };

    auto addItem =
            [&]( const BOARD_ITEM* aItem, int aExpansion )
            {
                if( !aItem->IsOnLayer( mask ) )
                    return;

                SHAPE_POLY_SET shape;
                aItem->TransformShapeToPolySet( shape, mask, aExpansion + bds.m_SolderMaskToCopperClearance, bds.m_MaxError,
                                                ERROR_OUTSIDE );
                add( std::move( shape ) );
            };

    auto addDrawing =
            [&]( const BOARD_ITEM* aItem )
            {
                const PCB_SHAPE* shape = dynamic_cast<const PCB_SHAPE*>( aItem );
                addItem( aItem, shape ? shape->GetSolderMaskExpansion() : 0 );
            };

    auto addZone =
            [&]( const ZONE* aZone )
            {
                if( !aZone->GetIsRuleArea() && aZone->IsOnLayer( mask ) && aZone->HasFilledPolysForLayer( mask ) )
                    add( *aZone->GetFilledPolysList( mask ) );
            };

    auto addFootprint =
            [&]( const FOOTPRINT* aFootprint )
            {
                if( aFootprint->AllowSolderMaskBridges() )
                    return;

                std::ranges::for_each( aFootprint->GraphicalItems(), addDrawing );
                std::ranges::for_each( aFootprint->Zones(), addZone );

                for( const PAD* pad : aFootprint->Pads() )
                {
                    const int expansion = pad->IsOnLayer( mask ) ? pad->GetSolderMaskExpansion( mask ) : 0;

                    // Else the clearance to its copper keeps the tracks out of it
                    if( pad->GetNet() != aNets[0] && pad->GetNet() != aNets[1]
                        && ( !pad->IsOnLayer( aLayer ) || expansion > aNets[0]->GetNetClass()->GetClearance() ) )
                    {
                        addItem( pad, expansion );
                    }
                }
            };

    auto addAny =
            [&]( BOARD_ITEM* aItem )
            {
                if( ( m_commit->GetStatus( aItem ) & CHT_TYPE ) == CHT_REMOVE )
                    return;

                switch( aItem->Type() )
                {
                case PCB_FOOTPRINT_T: addFootprint( static_cast<const FOOTPRINT*>( aItem ) ); break;
                case PCB_ZONE_T:      addZone( static_cast<const ZONE*>( aItem ) );           break;

                case PCB_TRACE_T:
                case PCB_ARC_T:
                case PCB_VIA_T:

                // Without a shape of their own
                case PCB_NETINFO_T:
                case PCB_GROUP_T:
                case PCB_GENERATOR_T:
                case PCB_MARKER_T:
                case PCB_CONSTRAINT_T: break;

                default:               addDrawing( aItem );                                   break;
                }
            };

    std::ranges::for_each( m_board->Drawings(), addAny );
    std::ranges::for_each( m_board->Zones(), addAny );
    std::ranges::for_each( m_board->Footprints(), addAny );

    for( const auto& [item, change] : m_commit->StagedItems() )
    {
        if( ( change & CHT_TYPE ) == CHT_ADD && item->IsBOARD_ITEM() )
            addAny( static_cast<BOARD_ITEM*>( item ) );
    }

    return openings;
}


PAIR_SEARCH::RESULT API_ROUTER::findPair( const PAIR& aPair, const PAIR_PLACE aEnds[2], const PAIR_RESULT& aLimits,
                                          const std::vector<std::pair<ROUTE_SEARCH::POINT, int>>& aAvoid, int aStep,
                                          int aMaxLeg, bool aEscapes, wxString& aViolation, CLOSED& aClosed )
{
    PNS::NODE*                 world = m_router->GetWorld();
    const PNS::SIZES_SETTINGS& sizes = m_sizes.begin()->second;
    ROUTE_SEARCH::SPEC         wide = searchSpec( true, &aClosed );
    ROUTE_SEARCH::SPEC         bends;
    ROUTE_SEARCH::SPEC         single[2];
    PAIR_SEARCH::SPEC          spec;
    PLAN                       plan;
    int                        dropped = 0;

    wide.mode = PNS::RM_Walkaround;

    for( PCB_LAYER_ID layer : { F_Cu, B_Cu } )
    {
        for( SHAPE_POLY_SET& opening : maskOpenings( layer, aEnds, aLimits.nets ) )
        {
            wide.noVias.push_back( opening );
            wide.noTracks[m_iface->GetPNSLayerFromBoardLayer( layer )].push_back( std::move( opening ) );
        }
    }

    for( int net : { 0, 1 } )
    {
        single[net] = wide;
        single[net].net = aLimits.nets[net];
    }

    wide.vias = false;
    wide.net = aLimits.nets[0];
    wide.partner = aLimits.nets[1];

    for( const auto& [layer, layerSizes] : m_sizes )
    {
        // Closed to it altogether
        if( !wide.widths.contains( layer ) )
            continue;

        const int    width = layerSizes.DiffPairWidth();
        PNS::SEGMENT track( SEG( aEnds[0].place.middle, aEnds[0].place.middle ), aLimits.nets[0] );
        PNS::VIA     via( aEnds[0].place.middle, m_iface->GetViaLayerRange( sizes ), sizes.ViaDiameter(), sizes.ViaDrill(),
                          aLimits.nets[1], VIATYPE::THROUGH );

        track.SetLayer( layer );
        track.SetWidth( width );

        spec.layers.push_back( { layer, width, layerSizes.DiffPairGap(),
                                 ( sizes.ViaDiameter() + width ) / 2 + world->GetClearance( &via, &track ) } );

        // What is right beside a track between two nodes is a little closer to it than to the nodes
        auto widened =
                [&]( int aWidth )
                { return aWidth + KiROUND( (double) aStep * aStep / ( aWidth + 2 * layerSizes.DiffPairGap() ) ); };

        single[0].widths[layer] = single[1].widths[layer] = widened( width );
        wide.widths[layer] = widened( 2 * width + layerSizes.DiffPairGap() );
    }

    bends = wide;

    // By how much the corner of the outer track is further from the middle than the track, where it turns by 45 degrees
    for( const PAIR_SEARCH::LAYER& layer : spec.layers )
        bends.widths[layer.id] += KiROUND( ( layer.width + layer.gap ) * ( 1 / std::cos( M_PI / 8 ) - 1 ) );

    spec.vias = aPair.vias;
    spec.escapes = aEscapes;
    spec.viaDiameter = sizes.ViaDiameter();
    spec.viaPitch = std::max( sizes.ViaDiameter() + sizes.EffectiveDiffPairViaGap(),
                              sizes.ViaDrill() + sizes.GetDiffPairHoleToHole() );
    spec.maxLeg = aMaxLeg;
    spec.maxUncoupled = aLimits.maxUncoupled;
    spec.maxSkew = aLimits.maxSkew;
    spec.isLate = [&]() { return isLate() || dropped >= WAYS_TO_TRY; };

    for( const WAYPOINT& waypoint : aPair.waypoints )
    {
        spec.waypoints.push_back( { waypoint.position, waypoint.layer == UNDEFINED_LAYER
                                                               ? -1
                                                               : m_iface->GetPNSLayerFromBoardLayer( waypoint.layer ) } );
    }

    // The middle of the start is on the grid, so that the pair leaves it with both tracks alike
    const VECTOR2I middle = aEnds[0].place.middle;

    plan.starts.push_back( { nullptr, { middle, 0 } } );
    plan.goals.targets.push_back( { SEG( aEnds[1].place.middle, aEnds[1].place.middle ), PNS_LAYER_RANGE::All() } );

    BOX2I area = searchAreas( plan, aPair.waypoints ).nearby;

    area.SetOrigin( area.GetOrigin() - VECTOR2I( ( area.GetLeft() - middle.x ) % aStep + aStep,
                                                 ( area.GetTop() - middle.y ) % aStep + aStep ) );

    for( int net : { 0, 1 } )
    {
        std::set<PNS::ITEM*> items;
        world->AllItemsInNet( aLimits.nets[net], items );

        for( const PNS::ITEM* item : items )
        {
            for( const PAIR_SEARCH::LAYER& layer : spec.layers )
            {
                if( item->OfKind( PNS::ITEM::HOLE_T ) || !item->Layers().Overlaps( layer.id ) )
                    continue;

                PNS::SEGMENT head( SEG( middle, middle ), aLimits.nets[1 - net] );
                head.SetLayer( layer.id );
                head.SetWidth( layer.width );

                PAIR_SEARCH::OBSTACLE own = { item->Shape( layer.id ), layer.id,
                                              world->GetClearance( item, &head ) + layer.width / 2 };

                for( int end : { 0, 1 } )
                {
                    if( const PNS::ITEM* pad = aEnds[end].items[net];
                        pad && pad->Parent() == item->Parent() && item->OfKind( PNS::ITEM::SOLID_T | PNS::ITEM::VIA_T ) )
                    {
                        own.end = end;
                    }
                }

                spec.own[net].push_back( own );
            }
        }
    }

    spec.isFree =
            [&]( int aNet, int aLayer, const SHAPE_LINE_CHAIN& aLine )
            {
                for( int i = 0; i < aLine.SegmentCount(); ++i )
                {
                    PNS::SEGMENT segment( aLine.CSegment( i ), aLimits.nets[aNet] );
                    segment.SetLayer( aLayer );
                    segment.SetWidth( m_sizes.at( aLayer ).DiffPairWidth() );

                    if( world->CheckColliding( &segment ) )
                        return false;
                }

                return true;
            };

    spec.isAllowed =
            [&]( const PAIR_SEARCH::RESULT& aFound )
            {
                CHANGES changes = changesOf( branchWith( aFound, aLimits.nets ) );

                world->KillChildren();

                for( const auto& [layer, lineP] : aFound.tracks[0].lines )
                {
                    const int gap = m_sizes.at( layer ).DiffPairGap();
                    const int distance = gap + m_sizes.at( layer ).DiffPairWidth();

                    for( const auto& [layerN, lineN] : aFound.tracks[1].lines )
                    {
                        for( int i = 0; layerN == layer && i < lineP.SegmentCount(); ++i )
                        {
                            for( int k = 0; k < lineN.SegmentCount() && changes.violation.IsEmpty(); ++k )
                            {
                                if( PAIR_SEARCH::Beside( lineP.CSegment( i ), lineN.CSegment( k ), distance ) > 0 )
                                {
                                    changes.violation = gapViolation( lineP.CSegment( i ), lineN.CSegment( k ), layer, gap )
                                                                .value_or( wxEmptyString );
                                }
                            }
                        }
                    }
                }

                if( !changes.violation.IsEmpty() )
                {
                    aViolation = changes.violation;
                    dropped++;
                }

                return changes.collisions.empty() && changes.violation.IsEmpty();
            };

    ROUTE_SEARCH       pairMap( *m_router, wide, area, aStep );
    const ROUTE_SEARCH bendMap( *m_router, bends, area, aStep );
    const ROUTE_SEARCH mapP( *m_router, single[0], area, aStep );
    const ROUTE_SEARCH mapN( *m_router, single[1], area, aStep );

    for( const auto& [point, radius] : aAvoid )
        pairMap.Avoid( point.pos, point.layer, radius );

    return PAIR_SEARCH( { pairMap, bendMap, mapP, mapN }, spec ).Find( aEnds[0].place, aEnds[1].place );
}


PNS::NODE* API_ROUTER::branchWith( const PAIR_SEARCH::RESULT& aFound, NETINFO_ITEM* const aNets[2] )
{
    PNS::NODE*                 node = m_router->GetWorld()->Branch();
    const PNS::SIZES_SETTINGS& viaSizes = m_sizes.begin()->second;

    for( int net : { 0, 1 } )
    {
        for( const auto& [layer, chain] : aFound.tracks[net].lines )
        {
            for( int i = 0; i < chain.SegmentCount(); ++i )
            {
                auto segment = std::make_unique<PNS::SEGMENT>( chain.CSegment( i ), aNets[net] );
                segment->SetLayer( layer );
                segment->SetWidth( m_sizes.at( layer ).DiffPairWidth() );
                node->Add( std::move( segment ), true );
            }
        }

        for( const VECTOR2I& pos : aFound.tracks[net].vias )
        {
            node->Add( std::make_unique<PNS::VIA>( pos, m_iface->GetViaLayerRange( viaSizes ), viaSizes.ViaDiameter(),
                                                   viaSizes.ViaDrill(), aNets[net], VIATYPE::THROUGH ) );
        }
    }

    return node;
}


tl::expected<API_ROUTER::PAIR_RESULT, wxString> API_ROUTER::RoutePair( const PAIR& aPair )
{
    PAIR_RESULT result;

    startClock( aPair.maxSeconds );

    if( std::optional<wxString> error = syncWorld() )
        return tl::unexpected( *error );

    PNS::RULE_RESOLVER* rules = m_iface->GetRuleResolver();

    m_net = aPair.net;

    for( const PAIR_END* end : { &aPair.start, &aPair.end } )
    {
        if( end->item && !m_net )
            m_net = end->item->GetNet();
    }

    NETINFO_ITEM* other = m_net ? static_cast<NETINFO_ITEM*>( rules->DpCoupledNet( m_net ) ) : nullptr;

    if( !m_net )
        return tl::unexpected( _( "There is no net at either end; name one." ) );

    if( !other )
    {
        return tl::unexpected( wxString::Format( _( "%s is not of a differential pair: there is no net with the same name "
                                                    "and the other of +/- or P/N at its end." ), m_net->GetNetname() ) );
    }

    result.net = result.nets[0] = m_net;
    result.nets[1] = other;

    if( rules->DpNetPolarity( m_net ) < 0 )
        std::swap( result.nets[0], result.nets[1] );

    PAIR_PLACE ends[2];

    for( int i : { 0, 1 } )
    {
        const PAIR_END& end = i ? aPair.end : aPair.start;

        for( const BOARD_CONNECTED_ITEM* item : { end.item, end.partner } )
        {
            if( item && item->GetNet() != m_net && item->GetNet() != other )
                return tl::unexpected( _( "The ends are of different differential pairs." ) );
        }

        if( end.partner && ( !end.item || end.item->GetNet() == end.partner->GetNet() ) )
            return tl::unexpected( _( "An end's two items are to be one of each net of the pair." ) );

        tl::expected<PAIR_PLACE, wxString> place = resolvePairEnd( end, result.nets );

        if( !place )
            return tl::unexpected( place.error() );

        ends[i] = std::move( *place );
    }

    CONNECTION sizes;
    sizes.layers = aPair.layers;

    if( std::optional<wxString> error = resolveSizes( sizes, ends[0].place.middle ) )
        return tl::unexpected( *error );

    fitPairToRules( ends[0].place.middle );

    // What is connected already
    int connected = 0;

    for( int net : { 0, 1 } )
    {
        const NET_COPPER copper( m_router->GetWorld(), result.nets[net], islandsOf( result.nets[net] ) );
        int              groups[2] = { -1, -2 };

        for( int k = 0; k < copper.Size(); ++k )
        {
            for( int i : { 0, 1 } )
            {
                if( ends[i].items[net] && copper.Item( k ) == ends[i].items[net] )
                    groups[i] = copper.Group( k );
            }
        }

        connected += groups[0] == groups[1];
    }

    if( connected )
    {
        result.status = connected == 2 ? RTS_ALREADY_CONNECTED : RTS_BLOCKED;
        result.message = connected == 2 ? _( "The two ends are connected already." )
                                        : _( "One of the two nets is connected already: remove its track, or lay the other "
                                             "by itself." );
        return result;
    }

    if( const DRC_ENGINE* engine = m_board->GetDesignSettings().m_DRCEngine.get() )
    {
        const SEG  here( ends[0].place.middle, ends[0].place.middle );
        const auto probes = probesFor( m_board, result.nets, here, here, boardLayer( m_sizes.begin()->first ),
                                       m_sizes.begin()->second.DiffPairWidth() );

        auto limit =
                [&]( DRC_CONSTRAINT_T aType ) -> std::optional<int>
                {
                    const DRC_CONSTRAINT constraint = const_cast<DRC_ENGINE*>( engine )->EvalRules(
                            aType, &probes[0], &probes[1], probes[0].GetLayer() );

                    if( constraint.IsNull() || constraint.GetSeverity() == RPT_SEVERITY_IGNORE
                        || constraint.GetOption( DRC_CONSTRAINT::OPTIONS::TIME_DOMAIN ) || !constraint.GetValue().HasMax() )
                    {
                        return std::nullopt;
                    }

                    return constraint.GetValue().Max();
                };

        result.maxUncoupled = limit( MAX_UNCOUPLED_CONSTRAINT );
        result.maxSkew = limit( SKEW_CONSTRAINT );
    }

    double kept = 0;    // for judging, of the time

    if( aPair.ignoreZones )
    {
        m_mostFills = 0;
    }
    else
    {
        if( std::optional<wxString> error = tooSlowToJudge() )
            return tl::unexpected( *error );

        // The search has to leave time for it
        kept = m_planes->SecondsPerFill();
        m_router->SetDeadline( m_end - std::chrono::milliseconds( KiROUND( 1000 * kept ) ) );
    }

    struct CLEANUP
    {
        ~CLEANUP() { world->KillChildren(); }
        PNS::NODE* world;
    } cleanup{ m_router->GetWorld() };

    auto givenUp =
            [&]()
            {
                wxString most;

                if( kept > aPair.maxSeconds / 4 )
                    most = wxString::Format( _( ", of which %.1f are kept to judge the filled zones" ), kept );

                return wxString::Format( _( "Given up as max_seconds was %g%s: allow max_seconds of %d or more." ),
                                         aPair.maxSeconds, most, secondsNeeded() );
            };

    PAIR_SEARCH::RESULT found;
    PNS::NODE*          node = nullptr;
    PLANE_CHECK::HARM   harm;
    wxString            violation;
    CLOSED              closed;

    // Ways that would harm the zones, and what to keep away from for their sake
    std::vector<std::pair<ROUTE_SEARCH::POINT, int>> avoid;
    std::optional<RESULT>                            refused;
    double                                           leftBefore = secondsLeft();

    for( int trials = 3; trials > 0; --trials )
    {
        found = {};

        // Coarse, only near the pads and the plain ways first, which takes a tenth of the time
        for( const bool fine : { false, true } )
        {
            PAIR_SEARCH::RESULT next = findPair( aPair, ends, result, avoid, pcbIUScale.mmToIU( fine ? 0.05 : 0.1 ),
                                                 pcbIUScale.mmToIU( fine ? 4.0 : 2.5 ), fine, violation, closed );

            if( found.outcome != PAIR_SEARCH::OUTCOME::FOUND
                || ( next.outcome == PAIR_SEARCH::OUTCOME::FOUND && next.excess < found.excess ) )
            {
                found = std::move( next );
            }

            if( ( found.outcome == PAIR_SEARCH::OUTCOME::FOUND && found.excess == 0 ) || isLate() )
                break;
        }

        if( found.outcome != PAIR_SEARCH::OUTCOME::FOUND )
            break;

        node = branchWith( found, result.nets );
        harm = aPair.ignoreZones ? PLANE_CHECK::HARM() : harmDone( node );

        if( !isForbidden( harm ) )
        {
            refused.reset();
            break;
        }

        m_router->GetWorld()->KillChildren();

        if( harm.unknown && !refused )
        {
            static_cast<RESULT&>( result ) = refusal( harm );
            return result;
        }

        // The harm that a way before does says more than that there was no time for this one
        if( !harm.unknown )
            refused = refusal( harm );

        // Nor begin what will not come to its end in time
        const double left = secondsLeft();

        if( harm.unknown || ( trials > 1 && left < leftBefore - left ) )
        {
            m_wasLate = true;
            break;
        }

        leftBefore = left;

        for( const PLANE_CHECK::THERMAL& thermal : harm.starved )
        {
            const BOARD_ITEM* pad = m_board->ResolveItem( std::get<0>( thermal ), true );

            if( !pad )
                continue;

            for( const auto& [layer, layerSizes] : m_sizes )
            {
                avoid.push_back( { { pad->GetPosition(), layer },
                                   m_planes->ReachOf( thermal, 2 * layerSizes.DiffPairWidth() + layerSizes.DiffPairGap() ) } );
            }
        }

        for( const auto& [layer, line] : found.tracks[0].lines )
        {
            for( int i = 0; i < line.SegmentCount() && !harm.parted.empty(); ++i )
                avoid.push_back( { { line.CSegment( i ).Center(), layer }, AVOIDED } );
        }
    }

    if( refused )
    {
        static_cast<RESULT&>( result ) = *refused;

        if( m_wasLate )
            addRemark( givenUp(), result );

        return result;
    }

    if( found.outcome != PAIR_SEARCH::OUTCOME::FOUND )
    {
        const VECTOR2I goal = ends[1].place.middle;

        result.status = RTS_NO_PATH;
        result.reached = found.nearest.pos;

        switch( found.outcome )
        {
        case PAIR_SEARCH::OUTCOME::START_BLOCKED:
            result.status = RTS_START_BLOCKED;
            result.message = _( "There is no room at the start for the two tracks to come together." );
            result.reached = ends[0].place.middle;
            break;

        case PAIR_SEARCH::OUTCOME::END_BLOCKED:
            result.message = _( "There is no room at the end for the two tracks to part." );
            result.reached = goal;
            break;

        case PAIR_SEARCH::OUTCOME::WAYPOINT_BLOCKED:
            result.message = _( "The pair does not fit at a waypoint." );
            break;

        default:
            if( !violation.IsEmpty() )
                result.message = wxString::Format( _( "The ways that were found violate %s." ), violation );
            else if( m_wasLate )
                result.message = _( "No way for the pair was found in the time there was." );
            else
                result.message = _( "There is no way for the pair on these layers." );

            break;
        }

        for( const auto& [rule, area] : closed )
        {
            addRemark( area.IsEmpty() ? wxString::Format( _( "It begins in an area with sizes that %s does not allow outside." ),
                                                          rule )
                                      : wxString::Format( _( "Area '%s' is closed to it by %s." ), area, rule ),
                       result );
        }

        if( !closed.empty() )
        {
            const PNS::SIZES_SETTINGS& laid = m_sizes.begin()->second;

            addRemark( wxString::Format( _( "The pair has the sizes that are asked for where it begins, tracks of %g mm with "
                                            "a gap of %g mm: lay it in pieces that begin where their sizes are allowed, "
                                            "the widest first." ),
                                         pcbIUScale.IUTomm( laid.DiffPairWidth() ), pcbIUScale.IUTomm( laid.DiffPairGap() ) ),
                       result );
        }

        // Which side of the straight way from end to end N is on
        auto sideOf =
                [&]( const PAIR_PLACE& aEnd )
                {
                    const VECTOR2D way = goal - ends[0].place.middle;
                    return aEnd.place.isOpen ? 0 : way.Cross( VECTOR2D( aEnd.place.pads[1].pos - aEnd.place.pads[0].pos ) );
                };

        if( sideOf( ends[0] ) * sideOf( ends[1] ) < 0 )
        {
            addRemark( _( "P and N are in opposite order at the two ends: they can cross where vias are allowed, or where "
                          "there is room for both to go around the pads of one end." ),
                       result );
        }

        const int layer = found.outcome == PAIR_SEARCH::OUTCOME::NO_PATH && m_sizes.contains( found.nearest.layer )
                                  ? found.nearest.layer
                                  : m_sizes.begin()->first;

        result.reachedLayer = boardLayer( layer );
        result.remaining = ( goal - result.reached ).EuclideanNorm();
        blockersBetween( result.reached, goal, layer, result );

        if( m_wasLate )
            addRemark( givenUp(), result );

        return result;
    }

    m_router->CommitRouting( node );

    for( int net : { 0, 1 } )
        result.lengths[net] = found.tracks[net].Length();

    const LENGTH nets[2] = { lengthOf( result.nets[0] ), lengthOf( result.nets[1] ) };

    if( nets[0].isWhole && nets[1].isWhole )
        result.netSkew = nets[0].Total() - nets[1].Total();

    // A stub, say
    if( const double before = ( nets[0].tracks - result.lengths[0] ) - ( nets[1].tracks - result.lengths[1] );
        result.netSkew && std::abs( before ) > NOTABLE )
    {
        addRemark( wxString::Format( _( "Of the skew, %.2f mm are from tracks of %s that were there before." ),
                                     pcbIUScale.IUTomm( std::abs( before ) ),
                                     result.nets[before > 0 ? 0 : 1]->GetNetname() ),
                   result );
    }

    result.status = RTS_OK;
    result.uncoupled = found.uncoupled;
    result.vias = 2 * found.tracks[0].vias.size();

    if( found.excess > 0 )
    {
        addRemark( _( "No way was found that keeps to the design rules for uncoupled length and skew; this is the closest." ),
                   result );
    }

    addRemark( timeRemark(), result );
    m_iface->Stage( *m_commit, result );
    return result;
}
