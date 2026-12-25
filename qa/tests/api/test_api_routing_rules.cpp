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

/*
 * The table that GetRoutingRules answers with against DRC_ENGINE::EvalRules(), item by item, for random pairs of items that
 * are on the board.  How the table is looked up here is what board_routing_rules.proto promises, no more.
 */

#include <boost/test/unit_test.hpp>

#include <map>
#include <memory>
#include <random>
#include <set>
#include <vector>

#include <wx/ffile.h>
#include <wx/filename.h>

#include <pcbnew_utils/board_test_utils.h>

#include <api/api_enums.h>
#include <api/api_handler_pcb.h>
#include <api/api_utils.h>
#include <api/board/board_routing_rules.pb.h>
#include <api/common/envelope.pb.h>
#include <api/headless_pcb_context.h>
#include <board.h>
#include <board_design_settings.h>
#include <core/profile.h>
#include <drc/drc_engine.h>
#include <drc/drc_rule.h>
#include <footprint.h>
#include <netclass.h>
#include <pad.h>
#include <pcb_field.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <project/net_settings.h>
#include <settings/settings_manager.h>
#include <zone.h>

using namespace kiapi::board::commands;

namespace
{

struct ROUTING_RULES_FIXTURE
{
    SETTINGS_MANAGER                                                   m_settingsManager;
    std::unique_ptr<BOARD>                                             m_loaded;
    std::shared_ptr<HEADLESS_PCB_CONTEXT>                              m_context;
    std::unique_ptr<API_HANDLER_PCB>                                   m_handler;
    double                                                             m_seconds = 0;
    BOARD*                                                             m_board = nullptr;
    std::shared_ptr<DRC_ENGINE>                                        m_engine;
    RoutingRules                                                       m_rules;
    std::map<std::string, int>                                         m_groupOf;
    std::map<std::string, int>                                         m_itemGroupOf;
    std::set<std::string>                                              m_unresolved;
    std::map<std::pair<std::string, int>, int>                         m_unresolvedTypes;    ///< And what they demand at least

    using ROW_KEY = std::tuple<int, int, int, int, int>;    ///< Kind, group and region of a, kind and region of b
    std::map<ROW_KEY, std::map<std::pair<int, int>, std::vector<const RoutingClearance*>>> m_rows;

    /// The regions' outlines, a little less and a little more, and the regions of tracks and vias already looked at
    std::vector<std::pair<SHAPE_POLY_SET, SHAPE_POLY_SET>>             m_outlines;
    std::map<std::pair<const BOARD_ITEM*, PCB_LAYER_ID>, std::optional<int>> m_regionOf;

    void load( const wxString& aDemo )
    {
        KI_TEST::LoadBoard( m_settingsManager, wxS( "../../../demos/" ) + aDemo, m_loaded );
        m_board = m_loaded.get();
        m_context = std::make_shared<HEADLESS_PCB_CONTEXT>( std::move( m_loaded ), &m_settingsManager.Prj(), nullptr );
        m_handler = std::make_unique<API_HANDLER_PCB>( m_context );
        m_engine = m_board->GetDesignSettings().m_DRCEngine;
    }

    void ask()
    {
        m_rules.Clear();
        m_groupOf.clear();
        m_itemGroupOf.clear();
        m_unresolved.clear();
        m_unresolvedTypes.clear();
        m_rows.clear();
        m_outlines.clear();
        m_regionOf.clear();

        GetRoutingRules command;
        command.mutable_board()->set_type( kiapi::common::types::DocumentType::DOCTYPE_PCB );
        command.mutable_board()->set_board_filename( wxFileName( m_board->GetFileName() ).GetFullName().ToStdString() );

        kiapi::common::ApiRequest request;
        request.mutable_header()->set_client_name( "kicad.qa" );
        BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

        PROF_TIMER timer;
        API_RESULT result = m_handler->Handle( request );
        timer.Stop();
        m_seconds = timer.msecs() / 1000;

        BOOST_REQUIRE_MESSAGE( result.has_value(), "GetRoutingRules failed: " << result.error().error_message() );
        BOOST_REQUIRE( result->message().UnpackTo( &m_rules ) );

        BOOST_TEST_MESSAGE( m_board->GetFileName().AfterLast( '/' )
                            << ": " << timer.msecs() << " ms, " << m_rules.ByteSizeLong() << " bytes, "
                            << m_rules.groups_size() << " net groups, " << m_rules.items_size() << " item groups, "
                            << m_rules.clearances_size() << " clearances, " << m_rules.spokes_size() << " spokes, "
                            << m_rules.regions_size() << " regions, " << m_rules.unresolved_size() << " unresolved" );

        for( const RoutingRegion& region : m_rules.regions() )
        {
            auto& [less, more] = m_outlines.emplace_back();
            less = more = kiapi::common::UnpackPolySet( region.outline() );
            less.Deflate( pcbIUScale.mmToIU( 0.002 ), CORNER_STRATEGY::ALLOW_ACUTE_CORNERS, ARC_LOW_DEF );
            more.Inflate( pcbIUScale.mmToIU( 0.002 ), CORNER_STRATEGY::ALLOW_ACUTE_CORNERS, ARC_LOW_DEF );
        }

        for( int ii = 0; ii < m_rules.groups_size(); ++ii )
        {
            for( const std::string& net : m_rules.groups( ii ).nets() )
                BOOST_CHECK_MESSAGE( m_groupOf.try_emplace( net, ii ).second, net << " is in two groups" );
        }

        for( int ii = 0; ii < m_rules.items_size(); ++ii )
        {
            for( const kiapi::common::types::KIID& item : m_rules.items( ii ).items() )
                BOOST_CHECK( m_itemGroupOf.try_emplace( item.value(), ii ).second );
        }

        for( const UnresolvedRule& rule : m_rules.unresolved() )
        {
            m_unresolved.insert( rule.rule() );
            m_unresolvedTypes[{ rule.rule(), rule.type() }] = rule.value().min();
        }

        for( const RoutingClearance& row : m_rules.clearances() )
        {
            int which = row.b().which_case();
            int id = which == RoutingSide::kGroup ? row.b().group() : which == RoutingSide::kItemGroup ? row.b().item_group() : 0;
            m_rows[{ row.a().kind(), row.a().group(), row.a().has_region() ? row.a().region() : -1, row.b().kind(),
                     row.b().has_region() ? row.b().region() : -1 }][{ row.relation(), which * 100000 + id }]
                    .push_back( &row );
        }
    }

    static bool isOn( const google::protobuf::RepeatedField<int>& aLayers, PCB_LAYER_ID aLayer )
    {
        return aLayers.empty()
               || std::ranges::count( aLayers, (int) ToProtoEnum<PCB_LAYER_ID, kiapi::board::types::BoardLayer>( aLayer ) );
    }

    /// The region a track or via is in, -1 for none, or nothing if it lies on a border
    std::optional<int> regionOf( const BOARD_ITEM* aItem, PCB_LAYER_ID aLayer )
    {
        auto [it, isNew] = m_regionOf.try_emplace( { aItem, aLayer }, -1 );

        if( !isNew )
            return it->second;

        std::shared_ptr<SHAPE> shape = aItem->GetEffectiveShape( aLayer );
        SHAPE_POLY_SET         polygon;
        aItem->TransformShapeToPolygon( polygon, aLayer, 0, ARC_HIGH_DEF, ERROR_INSIDE );

        for( int ii = 0; ii < m_rules.regions_size(); ++ii )
        {
            const RoutingRegion& region = m_rules.regions( ii );
            const auto& [less, more] = m_outlines[ii];

            if( !isOn( region.layers(), aLayer ) || !more.Collide( shape.get() ) )
                continue;

            SHAPE_POLY_SET outside = polygon;
            outside.BooleanSubtract( less );

            const bool touches = less.Collide( shape.get() );
            const bool inside = outside.IsEmpty();

            if( region.reach() == RRR_INSIDE && !inside )
            {
                outside = polygon;
                outside.BooleanSubtract( more );

                if( !outside.IsEmpty() )
                    continue;
            }

            if( ( region.reach() == RRR_TOUCHING ? !touches : !inside ) || it->second != -1 )
            {
                it->second = std::nullopt;
                return std::nullopt;
            }

            it->second = ii;
        }

        return it->second;
    }

    /// The same if no layer matters: the region that an item is in on all its layers
    std::optional<int> regionOf( const BOARD_ITEM* aItem )
    {
        std::set<std::optional<int>> regions;

        const LSET                   layers = aItem->GetLayerSet() & LSET::AllCuMask( m_board->GetCopperLayerCount() );

        for( PCB_LAYER_ID layer : layers.CuStack() )
            regions.insert( regionOf( aItem, layer ) );

        return regions.size() == 1 ? *regions.begin() : std::nullopt;
    }

    static std::string netName( const BOARD_ITEM* aItem )
    {
        const BOARD_CONNECTED_ITEM* item = dynamic_cast<const BOARD_CONNECTED_ITEM*>( aItem );
        return item && item->GetNetCode() > 0 ? std::string( item->GetNetname().ToUTF8() ) : std::string();
    }

    static RoutingItemKind kindOf( const BOARD_ITEM* aItem )
    {
        if( aItem->IsOnLayer( Edge_Cuts ) || aItem->IsOnLayer( Margin ) )
            return RIK_EDGE;

        switch( aItem->Type() )
        {
        case PCB_TRACE_T:
        case PCB_ARC_T:  return RIK_TRACK;
        case PCB_VIA_T:  return RIK_VIA;
        case PCB_ZONE_T: return RIK_ZONE;
        case PCB_PAD_T:  return aItem->IsOnCopperLayer() ? RIK_PAD : RIK_HOLE;
        default:         return RIK_SHAPE;
        }
    }

    const RoutingClearance* find( const BOARD_ITEM* aFirst, int aFirstRegion, const BOARD_ITEM* aSecond, int aSecondRegion,
                                  PCB_LAYER_ID aLayer, RoutingNetRelation aRelation ) const
    {
        const int kind = kindOf( aSecond );
        const int group = m_groupOf.at( netName( aFirst ) );
        auto      itemGroup = m_itemGroupOf.find( aSecond->m_Uuid.AsStdString() );
        auto      rows = m_rows.find( { kindOf( aFirst ), group, aFirstRegion, kind, aSecondRegion } );

        if( rows == m_rows.end() )
            rows = m_rows.find( { kindOf( aFirst ), group, -1, kind, -1 } );

        if( rows == m_rows.end() )
            return nullptr;

        auto row =
                [&]( int aWhich ) -> const RoutingClearance*
                {
                    if( auto it = rows->second.find( { aRelation, aWhich } ); it != rows->second.end() )
                    {
                        for( const RoutingClearance* candidate : it->second )
                        {
                            if( isOn( candidate->layers(), aLayer ) )
                                return candidate;
                        }
                    }

                    return nullptr;
                };

        if( itemGroup != m_itemGroupOf.end() )
        {
            if( const RoutingClearance* found = row( RoutingSide::kItemGroup * 100000 + itemGroup->second ) )
                return found;
        }

        if( const RoutingClearance* found = row( RoutingSide::kGroup * 100000 + m_groupOf.at( netName( aSecond ) ) ) )
            return found;

        return row( 0 );
    }

    bool isUnresolved( const DRC_RULE* aRule, DRC_CONSTRAINT_T aType ) const
    {
        return aRule && !aRule->IsImplicit()
               && m_unresolvedTypes.contains( { std::string( aRule->m_Name.ToUTF8() ),
                                                ToProtoEnum<DRC_CONSTRAINT_T, kiapi::board::CustomRuleConstraintType>( aType ) } );
    }

    struct DEMAND
    {
        int                value = 0;
        std::optional<int> unresolved;    ///< A rule decided that the answer calls unresolved, and says it demands this
    };

    /// What EvalRules() says
    DEMAND eval( DRC_CONSTRAINT_T aType, const BOARD_ITEM* aFirst, const BOARD_ITEM* aSecond, PCB_LAYER_ID aLayer ) const
    {
        DRC_CONSTRAINT constraint = m_engine->EvalRules( aType, aFirst, aSecond, aLayer );
        DEMAND         demand;

        if( constraint.GetSeverity() != RPT_SEVERITY_IGNORE && constraint.GetValue().HasMin() )
            demand.value = std::max( 0, constraint.GetValue().Min() );

        if( const DRC_RULE* rule = constraint.GetMinRule(); isUnresolved( rule, aType ) )
        {
            demand.unresolved = m_unresolvedTypes.at(
                    { std::string( rule->m_Name.ToUTF8() ),
                      ToProtoEnum<DRC_CONSTRAINT_T, kiapi::board::CustomRuleConstraintType>( aType ) } );
        }

        return demand;
    }

    void comparePairs( int aCount )
    {
        std::map<int, std::vector<BOARD_ITEM*>> byKind;
        std::vector<BOARD_ITEM*>                routed;

        auto add =
                [&]( BOARD_ITEM* aItem )
                {
                    if( aItem->Type() == PCB_ZONE_T && static_cast<ZONE*>( aItem )->GetIsRuleArea() )
                        return;

                    if( aItem->IsOnCopperLayer() || aItem->IsOnLayer( Edge_Cuts ) || aItem->IsOnLayer( Margin )
                        || ( aItem->Type() == PCB_PAD_T && aItem->HasHole() ) )
                    {
                        byKind[kindOf( aItem )].push_back( aItem );
                    }
                };

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            add( track );

            if( track->Type() != PCB_VIA_T || static_cast<PCB_VIA*>( track )->GetViaType() == VIATYPE::THROUGH )
                routed.push_back( track );
        }

        for( FOOTPRINT* footprint : m_board->Footprints() )
        {
            for( PAD* pad : footprint->Pads() )
                add( pad );

            for( BOARD_ITEM* item : footprint->GraphicalItems() )
                add( item );

            for( ZONE* zone : footprint->Zones() )
                add( zone );
        }

        for( ZONE* zone : m_board->Zones() )
            add( zone );

        for( BOARD_ITEM* item : m_board->Drawings() )
            add( item );

        std::mt19937     random( 1 );
        std::vector<int> kinds;
        int              compared = 0, skipped = 0, wrong = 0, special = 0, inRegion = 0, onBorder = 0;
        std::map<int, int> relations;

        std::map<NETINFO_ITEM*, std::vector<BOARD_ITEM*>> ofNet;
        std::vector<BOARD_ITEM*>                          paired;

        for( auto& [kind, items] : byKind )
        {
            kinds.push_back( kind );

            for( BOARD_ITEM* item : items )
            {
                if( item->IsConnected() )
                    ofNet[static_cast<BOARD_CONNECTED_ITEM*>( item )->GetNet()].push_back( item );
            }
        }

        for( BOARD_ITEM* item : routed )
        {
            NETINFO_ITEM* partner = m_board->DpCoupledNet( static_cast<PCB_TRACK*>( item )->GetNet() );

            if( partner && ofNet.contains( partner ) )
                paired.push_back( item );
        }

        for( int ii = 0; ii < aCount; ++ii )
        {
            // By turns with anything, and with something of the partner's net or its own
            const bool   own = ii % 8 == 0;
            const bool   coupled = ii % 8 == 1 && !paired.empty();
            BOARD_ITEM*  first = coupled ? paired[random() % paired.size()] : routed[random() % routed.size()];
            NETINFO_ITEM* firstNet = static_cast<PCB_TRACK*>( first )->GetNet();
            std::vector<BOARD_ITEM*>& others = coupled ? ofNet[m_board->DpCoupledNet( firstNet )]
                                               : own   ? ofNet[firstNet]
                                                       : byKind[kinds[random() % kinds.size()]];
            BOARD_ITEM*  second = others[random() % others.size()];
            RoutingItemKind           kind = kindOf( second );

            if( first == second )
                continue;

            LSET layers = first->GetLayerSet() & LSET::AllCuMask( m_board->GetCopperLayerCount() );

            if( kind != RIK_EDGE && kind != RIK_HOLE )
                layers &= second->GetLayerSet();

            NETINFO_ITEM*      net = static_cast<PCB_TRACK*>( first )->GetNet();
            const std::string  otherNet = netName( second );
            NETINFO_ITEM*      partner = m_board->DpCoupledNet( net );
            RoutingNetRelation relation = RNR_OTHER;

            if( otherNet == netName( first ) && second->IsConnected() && kind != RIK_EDGE )
                relation = RNR_SAME;
            else if( partner && otherNet == std::string( partner->GetNetname().ToUTF8() ) )
                relation = RNR_PARTNERS;

            special += m_itemGroupOf.contains( second->m_Uuid.AsStdString() );

            const bool               isNew = kind == RIK_TRACK || kind == RIK_VIA;
            const std::optional<int> firstRegion = regionOf( first );
            const std::optional<int> secondRegion = isNew ? regionOf( second ) : -1;

            for( PCB_LAYER_ID layer : layers.CuStack() )
            {
                const std::optional<int> from = regionOf( first, layer );
                const std::optional<int> to = isNew ? regionOf( second, layer ) : -1;

                if( !from || !to )
                {
                    onBorder++;
                    continue;
                }

                const RoutingClearance* row = nullptr;
                const RoutingClearance* drills = nullptr;

                inRegion += *from >= 0 || *to >= 0;

                if( relation != RNR_OTHER )
                    row = drills = find( first, *from, second, *to, layer, relation );

                if( !row && relation != RNR_SAME )
                    row = find( first, *from, second, *to, layer, RNR_OTHER );

                if( !drills || !drills->has_hole_to_hole() )
                    drills = find( first, *from, second, *to, layer, RNR_OTHER );

                auto check =
                        [&]( const char* aWhat, bool aGiven, const kiapi::common::types::Distance& aTold,
                             const DEMAND& aExpected )
                        {
                            const int told = aGiven ? kiapi::common::UnpackDistance( aTold ) : 0;
                            bool      right = told == aExpected.value;

                            if( aExpected.unresolved )
                            {
                                // The stricter of both must do
                                right = std::max( told, *aExpected.unresolved ) >= aExpected.value;
                                skipped++;
                            }
                            else
                            {
                                compared++;
                                relations[relation]++;
                            }

                            if( !right && ++wrong <= 20 )
                            {
                                BOOST_TEST_ERROR( aWhat << " of " << first->GetClass() << " " << netName( first ) << " and "
                                                        << second->GetClass() << " " << otherNet << " "
                                                        << second->m_Uuid.AsStdString() << " on " << LSET::Name( layer )
                                                        << ": told " << told << ", EvalRules has " << aExpected.value
                                                        << ", relation " << relation );
                            }
                        };

                auto larger =
                        []( const DEMAND& a, const DEMAND& b )
                        {
                            DEMAND both{ std::max( a.value, b.value ) };

                            if( a.unresolved || b.unresolved )
                                both.unresolved = std::max( a.unresolved.value_or( 0 ), b.unresolved.value_or( 0 ) );

                            return both;
                        };

                const RoutingClearance none;
                const RoutingClearance& told = row ? *row : none;

                if( kind == RIK_EDGE )
                {
                    const bool outline = second->IsOnLayer( Edge_Cuts );

                    if( firstRegion )
                    {
                        check( "edge", told.has_copper(), told.copper(),
                               larger( eval( EDGE_CLEARANCE_CONSTRAINT, second, first, UNDEFINED_LAYER ),
                                       outline ? eval( PHYSICAL_CLEARANCE_CONSTRAINT, first, second, layer ) : DEMAND() ) );
                    }

                    if( first->HasHole() && outline )
                    {
                        check( "hole to edge", told.has_hole(), told.hole(),
                               eval( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT, first, second, layer ) );
                    }

                    continue;
                }

                if( kind != RIK_HOLE )
                {
                    check( "copper", told.has_copper(), told.copper(),
                           larger( relation == RNR_SAME ? DEMAND() : eval( CLEARANCE_CONSTRAINT, first, second, layer ),
                                   eval( PHYSICAL_CLEARANCE_CONSTRAINT, first, second, layer ) ) );
                }

                if( first->HasHole() || second->HasHole() )
                {
                    check( "hole", told.has_hole(), told.hole(),
                           larger( relation == RNR_SAME ? DEMAND() : eval( HOLE_CLEARANCE_CONSTRAINT, first, second, layer ),
                                   eval( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT, first, second, layer ) ) );
                }

                if( first->HasHole() && second->HasHole() && firstRegion && secondRegion )
                {
                    check( "hole to hole", drills && drills->has_hole_to_hole(),
                           drills ? drills->hole_to_hole() : none.copper(),
                           eval( HOLE_TO_HOLE_CONSTRAINT, first, second, UNDEFINED_LAYER ) );
                }
            }
        }

        BOOST_TEST_MESSAGE( compared << " distances compared (" << relations[RNR_SAME] << " of one net, "
                                     << relations[RNR_PARTNERS] << " of partners; " << special
                                     << " pairs with an item group, " << inRegion << " in a region), " << wrong
                                     << " wrong, " << skipped << " decided by an unresolved rule, " << onBorder
                                     << " left out on a border" );
        BOOST_CHECK_EQUAL( wrong, 0 );
        BOOST_CHECK_GT( compared, aCount / 2 );
        BOOST_CHECK( m_rules.regions().empty() || inRegion > aCount / 100 );
    }

    void compareSizes()
    {
        int compared = 0, skipped = 0, wrong = 0;

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( track->Type() == PCB_VIA_T && static_cast<PCB_VIA*>( track )->GetViaType() != VIATYPE::THROUGH )
                continue;

            const RoutingNetGroup& group = m_rules.groups( m_groupOf.at( netName( track ) ) );

            for( PCB_LAYER_ID layer : track->GetLayerSet().CuStack() )
            {
                const RoutingSize*       size = nullptr;
                const std::optional<int> region = regionOf( track, layer );

                if( !region )
                    continue;

                for( const RoutingSize& candidate : group.sizes() )
                {
                    if( isOn( candidate.layers(), layer ) && ( !candidate.has_region() || (int) candidate.region() == *region )
                        && !( size && size->has_region() ) )
                    {
                        size = &candidate;
                    }
                }

                BOOST_REQUIRE( size );

                auto check =
                        [&]( DRC_CONSTRAINT_T aType, PCB_LAYER_ID aLayer, const kiapi::common::types::MinOptMax& aTold )
                        {
                            DRC_CONSTRAINT constraint = m_engine->EvalRules( aType, track, nullptr, aLayer );

                            for( DRC_RULE* rule : { constraint.GetMinRule(), constraint.GetOptRule(), constraint.GetMaxRule() } )
                            {
                                if( isUnresolved( rule, aType ) )
                                {
                                    skipped++;
                                    return;
                                }
                            }

                            const MINOPTMAX<int>& value = constraint.GetValue();
                            compared++;

                            if( value.HasMin() != aTold.has_min() || value.HasOpt() != aTold.has_opt()
                                || value.HasMax() != aTold.has_max() || ( value.HasMin() && value.Min() != aTold.min() )
                                || ( value.HasOpt() && value.Opt() != aTold.opt() )
                                || ( value.HasMax() && value.Max() != aTold.max() ) )
                            {
                                if( ++wrong <= 20 )
                                {
                                    BOOST_TEST_ERROR( "constraint " << aType << " of " << track->GetClass() << " "
                                                                    << netName( track ) << " on " << LSET::Name( layer )
                                                                    << ": told " << aTold.ShortDebugString() );
                                }
                            }
                        };

                if( track->Type() == PCB_VIA_T )
                {
                    check( VIA_DIAMETER_CONSTRAINT, layer, size->via_diameter() );

                    if( regionOf( track ) )
                        check( HOLE_SIZE_CONSTRAINT, UNDEFINED_LAYER, size->via_drill() );

                    check( ANNULAR_WIDTH_CONSTRAINT, layer, size->annular_width() );
                }
                else
                {
                    check( TRACK_WIDTH_CONSTRAINT, layer, size->track_width() );
                }
            }
        }

        BOOST_TEST_MESSAGE( compared << " sizes compared, " << wrong << " wrong, " << skipped
                                     << " decided by an unresolved rule" );
        BOOST_CHECK_EQUAL( wrong, 0 );
    }

    /// Replaces the custom rules of the board
    void setRules( const wxString& aText )
    {
        wxString path = wxFileName::CreateTempFileName( wxS( "routing_rules" ) );

        {
            wxFFile file( path, "w" );
            file.Write( aText );
        }

        m_engine->InitEngine( wxFileName( path ) );
        wxRemoveFile( path );
    }

    /// Names of some nets with tracks, all different
    std::vector<wxString> someNets( size_t aCount )
    {
        std::vector<wxString> names;

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( names.size() < aCount && track->GetNetCode() > 0 && !m_board->DpCoupledNet( track->GetNet() )
                && !std::ranges::count( names, track->GetNetname() ) )
            {
                names.push_back( track->GetNetname() );
            }
        }

        BOOST_REQUIRE_EQUAL( names.size(), aCount );
        return names;
    }
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( ApiRoutingRules, ROUTING_RULES_FIXTURE )


BOOST_AUTO_TEST_CASE( Jetson )
{
    load( wxS( "jetson-agx-thor-baseboard/jetson-agx-thor-baseboard" ) );
    ask();
    comparePairs( 20000 );
    compareSizes();
}


BOOST_AUTO_TEST_CASE( VmeWren )
{
    load( wxS( "vme-wren/vme-wren" ) );
    ask();
    comparePairs( 20000 );
    compareSizes();
}


BOOST_AUTO_TEST_CASE( Video )
{
    load( wxS( "video/video" ) );
    ask();
    comparePairs( 20000 );
    compareSizes();
}


// Rules of the kinds that the demos lack
BOOST_AUTO_TEST_CASE( ManyKindsOfRules )
{
    load( wxS( "video/video" ) );

    std::vector<wxString> nets = someNets( 6 );
    wxString              reference;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        if( footprint->Pads().size() > 20 )
            reference = footprint->GetReference();
    }

    BOOST_REQUIRE( !reference.IsEmpty() );

    setRules( wxS( "(version 1)\n" )
              + wxString::Format( wxS( "(rule two_nets (constraint clearance (min 0.5mm))"
                                       " (condition \"A.NetName == '%s' && B.NetName == '%s'\"))\n" ), nets[0], nets[1] )
              + wxString::Format( wxS( "(rule not_net (constraint clearance (min 0.31mm))"
                                       " (condition \"A.NetName == '%s' && B.NetName != '%s'\"))\n" ), nets[2], nets[3] )
              + wxString::Format( wxS( "(rule part (constraint clearance (min 0.41mm)) (constraint hole_clearance (min 0.42mm))"
                                       " (condition \"A.memberOfFootprint('%s')\"))\n" ), reference )
              + wxString::Format( wxS( "(rule net_and_part (layer outer) (constraint clearance (min 0.6mm))"
                                       " (condition \"A.NetName == '%s' && B.Reference == '%s'\"))\n" ), nets[4], reference )
              + wxS( "(rule vias (constraint hole_to_hole (min 0.7mm))"
                     " (condition \"A.Type == 'Via' && B.Type == 'Via' && A.NetName == B.NetName\"))\n" )
              + wxS( "(rule zones (constraint clearance (min 0.27mm))"
                     " (condition \"A.Type == 'Zone' && B.Type == 'Track'\"))\n" )
              + wxString::Format( wxS( "(rule physical (constraint physical_clearance (min 0.33mm)) (constraint physical_hole_clearance (min 0.7mm))"
                                       " (condition \"A.NetName == '%s'\"))\n" ), nets[5] )
              + wxString::Format( wxS( "(rule width (layer outer) (constraint track_width (min 0.2mm) (opt 0.4mm) (max 1mm))"
                                       " (condition \"A.NetName == '%s'\"))\n" ), nets[5] )
              + wxS( "(rule edge (constraint edge_clearance (min 0.9mm)) (condition \"A.Type == 'Via' || B.Type == 'Via'\"))\n" )
              + wxS( "(rule wide (constraint clearance (min 0.8mm)) (condition \"A.Width > 0.9mm\"))\n" )
              + wxS( "(rule ignored (constraint length (max 80mm)))\n"
                     "(rule asserted (constraint assertion \"A.Layer == 'F.Cu'\") (condition \"A.Type == 'Track'\"))\n"
                     "(rule stack (constraint microvia_stack_depth (max 1)))\n" ) );

    ask();
    BOOST_CHECK( m_unresolved == std::set<std::string>( { "wide", "ignored", "asserted", "stack" } ) );
    comparePairs( 60000 );
    compareSizes();
}


// Areas that overlap, are on some layers only, and are asked for in all ways; and courtyards
// As in the rule sets that are published for board makers
BOOST_AUTO_TEST_CASE( SameAndDifferentNets )
{
    const std::vector<std::pair<wxString, wxString>> rules = {
        { wxS( "clearance (min 0.23mm)" ), wxS( "A.Pad_Type == 'Through-hole' && B.Type == 'Track' && A.Net != B.Net" ) },
        { wxS( "clearance (min 0.29mm)" ), wxS( "A.Type == 'Via' && B.Layer == 'F.Cu' && A.NetName != B.NetName" ) },
        { wxS( "clearance (min 0.33mm)" ), wxS( "(A.Type == 'Pad' || A.Type == 'Via') && B.Type == 'Zone' && !(A.Net == B.Net)" ) },
        { wxS( "clearance (min 0.41mm)" ), wxS( "A.Net == B.Net" ) },
        { wxS( "hole_clearance (min 0.37mm)" ), wxS( "A.isPlated() && B.Type == 'track' && B.net!=A.net" ) },
        { wxS( "hole_to_hole (min 0.61mm)" ), wxS( "A.Net != B.Net" ) },
        { wxS( "hole_to_hole (min 0.31mm)" ), wxS( "A.Type == 'Via' && B.Type == A.Type && B.Net==A.Net" ) },
        { wxS( "hole_to_hole (min 0.35mm)" ), wxS( "A.Type == 'Pad' && B.Type == 'Via' && A.NetName == B.NetName" ) },
        { wxS( "physical_clearance (min 0.12mm)" ), wxS( "A.Type == 'Via' && B.Type == 'Pad' && A.Net == B.Net" ) },
        { wxS( "edge_clearance (min 0.44mm)" ), wxS( "A.Net != B.Net" ) }
    };

    load( wxS( "video/video" ) );

    // Some of the copper without a net
    for( size_t ii = 0; ii < m_board->Tracks().size(); ii += 5 )
        m_board->Tracks()[ii]->SetNetCode( 0 );

    wxString all = wxS( "(version 1)\n" );

    for( size_t ii = 0; ii < rules.size(); ++ii )
    {
        const wxString rule = wxString::Format( wxS( "(rule r%zu (constraint %s) (condition \"%s\"))\n" ), ii, rules[ii].first,
                                                rules[ii].second );
        all += rule;

        // Alone too: a later rule hides an earlier one
        BOOST_TEST_CONTEXT( rule.ToStdString() )
        {
            setRules( wxS( "(version 1)\n" ) + rule );
            ask();
            BOOST_CHECK( m_unresolved.empty() );
            comparePairs( 20000 );

            // The board's edge has no net that could be the same
            for( const RoutingClearance& row : m_rules.clearances() )
                BOOST_REQUIRE( row.relation() != RNR_SAME || row.b().kind() != RIK_EDGE );
        }
    }

    // Not of whether both are of one net
    setRules( all + wxString::Format( wxS( "(rule named (constraint clearance (min 0.9mm)) (condition \"A.Net != B.Net && A.Net == '%s'\"))\n" ),
                                      someNets( 1 ).front() ) );
    ask();
    BOOST_CHECK( m_unresolved == std::set<std::string>( { "named" } ) );
    comparePairs( 60000 );
}


BOOST_AUTO_TEST_CASE( Regions )
{
    load( wxS( "video/video" ) );

    const BOX2I    box = m_board->GetBoardEdgesBoundingBox();
    const wxString net = someNets( 1 ).front();

    auto addArea =
            [&]( const wxString& aName, const LSET& aLayers, double aLeft, double aTop, double aRight, double aBottom )
            {
                auto at = [&]( double x, double y )
                          {
                              return VECTOR2I( box.GetX() + KiROUND( x * box.GetWidth() ),
                                               box.GetY() + KiROUND( y * box.GetHeight() ) );
                          };

                ZONE* area = new ZONE( m_board );
                area->SetIsRuleArea( true );
                area->SetDoNotAllowTracks( false );
                area->SetDoNotAllowVias( false );
                area->SetDoNotAllowZoneFills( false );
                area->SetDoNotAllowPads( false );
                area->SetDoNotAllowFootprints( false );
                area->SetZoneName( aName );
                area->SetLayerSet( aLayers );
                area->Outline()->AddOutline( SHAPE_LINE_CHAIN(
                        { at( aLeft, aTop ), at( aRight, aTop + 0.05 ), at( aRight, aBottom ), at( aLeft, aBottom ) }, true ) );
                m_board->Add( area );
            };

    addArea( wxS( "one" ), LSET( { F_Cu } ), 0.1, 0.1, 0.5, 0.7 );
    addArea( wxS( "two" ), LSET::AllCuMask( m_board->GetCopperLayerCount() ), 0.3, 0.3, 0.7, 0.9 );
    addArea( wxS( "three_a" ), LSET( { F_Cu, B_Cu } ), 0.6, 0.1, 0.9, 0.5 );

    setRules( wxS( "(version 1)\n"
                   "(rule one (constraint clearance (min 0.11mm)) (constraint track_width (min 0.1mm) (opt 0.12mm) (max 1mm))"
                   " (condition \"A.intersectsArea('one')\"))\n"
                   "(rule two (constraint clearance (min 0.12mm)) (condition \"A.enclosedByArea('two') && B.enclosedByArea('two')\"))\n"
                   "(rule drills (constraint hole_size (min 0.25mm)) (constraint via_diameter (min 0.45mm)) (constraint hole_to_hole (min 0.33mm))"
                   " (condition \"A.intersectsArea('two')\"))\n"
                   "(rule courtyards (constraint hole_clearance (min 0.44mm)) (condition \"A.intersectsCourtyard('U*')\"))\n"
                   "(rule back (layer B.Cu) (constraint clearance (min 0.31mm))"
                   " (condition \"A.intersectsArea('two') && !B.intersectsArea('two')\"))\n"
                   "(rule in_a_part (constraint clearance (min 0.5mm)) (condition \"A.intersectsCourtyard('B')\"))\n" )
              + wxString::Format( wxS( "(rule net_in_three (constraint clearance (min 0.77mm))"
                                       " (condition \"A.intersectsArea('three_*') && A.NetName == '%s'\"))\n" ), net )
              + wxS( "(rule parts_beside_three (constraint clearance (min 0.66mm))"
                     " (condition \"A.intersectsArea('three_a') && B.Type == 'Pad' && B.Reference == 'U*'\"))\n" ) );

    ask();
    BOOST_CHECK( m_unresolved == std::set<std::string>( { "in_a_part" } ) );
    BOOST_CHECK_GT( m_rules.regions_size(), 4 );
    comparePairs( 60000 );
    compareSizes();
}


// The front courtyard is that of the side the footprint is on
BOOST_AUTO_TEST_CASE( FlippedFootprint )
{
    load( wxS( "video/video" ) );
    FOOTPRINT* flipped = nullptr;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        if( !footprint->IsFlipped() && footprint->GetCourtyard( F_CrtYd ).OutlineCount() && footprint->Pads().size() > 100 )
            flipped = footprint;
    }

    BOOST_REQUIRE( flipped );
    flipped->Flip( flipped->GetPosition(), FLIP_DIRECTION::LEFT_RIGHT );

    setRules( wxString::Format( wxS( "(version 1)\n(rule front (constraint clearance (min 0.55mm))"
                                     " (condition \"A.intersectsFrontCourtyard('%s')\"))\n" ),
                                flipped->GetReference() ) );
    ask();
    BOOST_CHECK_EQUAL( m_rules.regions_size(), 1 );
    comparePairs( 20000 );
}


// Without any demand on place, areas are not worth a region
BOOST_AUTO_TEST_CASE( NoRegions )
{
    load( wxS( "pic_programmer/pic_programmer" ) );
    setRules( wxS( "(version 1)\n(rule same (constraint clearance (min 0.4mm))"
                   " (condition \"A.intersectsCourtyard('*') || !A.intersectsCourtyard('*')\"))\n" ) );
    ask();
    BOOST_CHECK( m_unresolved.empty() );
    BOOST_CHECK_EQUAL( m_rules.regions_size(), 0 );
}


// A rule that may or may not hold must not lower what the table says
BOOST_AUTO_TEST_CASE( RulesThatRelax )
{
    load( wxS( "video/video" ) );

    auto told =
            [&]()
            {
                ask();
                std::string text;

                for( const RoutingClearance& row : m_rules.clearances() )
                    text += row.SerializeAsString();

                for( const RoutingNetGroup& group : m_rules.groups() )
                    text += group.SerializeAsString();

                return text;
            };

    const wxString plain = wxS( "(version 1)\n(rule all (constraint clearance (min 0.2mm)) (constraint track_width (min 0.3mm)))\n" );

    setRules( plain );
    const std::string strict = told();

    setRules( plain
              + wxS( "(rule narrow (constraint clearance (min 0.1mm)) (constraint track_width (min 0.1mm))"
                     " (condition \"A.Width < 0.6mm\"))\n"
                     "(rule left (constraint clearance (min 0.12mm)) (condition \"A.Start_X < 0mm\"))\n"
                     "(rule off (severity ignore) (constraint clearance (min 0mm)) (condition \"A.Width < 0.3mm\"))\n" ) );
    BOOST_CHECK( told() == strict );
    BOOST_CHECK( m_unresolved == std::set<std::string>( { "narrow", "left", "off" } ) );
    comparePairs( 5000 );

    for( const UnresolvedRule& rule : m_rules.unresolved() )
        BOOST_CHECK_EQUAL( rule.value().has_min(), rule.rule() != "off" );
}


// New vias go through; those on the board may not
BOOST_AUTO_TEST_CASE( KindsOfVias )
{
    load( wxS( "video/video" ) );

    const wxString rules = wxS( "(version 1)\n(rule micro (constraint clearance (min 0.5mm)) (condition \"A.Via_Type == 'Micro'\"))\n"
                                "(rule blind (constraint hole_to_hole (min 0.9mm)) (condition \"A.isBlindVia()\"))\n"
                                "(rule through (constraint hole_size (min 0.22mm)) (condition \"A.Via_Type == 'Through'\"))\n" );

    setRules( rules );
    ask();
    BOOST_CHECK( m_unresolved.empty() );

    std::vector<PCB_VIA*> vias;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
            vias.push_back( static_cast<PCB_VIA*>( track ) );
    }

    for( size_t ii = 0; ii < vias.size() / 2; ++ii )
        vias[ii]->SetViaType( ii % 2 ? VIATYPE::MICROVIA : VIATYPE::BLIND );

    setRules( rules );
    ask();
    BOOST_CHECK( m_unresolved == std::set<std::string>( { "micro", "blind" } ) );
    comparePairs( 20000 );
    compareSizes();
}


// What the setters of the API change is told at once, not only after a DRC
BOOST_AUTO_TEST_CASE( ChangedSettings )
{
    load( wxS( "pic_programmer/pic_programmer" ) );
    ask();

    const wxString    name = someNets( 1 ).front();
    NETINFO_ITEM*     net = m_board->FindNet( name );
    const int         clearance = pcbIUScale.mmToIU( 0.777 );
    const int         holeSize = pcbIUScale.mmToIU( 0.555 );

    std::shared_ptr<NET_SETTINGS>& settings = m_board->GetDesignSettings().m_NetSettings;
    std::shared_ptr<NETCLASS>      wide = std::make_shared<NETCLASS>( wxS( "Wide" ), false );
    wide->SetClearance( clearance );
    settings->SetNetclass( wxS( "Wide" ), wide );
    settings->SetNetclassPatternAssignment( name, wxS( "Wide" ) );
    static_cast<API_HANDLER&>( *m_handler ).onNetSettingsChanged();

    PCB_TRACK track( m_board );
    track.SetNet( net );
    track.SetLayer( F_Cu );

    auto toTracks =
            [&]()
            {
                PCB_TRACK other( m_board );
                other.SetLayer( F_Cu );
                const RoutingClearance* row = find( &track, -1, &other, -1, F_Cu, RNR_OTHER );
                BOOST_REQUIRE( row );
                return (int) kiapi::common::UnpackDistance( row->copper() );
            };

    ask();
    BOOST_CHECK_EQUAL( toTracks(), clearance );

    GetBoardDesignRules get;
    get.mutable_board()->set_type( kiapi::common::types::DocumentType::DOCTYPE_PCB );
    get.mutable_board()->set_board_filename( wxFileName( m_board->GetFileName() ).GetFullName().ToStdString() );

    auto send =
            [&]( const google::protobuf::Message& aCommand )
            {
                kiapi::common::ApiRequest request;
                request.mutable_header()->set_client_name( "kicad.qa" );
                BOOST_REQUIRE( request.mutable_message()->PackFrom( aCommand ) );

                API_RESULT result = m_handler->Handle( request );
                BOOST_REQUIRE_MESSAGE( result.has_value(), result.error().error_message() );

                BoardDesignRulesResponse response;
                BOOST_REQUIRE( result->message().UnpackTo( &response ) );
                return response.rules();
            };

    SetBoardDesignRules set;
    *set.mutable_board() = get.board();
    *set.mutable_rules() = send( get );
    set.mutable_rules()->mutable_constraints()->mutable_min_through_drill()->set_value_nm( holeSize );
    send( set );

    ask();
    BOOST_CHECK_EQUAL( m_rules.groups( 0 ).sizes( 0 ).via_drill().min(), holeSize );
}


// Nothing but the DRC and the zone filler used to look for them
BOOST_AUTO_TEST_CASE( NetTies )
{
    load( wxS( "pic_programmer/pic_programmer" ) );

    std::vector<wxString> nets = someNets( 2 );
    FOOTPRINT*            footprint = new FOOTPRINT( m_board );
    PCB_SHAPE*            joint = new PCB_SHAPE( footprint, SHAPE_T::RECTANGLE );

    for( int ii : { 0, 1 } )
    {
        PAD* pad = new PAD( footprint );
        pad->SetAttribute( PAD_ATTRIB::SMD );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        pad->SetNumber( wxString::Format( wxS( "%d" ), ii + 1 ) );
        pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
        pad->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 3 * ii ), 0 ) );
        pad->SetNet( m_board->FindNet( nets[ii] ) );
        footprint->Add( pad );
    }

    joint->SetLayer( F_Cu );
    joint->SetFilled( true );
    joint->SetStart( VECTOR2I( 0, 0 ) );
    joint->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 3 ), pcbIUScale.mmToIU( 0.3 ) ) );
    footprint->Add( joint );
    footprint->AddNetTiePadGroup( wxS( "1, 2" ) );
    m_board->Add( footprint );

    ask();

    auto group = m_itemGroupOf.find( joint->m_Uuid.AsStdString() );
    BOOST_REQUIRE( group != m_itemGroupOf.end() );
    BOOST_CHECK_EQUAL( m_rules.items( group->second ).tied_nets_size(), 2 );
}


// The time must not run away with the number of rules: these took more than a minute once
BOOST_AUTO_TEST_CASE( ManyRules )
{
    load( wxS( "video/video" ) );

    const std::vector<wxString> nets = someNets( 150 );
    wxString                    rules = wxS( "(version 1)\n" );

    for( size_t ii = 0; ii < nets.size(); ++ii )
    {
        rules += wxString::Format( wxS( "(rule r%d (constraint clearance (min %fmm)) (condition \"A.NetName == '%s'%s\"))\n" ),
                                   (int) ii, 0.15 + 0.01 * ( ii % 20 ), nets[ii],
                                   ii % 10 == 0  ? wxString::Format( wxS( " && B.NetName == '%s'" ), nets[ii * 7 % nets.size()] )
                                   : ii % 10 == 1 ? wxString( wxS( " && B.Type == 'Pad'" ) )
                                                 : wxString() );
    }

    setRules( rules );
    ask();
    BOOST_CHECK_LT( m_seconds, 10 );
    comparePairs( 60000 );
}


BOOST_AUTO_TEST_CASE( RulesInError )
{
    load( wxS( "pic_programmer/pic_programmer" ) );

    BOOST_CHECK_THROW( setRules( wxS( "(version 1)\n(rule broken (constraint clearance (min 1mm)) (condition \"A.Nonsense == 1\"))\n" ) ),
                       IO_ERROR );

    GetRoutingRules command;
    command.mutable_board()->set_type( kiapi::common::types::DocumentType::DOCTYPE_PCB );
    command.mutable_board()->set_board_filename( wxFileName( m_board->GetFileName() ).GetFullName().ToStdString() );

    kiapi::common::ApiRequest request;
    request.mutable_header()->set_client_name( "kicad.qa" );
    BOOST_REQUIRE( request.mutable_message()->PackFrom( command ) );

    API_RESULT result = m_handler->Handle( request );

    BOOST_REQUIRE( !result.has_value() );
    BOOST_CHECK_EQUAL( result.error().status(), kiapi::common::ApiStatusCode::AS_BAD_REQUEST );
}


BOOST_AUTO_TEST_SUITE_END()
