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

#include <fstream>
#include <memory>
#include <regex>

#include <boost/test/unit_test.hpp>

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <advanced_config.h>
#include <board.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_data.h>
#include <drc/drc_engine.h>
#include <footprint.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_group.h>
#include <pcb_shape.h>
#include <pcb_text.h>
#include <pcb_textbox.h>
#include <pcb_track.h>
#include <project/net_settings.h>
#include <settings/settings_manager.h>
#include <wx/filename.h>
#include <zone.h>

#include <api/api_handler_pcb.h>
#include <api/headless_pcb_context.h>
#include <api/plane_check.h>
#include <api/board/board_routing.pb.h>
#include <api/board/board_types.pb.h>
#include <api/common/commands/editor_commands.pb.h>
#include <api/common/envelope.pb.h>
#include <router/pns_router.h>

using namespace kiapi::board::commands;


namespace
{

VECTOR2I mm( double aX, double aY )
{
    return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
}


/// 20 x 20 mm, two layers, a pad of net A at (5, 10) and one at (15, 10), both on the front
struct ROUTING_FIXTURE
{
    ROUTING_FIXTURE() :
            ROUTING_FIXTURE( mm( 20, 20 ), false )
    {
    }

    ROUTING_FIXTURE( const VECTOR2I& aSize, bool aBare )
    {
        m_settingsManager.LoadProject( "" );

        auto board = std::make_unique<BOARD>();
        m_board = board.get();
        m_board->SetProject( &m_settingsManager.Prj() );
        m_board->SetFileName( wxS( "routing.kicad_pcb" ) );

        auto* outline = new PCB_SHAPE( m_board, SHAPE_T::RECTANGLE );
        outline->SetLayer( Edge_Cuts );
        outline->SetStart( mm( 0, 0 ) );
        outline->SetEnd( aSize );
        m_board->Add( outline );

        if( !aBare )
        {
            m_netA = addNet( wxS( "A" ), 1 );
            m_netB = addNet( wxS( "B" ), 2 );
            m_padA1 = addPad( m_netA, mm( 5, 10 ) );
            m_padA2 = addPad( m_netA, mm( 15, 10 ) );
        }

        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board, &bds );
        bds.m_DRCEngine->InitEngine( wxFileName() );

        m_context = std::make_shared<HEADLESS_PCB_CONTEXT>( std::move( board ), &m_settingsManager.Prj(), nullptr );
        m_handler = std::make_unique<API_HANDLER_PCB>( m_context );
    }

    NETINFO_ITEM* addNet( const wxString& aName, int aCode )
    {
        NETINFO_ITEM* net = new NETINFO_ITEM( m_board, aName, aCode );
        m_board->Add( net );
        return net;
    }

    PAD* addPad( NETINFO_ITEM* aNet, const VECTOR2I& aPos )
    {
        FOOTPRINT* footprint = new FOOTPRINT( m_board );
        footprint->SetPosition( aPos );

        PAD* pad = new PAD( footprint );
        pad->SetAttribute( PAD_ATTRIB::SMD );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        pad->SetSize( PADSTACK::ALL_LAYERS, mm( 1, 1 ) );
        pad->SetPosition( aPos );
        pad->SetNet( aNet );
        footprint->Add( pad );
        m_board->Add( footprint );
        return pad;
    }

    PCB_TRACK* addTrack( const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        PCB_TRACK* track = new PCB_TRACK( m_board );
        track->SetStart( aStart );
        track->SetEnd( aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetLayer( F_Cu );
        track->SetNet( m_netB );
        m_board->Add( track );
        return track;
    }

    /// Joins the pads of net A, but passes the one: their edges overlap by 0.05 mm
    void addGrazingTrack()
    {
        addTrack( mm( 5.55, 8 ), mm( 5.55, 12 ) )->SetNet( m_netA );
        addTrack( mm( 5.55, 12 ), mm( 15, 12 ) )->SetNet( m_netA );
        addTrack( mm( 15, 12 ), mm( 15, 10 ) )->SetNet( m_netA );
        m_board->BuildConnectivity();
        BOOST_REQUIRE( ratsnest().empty() );
    }

    kiapi::common::types::DocumentSpecifier document() const
    {
        kiapi::common::types::DocumentSpecifier spec;
        spec.set_type( kiapi::common::types::DocumentType::DOCTYPE_PCB );
        spec.set_board_filename( "routing.kicad_pcb" );
        return spec;
    }

    ZONE* addZone( NETINFO_ITEM* aNet, const VECTOR2I& aFrom, const VECTOR2I& aTo, const LSET& aLayers )
    {
        ZONE* zone = new ZONE( m_board );
        zone->SetLayerSet( aLayers );
        zone->SetIsRuleArea( !aNet );
        zone->SetDoNotAllowTracks( false );     // a rule area is but a place the rules refer to
        zone->SetDoNotAllowVias( false );
        zone->SetDoNotAllowPads( false );
        zone->SetDoNotAllowFootprints( false );
        zone->SetDoNotAllowZoneFills( false );

        if( aNet )
            zone->SetNet( aNet );

        for( const VECTOR2I& corner : { aFrom, VECTOR2I( aTo.x, aFrom.y ), aTo, VECTOR2I( aFrom.x, aTo.y ) } )
            zone->AppendCorner( corner, -1 );

        m_board->Add( zone );
        return zone;
    }

    /// A zone of net C from x = 1 to 13 at y = 13 that comes first, but a pad of net A at (5, 13) keeps it to its left
    PAD* addStoppedZone()
    {
        NETINFO_ITEM* net = addNet( wxS( "C" ), 3 );
        PAD*          stopper = addPad( m_netA, mm( 5, 13 ) );
        ZONE*         zone = addZone( net, mm( 1, 12.3 ), mm( 13, 13.7 ), LSET( { F_Cu } ) );

        stopper->SetSize( PADSTACK::ALL_LAYERS, mm( 1, 2 ) );
        addPad( net, mm( 2, 13 ) );
        zone->SetAssignedPriority( 1 );
        zone->SetPadConnection( ZONE_CONNECTION::FULL );
        KI_TEST::FillZones( m_board );
        BOOST_REQUIRE_EQUAL( ratsnest().size(), 2 );    // both of net A
        return stopper;
    }

    void setRules( const std::string& aRules )
    {
        wxFileName file( wxFileName::CreateTempFileName( wxS( "routing" ) ) );
        std::ofstream( file.GetFullPath().fn_str() ) << "(version 1)\n" << aRules;
        m_board->GetDesignSettings().m_DRCEngine->InitEngine( file );
        wxRemoveFile( file.GetFullPath() );
    }

    template <typename REQUEST>
    API_RESULT handle( const REQUEST& aCommand, const std::string& aClient = "kicad.qa" )
    {
        kiapi::common::ApiRequest request;
        request.mutable_header()->set_client_name( aClient );
        BOOST_REQUIRE( request.mutable_message()->PackFrom( aCommand ) );
        return m_handler->Handle( request );
    }

    template <typename RESPONSE, typename REQUEST>
    RESPONSE send( const REQUEST& aCommand, const std::string& aClient = "kicad.qa" )
    {
        API_RESULT result = handle( aCommand, aClient );

        BOOST_REQUIRE_MESSAGE( result.has_value(), result.error().error_message() );

        RESPONSE response;
        BOOST_REQUIRE( result->message().UnpackTo( &response ) );
        return response;
    }

    RouteConnection routeAcross() const
    {
        RouteConnection command;
        *command.mutable_header()->mutable_document() = document();
        command.mutable_start()->mutable_item()->set_value( m_padA1->m_Uuid.AsStdString() );
        command.mutable_end()->mutable_item()->set_value( m_padA2->m_Uuid.AsStdString() );
        return command;
    }

    void setPosition( kiapi::common::types::Vector2* aOutput, const VECTOR2I& aPos ) const
    {
        aOutput->set_x_nm( aPos.x );
        aOutput->set_y_nm( aPos.y );
    }

    std::vector<RatsnestEdge> ratsnest()
    {
        GetRatsnest command;
        *command.mutable_board() = document();
        RatsnestResponse response = send<RatsnestResponse>( command );
        return { response.edges().begin(), response.edges().end() };
    }

    SETTINGS_MANAGER                      m_settingsManager;
    BOARD*                                m_board;
    NETINFO_ITEM*                         m_netA = nullptr;
    NETINFO_ITEM*                         m_netB = nullptr;
    PAD*                                  m_padA1 = nullptr;
    PAD*                                  m_padA2 = nullptr;
    std::shared_ptr<HEADLESS_PCB_CONTEXT> m_context;
    std::unique_ptr<API_HANDLER_PCB>      m_handler;
};


/// Lets filling zones take as long as on a large board
struct SLOW_FILLS
{
    SLOW_FILLS( int aMilliseconds ) { PLANE_CHECK::s_leastPerFill = std::chrono::milliseconds( aMilliseconds ); }
    ~SLOW_FILLS() { PLANE_CHECK::s_leastPerFill = std::chrono::milliseconds( 0 ); }
};


/// Boards with a plane of net GND all over that something else may cut
template <int WIDTH, int HEIGHT>
struct PLANE_FIXTURE : ROUTING_FIXTURE
{
    PLANE_FIXTURE() :
            ROUTING_FIXTURE( mm( WIDTH, HEIGHT ), true )
    {
    }

    PAD* addRound( NETINFO_ITEM* aNet, const VECTOR2I& aPos )
    {
        PAD* pad = addPad( aNet, aPos );
        pad->SetAttribute( PAD_ATTRIB::PTH );
        pad->SetLayerSet( PAD::PTHMask() );
        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
        pad->SetSize( PADSTACK::ALL_LAYERS, mm( 1.2, 1.2 ) );
        pad->SetDrillSize( mm( 0.6, 0.6 ) );
        return pad;
    }

    ZONE* addPlane( NETINFO_ITEM* aNet, double aLeft, double aRight, PCB_LAYER_ID aLayer, int aPriority )
    {
        ZONE* zone = addZone( aNet, mm( aLeft, 0.4 ), mm( aRight, HEIGHT - 0.4 ), LSET( { aLayer } ) );
        zone->SetLocalClearance( pcbIUScale.mmToIU( 0.2 ) );
        zone->SetMinThickness( pcbIUScale.mmToIU( 0.2 ) );
        zone->SetThermalReliefGap( pcbIUScale.mmToIU( 0.3 ) );
        zone->SetThermalReliefSpokeWidth( pcbIUScale.mmToIU( 0.3 ) );
        zone->SetAssignedPriority( aPriority );
        return zone;
    }

    void addWide( NETINFO_ITEM* aNet, const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        PCB_TRACK* track = addTrack( aStart, aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.8 ) );
        track->SetLayer( B_Cu );
        track->SetNet( aNet );
    }

    int openAfterFill( const std::string& aNet )
    {
        // It has the pads as they were added to the board
        m_board->BuildConnectivity();
        KI_TEST::FillZones( m_board );
        return std::ranges::count_if( ratsnest(),
                                      [&]( const RatsnestEdge& aEdge ) { return aEdge.net().name() == aNet; } );
    }

    RouteConnection route( const PAD* aFrom, const PAD* aTo ) const
    {
        RouteConnection command;
        *command.mutable_header()->mutable_document() = document();
        command.mutable_start()->mutable_item()->set_value( aFrom->m_Uuid.AsStdString() );
        command.mutable_end()->mutable_item()->set_value( aTo->m_Uuid.AsStdString() );
        command.set_no_vias( true );
        return command;
    }

    /// aRequest is not to take GND apart, more than it is
    template <typename REQUEST>
    API_RESULT check( const REQUEST& aRequest, int aOpen = 0 )
    {
        BOOST_REQUIRE_EQUAL( openAfterFill( "GND" ), aOpen );

        API_RESULT result = handle( aRequest );

        BOOST_REQUIRE( result.has_value() );
        BOOST_TEST_MESSAGE( result->message().ShortDebugString() );
        BOOST_CHECK_EQUAL( openAfterFill( "GND" ), aOpen );
        return result;
    }

    /**
     * On the back a zone of aNet from (8, 0.4) to (17, 6), and on to the bottom at x = 13 to 17.  That part would cut
     * GND in two, but a ground track at x = 12.5 separates it from the rest, so that the filler drops it.
     */
    void addDormantZone( NETINFO_ITEM* aNet, NETINFO_ITEM* aGround, const std::vector<VECTOR2I>& aMore = {} )
    {
        addRound( aGround, mm( 4, 10 ) );
        addRound( aGround, mm( 26, 10 ) );
        addWall( aGround, mm( 12.5, 0.8 ), mm( 12.5, 6.6 ), B_Cu );
        addPlane( aGround, 0.4, 29.6, B_Cu, 0 );

        ZONE* zone = addPlane( aNet, 8, 17, B_Cu, 1 );
        zone->Outline()->RemoveAllContours();
        zone->SetMinThickness( pcbIUScale.mmToIU( 0.3 ) );
        zone->SetPadConnection( ZONE_CONNECTION::FULL );

        std::vector<VECTOR2I> corners = { mm( 8, 0.4 ),   mm( 17, 0.4 ), mm( 17, 19.6 ),
                                          mm( 13, 19.6 ), mm( 13, 6 ),   mm( 8, 6 ) };
        corners.insert( corners.end(), aMore.begin(), aMore.end() );

        for( const VECTOR2I& corner : corners )
            zone->AppendCorner( corner, -1 );
    }

    void addWall( NETINFO_ITEM* aNet, const VECTOR2I& aStart, const VECTOR2I& aEnd, PCB_LAYER_ID aLayer )
    {
        PCB_TRACK* track = addTrack( aStart, aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.3 ) );
        track->SetLayer( aLayer );
        track->SetNet( aNet );
        track->SetLocked( true );
    }
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( ApiRouting, ROUTING_FIXTURE )


BOOST_AUTO_TEST_CASE( RoutesTheOnlyRatsnestEdge )
{
    m_board->BuildConnectivity();

    std::vector<RatsnestEdge> edges = ratsnest();

    BOOST_REQUIRE_EQUAL( edges.size(), 1 );
    BOOST_CHECK_EQUAL( edges[0].net().name(), "A" );
    BOOST_CHECK_EQUAL( edges[0].length().value_nm(), pcbIUScale.mmToIU( 10 ) );
    BOOST_REQUIRE_EQUAL( edges[0].start().layers_size(), 1 );
    BOOST_CHECK_EQUAL( edges[0].start().layers( 0 ), kiapi::board::types::BL_F_Cu );

    RouteConnection command;
    *command.mutable_header()->mutable_document() = document();
    *command.mutable_start()->mutable_item() = edges[0].start().item();

    // No end: whatever is left of the net
    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK_EQUAL( response.length().value_nm(), pcbIUScale.mmToIU( 10 ) );
    BOOST_CHECK_EQUAL( response.via_count(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), response.created_items_size() );
    BOOST_CHECK( ratsnest().empty() );
    BOOST_CHECK( m_context->IsContentModified() );

    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_ALREADY_CONNECTED );
    BOOST_CHECK( PNS::ROUTER::GetInstance() == nullptr );
}


BOOST_AUTO_TEST_CASE( GoesUnderAWallWithVias )
{
    PCB_TRACK* wall = addTrack( mm( 10, 0.6 ), mm( 10, 19.4 ) );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_no_vias( true );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_NO_PATH );
    BOOST_REQUIRE_EQUAL( response.obstacles_size(), 1 );
    BOOST_CHECK_EQUAL( response.obstacles( 0 ).value(), wall->m_Uuid.AsStdString() );
    BOOST_CHECK_GT( response.remaining().value_nm(), pcbIUScale.mmToIU( 4 ) );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 1 );
    BOOST_CHECK( !m_context->IsContentModified() );

    command.set_no_vias( false );
    response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK_EQUAL( response.via_count(), 2 );
    BOOST_CHECK( ratsnest().empty() );
}


BOOST_AUTO_TEST_CASE( WalksAroundOrShoves )
{
    // Both ends are loose, so nothing holds it
    PCB_TRACK* other = addTrack( mm( 8, 10.1 ), mm( 12, 10.1 ) );
    const KIID id = other->m_Uuid;
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_mode( RM_WALK_AROUND );
    command.set_no_vias( true );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK_EQUAL( response.shoved_items_size(), 0 );
    BOOST_CHECK( m_board->ResolveItem( id, true ) );
    BOOST_CHECK_GT( response.length().value_nm(), pcbIUScale.mmToIU( 10 ) );

    for( const google::protobuf::Any& item : response.created_items() )
    {
        kiapi::board::types::Track track;
        BOOST_REQUIRE( item.UnpackTo( &track ) );
        m_board->Delete( m_board->ResolveItem( KIID( track.id().value() ), true ) );
    }

    m_board->BuildConnectivity();
    command.set_mode( RM_SHOVE );

    // A narrow way in the middle makes it push
    setPosition( command.add_waypoints()->mutable_position(), mm( 10, 10 ) );
    response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK_GT( response.shoved_items_size(), 0 );
    BOOST_CHECK( ratsnest().empty() );
}


BOOST_AUTO_TEST_CASE( SaysThatATimeLimitWasReached )
{
    addTrack( mm( 8, 10.1 ), mm( 12, 10.1 ) );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_mode( RM_WALK_AROUND );
    command.set_no_vias( true );

    BOOST_CHECK( send<RouteConnectionResponse>( command ).message().find( "time limit" ) == std::string::npos );

    // Take it up again, and then the limit is over before the first step
    while( !m_board->Tracks().empty() )
        m_board->Delete( m_board->Tracks().front() );

    addTrack( mm( 8, 10.1 ), mm( 12, 10.1 ) );
    m_board->BuildConnectivity();

    int&      limit = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() ).m_PNSProcessClusterTimeout;
    const int before = std::exchange( limit, -1 );
    const RouteConnectionResponse response = send<RouteConnectionResponse>( command );
    limit = before;

    BOOST_CHECK_MESSAGE( response.message().find( "time limit" ) != std::string::npos, response.message() );
}


BOOST_AUTO_TEST_CASE( RipsUpWhatLeavesNoRoom )
{
    // From edge to edge
    addPad( m_netB, mm( 10, 1 ) );
    addPad( m_netB, mm( 10, 19 ) );
    PCB_TRACK* wall = addTrack( mm( 10, 1 ), mm( 10, 19 ) );
    const KIID id = wall->m_Uuid;

    wall->SetLocked( true );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    command.set_rip_up( true );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_NO_PATH );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 1 );
    BOOST_CHECK( !m_context->IsContentModified() );

    wall->SetLocked( false );
    command.set_max_seconds( 1e-6 );
    response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_NO_PATH );
    BOOST_CHECK( response.message().find( "seconds" ) != std::string::npos );
    BOOST_CHECK( m_board->ResolveItem( id, true ) );
    BOOST_CHECK( !m_context->IsContentModified() );

    command.set_max_seconds( -1 );
    BOOST_CHECK( !handle( command ).has_value() );

    command.clear_max_seconds();
    response = send<RouteConnectionResponse>( command );

    BOOST_REQUIRE_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK_EQUAL( response.length().value_nm(), pcbIUScale.mmToIU( 10 ) );
    BOOST_REQUIRE_EQUAL( response.ripped_up_size(), 1 );
    BOOST_CHECK_EQUAL( response.ripped_up( 0 ).net().name(), "B" );
    BOOST_REQUIRE_EQUAL( response.ripped_up( 0 ).items_size(), 1 );
    BOOST_CHECK_EQUAL( response.ripped_up( 0 ).items( 0 ).value(), id.AsStdString() );
    BOOST_CHECK_GT( response.shoved_items_size(), 2 );
    BOOST_CHECK( !m_board->ResolveItem( id, true ) );
    BOOST_CHECK( ratsnest().empty() );
}


/// Laid anew they would be of one width
BOOST_AUTO_TEST_CASE( RipsUpNothingOfSeveralWidths )
{
    addPad( m_netB, mm( 10, 1 ) );
    addPad( m_netB, mm( 10, 19 ) );
    addTrack( mm( 10, 1 ), mm( 10, 7 ) );
    PCB_TRACK* middle = addTrack( mm( 10, 7 ), mm( 10, 13 ) );
    addTrack( mm( 10, 13 ), mm( 10, 19 ) );
    middle->SetWidth( pcbIUScale.mmToIU( 1 ) );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    command.set_rip_up( true );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_NO_PATH );
    BOOST_CHECK_EQUAL( response.ripped_up_size(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 3 );
}


/// Laid anew they would be straight
BOOST_AUTO_TEST_CASE( RipsUpNothingWithArcs )
{
    addPad( m_netB, mm( 10, 1 ) );
    addPad( m_netB, mm( 10, 19 ) );
    addTrack( mm( 10, 1 ), mm( 10, 7 ) );
    addTrack( mm( 10, 13 ), mm( 10, 19 ) );

    PCB_ARC* arc = new PCB_ARC( m_board );
    arc->SetStart( mm( 10, 7 ) );
    arc->SetMid( mm( 13, 10 ) );
    arc->SetEnd( mm( 10, 13 ) );
    arc->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
    arc->SetLayer( F_Cu );
    arc->SetNet( m_netB );
    m_board->Add( arc );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    command.set_rip_up( true );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_NO_PATH );
    BOOST_CHECK_EQUAL( response.ripped_up_size(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 3 );
}


BOOST_AUTO_TEST_CASE( LeavesTheRestOfABlindViaWhole )
{
    // A detour over the back
    for( const VECTOR2I& pos : { mm( 5, 14 ), mm( 15, 14 ) } )
    {
        PCB_VIA* via = new PCB_VIA( m_board );
        via->SetPosition( pos );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
        via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
        via->SetViaType( VIATYPE::BLIND );
        via->SetLayerPair( F_Cu, B_Cu );
        via->SetNet( m_netA );
        m_board->Add( via );
    }

    addTrack( mm( 5, 10 ), mm( 5, 14 ) )->SetNet( m_netA );
    addTrack( mm( 15, 10 ), mm( 15, 14 ) )->SetNet( m_netA );
    PCB_TRACK* back = addTrack( mm( 5, 14 ), mm( 15, 14 ) );
    back->SetLayer( B_Cu );
    back->SetNet( m_netA );
    m_board->BuildConnectivity();
    BOOST_REQUIRE( ratsnest().empty() );

    ShortenTracks command;
    *command.mutable_board() = document();
    BOOST_CHECK_EQUAL( send<ShortenTracksResponse>( command ).length().value_nm(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 5 );
}


BOOST_AUTO_TEST_CASE( LeavesTheRestOfAGroupWhole )
{
    addPad( m_netB, mm( 10, 1 ) );
    addPad( m_netB, mm( 10, 19 ) );
    PCB_TRACK* grouped = addTrack( mm( 10, 1 ), mm( 10, 9.5 ) );
    addTrack( mm( 10, 9.5 ), mm( 10, 19 ) );

    PCB_GROUP* group = new PCB_GROUP( m_board );
    group->AddItem( grouped );
    m_board->Add( group );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    command.set_rip_up( true );
    command.set_mode( RM_WALK_AROUND );

    // The place for the via that the other half needs now is on the grouped one, which would be cut up there
    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_NO_PATH );
    BOOST_CHECK_EQUAL( group->GetItems().size(), 1 );
    BOOST_REQUIRE( alg::contains( m_board->Tracks(), grouped ) );
    BOOST_CHECK_EQUAL( grouped->GetLength(), pcbIUScale.mmToIU( 8.5 ) );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 2 );
}


BOOST_AUTO_TEST_CASE( ShortensNoLongerThanAllowed )
{
    for( const auto& [from, to] : { std::make_pair( mm( 5, 10 ), mm( 5, 5 ) ), std::make_pair( mm( 5, 5 ), mm( 15, 5 ) ),
                                    std::make_pair( mm( 15, 5 ), mm( 15, 10 ) ) } )
    {
        addTrack( from, to )->SetNet( m_netA );
    }

    m_board->BuildConnectivity();

    ShortenTracks command;
    *command.mutable_board() = document();
    command.set_max_seconds( -1 );
    BOOST_CHECK( !handle( command ).has_value() );

    command.set_max_seconds( 1e-6 );
    ShortenTracksResponse response = send<ShortenTracksResponse>( command );

    BOOST_CHECK_EQUAL( response.length().value_nm(), 0 );
    BOOST_CHECK_EQUAL( response.items_size(), 0 );
    BOOST_CHECK_MESSAGE( response.message().find( "0 of 2 nets" ) != std::string::npos, response.message() );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 3 );

    command.clear_max_seconds();
    response = send<ShortenTracksResponse>( command );

    BOOST_CHECK_EQUAL( response.length().value_nm(), -pcbIUScale.mmToIU( 10 ) );
    BOOST_CHECK_MESSAGE( response.message().empty(), response.message() );
}


BOOST_AUTO_TEST_CASE( ShortensDetours )
{
    std::vector<PCB_TRACK*> detour = { addTrack( mm( 5, 10 ), mm( 5, 5 ) ), addTrack( mm( 5, 5 ), mm( 15, 5 ) ),
                                       addTrack( mm( 15, 5 ), mm( 15, 10 ) ) };

    for( PCB_TRACK* track : detour )
        track->SetNet( m_netA );

    detour[1]->SetLocked( true );
    m_board->BuildConnectivity();

    ShortenTracks command;
    *command.mutable_board() = document();

    ShortenTracksResponse response = send<ShortenTracksResponse>( command );

    BOOST_CHECK_EQUAL( response.length().value_nm(), 0 );
    BOOST_CHECK_EQUAL( response.items_size(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 3 );

    detour[1]->SetLocked( false );
    response = send<ShortenTracksResponse>( command );

    BOOST_CHECK_EQUAL( response.length().value_nm(), -pcbIUScale.mmToIU( 10 ) );
    BOOST_CHECK_EQUAL( response.via_count(), 0 );
    BOOST_CHECK_EQUAL( response.removed_items_size(), 3 );
    BOOST_CHECK( ratsnest().empty() );
}


/// A via in the middle of a track has no joint with it in the router's world
BOOST_AUTO_TEST_CASE( KeepsLooseContacts )
{
    addTrack( mm( 8, 10.1 ), mm( 12, 10.1 ) );

    PCB_VIA* via = new PCB_VIA( m_board );
    via->SetPosition( mm( 11, 10.1 ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
    via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
    via->SetNet( m_netB );
    m_board->Add( via );
    m_board->BuildConnectivity();
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    RouteConnection command = routeAcross();
    command.set_no_vias( true );

    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_OK );
    BOOST_CHECK( ratsnest().empty() );

    for( PCB_TRACK* track : m_board->Tracks() )
        BOOST_CHECK( !track->IsLocked() );

    // The new track on the other side lands on the first one, and is joined to it
    auto* other = new PCB_TRACK( m_board );
    other->SetStart( mm( 10, 3 ) );
    other->SetEnd( mm( 12, 3 ) );
    other->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
    other->SetLayer( B_Cu );
    other->SetNet( m_netB );
    m_board->Add( other );
    m_board->BuildConnectivity();
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    command = RouteConnection();
    *command.mutable_header()->mutable_document() = document();
    command.mutable_start()->mutable_item()->set_value( other->m_Uuid.AsStdString() );
    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_OK );
    BOOST_CHECK( ratsnest().empty() );
}


/// Copper that overlaps is connected, wherever the ends and centers are
BOOST_AUTO_TEST_CASE( SeesCopperThatOnlyOverlaps )
{
    addGrazingTrack();
    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( routeAcross() ).status(), RTS_ALREADY_CONNECTED );
}


BOOST_AUTO_TEST_CASE( KeepsCopperThatOnlyOverlaps )
{
    addGrazingTrack();

    DragItems drag;
    *drag.mutable_header()->mutable_document() = document();
    drag.add_items()->set_value( m_padA1->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( drag.mutable_offset(), mm( -1, 0 ) );

    DragItemsResponse dragged = send<DragItemsResponse>( drag );

    BOOST_CHECK( ratsnest().empty() );
    BOOST_CHECK_MESSAGE( dragged.status() != RTS_OK || m_padA1->GetPosition() == mm( 4, 10 ), dragged.message() );

    // What comes from elsewhere must not push it off the pad, either
    PAD* above = addPad( m_netB, mm( 6.2, 6 ) );
    PAD* below = addPad( m_netB, mm( 6.2, 14 ) );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.mutable_start()->mutable_item()->set_value( above->m_Uuid.AsStdString() );
    command.mutable_end()->mutable_item()->set_value( below->m_Uuid.AsStdString() );
    send<RouteConnectionResponse>( command );

    for( const RatsnestEdge& edge : ratsnest() )
        BOOST_CHECK_EQUAL( edge.net().name(), "B" );
}


/// The edge of a round pad is where it is, not where a polygon around it is
BOOST_AUTO_TEST_CASE( SeesNoContactWhereThereIsNone )
{
    m_padA1->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::ROUNDRECT );
    m_padA1->SetRoundRectRadiusRatio( PADSTACK::ALL_LAYERS, 0.5 );

    // 2 um off the arc
    const VECTOR2I off = VECTOR2I( pcbIUScale.mmToIU( 0.6 ) + 2000, 0 );
    const VECTOR2I start = m_padA1->GetPosition() + GetRotated( off, EDA_ANGLE( 22.0, DEGREES_T ) );

    addTrack( start, mm( 15, start.y / 1e6 ) )->SetNet( m_netA );
    addTrack( mm( 15, start.y / 1e6 ), mm( 15, 10 ) )->SetNet( m_netA );
    m_board->BuildConnectivity();
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( routeAcross() ).status(), RTS_OK );
    BOOST_CHECK( ratsnest().empty() );
}


/// Pads that the part itself joins, and zones that overlap
BOOST_AUTO_TEST_CASE( SeesWhatIsJoinedWithoutTracks )
{
    FOOTPRINT* footprint = m_padA1->GetParentFootprint();
    PAD*       twin = static_cast<PAD*>( m_padA1->Duplicate( false ) );

    twin->SetPosition( mm( 15, 10 ) );
    m_board->Remove( m_padA2->GetParentFootprint() );
    footprint->Add( twin );
    m_padA1->SetNumber( wxS( "1" ) );
    twin->SetNumber( wxS( "1" ) );
    footprint->SetDuplicatePadNumbersAreJumpers( true );
    m_board->BuildConnectivity();
    BOOST_REQUIRE( ratsnest().empty() );

    RouteConnection command = routeAcross();
    command.mutable_end()->mutable_item()->set_value( twin->m_Uuid.AsStdString() );
    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_ALREADY_CONNECTED );

    footprint->SetDuplicatePadNumbersAreJumpers( false );
    addZone( m_netA, mm( 2, 7 ), mm( 11, 13 ), LSET( { F_Cu } ) )->SetAssignedPriority( 1 );
    addZone( m_netA, mm( 10, 6 ), mm( 18, 14 ), LSET( { F_Cu } ) );
    KI_TEST::FillZones( m_board );
    BOOST_REQUIRE( ratsnest().empty() );

    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_ALREADY_CONNECTED );
}


BOOST_AUTO_TEST_CASE( BuildsOnAnOpenCommit )
{
    m_board->BuildConnectivity();

    auto begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit() );

    RouteConnection command = routeAcross();
    command.mutable_end()->Clear();
    setPosition( command.mutable_end()->mutable_position(), mm( 10, 5 ) );

    RouteConnectionResponse first = send<RouteConnectionResponse>( command );

    BOOST_REQUIRE_MESSAGE( first.status() == RTS_OK, first.DebugString() );
    BOOST_REQUIRE_GT( first.created_items_size(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );

    // From the loose end, which only the commit knows
    command.clear_start();
    setPosition( command.mutable_start()->mutable_position(), mm( 10, 5 ) );
    command.mutable_end()->Clear();
    command.mutable_end()->mutable_item()->set_value( m_padA2->m_Uuid.AsStdString() );

    BOOST_REQUIRE_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( command ).status(), RTS_ALREADY_CONNECTED );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );

    kiapi::common::commands::EndCommit end;
    *end.mutable_id() = begun.id();
    end.set_action( kiapi::common::commands::CMA_COMMIT );
    send<kiapi::common::commands::EndCommitResponse>( end );

    BOOST_CHECK_GT( m_board->Tracks().size(), 0 );
    BOOST_CHECK( ratsnest().empty() );
}


BOOST_AUTO_TEST_CASE( DragsAFootprintWithItsTracks )
{
    m_board->BuildConnectivity();
    BOOST_REQUIRE_EQUAL( send<RouteConnectionResponse>( routeAcross() ).status(), RTS_OK );

    PAD* other = addPad( m_netB, mm( 15, 5 ) );
    m_board->BuildConnectivity();

    FOOTPRINT* footprint = m_padA2->GetParentFootprint();

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( footprint->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( 0, -5 ) );

    DragItemsResponse response = send<DragItemsResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_COLLISION );
    BOOST_REQUIRE_GT( response.obstacles_size(), 0 );
    BOOST_CHECK_EQUAL( response.obstacles( 0 ).value(), other->m_Uuid.AsStdString() );
    BOOST_CHECK( footprint->GetPosition() == mm( 15, 10 ) );

    setPosition( command.mutable_offset(), mm( 1, 3 ) );
    response = send<DragItemsResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK( footprint->GetPosition() == mm( 16, 13 ) );
    BOOST_CHECK( m_padA2->GetPosition() == mm( 16, 13 ) );
    BOOST_CHECK( ratsnest().empty() );
}


BOOST_AUTO_TEST_CASE( DragKeepsWhatIsConnected )
{
    // On the pad, off its center
    PCB_TRACK* first = addTrack( mm( 14.7, 10.2 ), mm( 10, 10.2 ) );
    first->SetNet( m_netA );
    m_board->BuildConnectivity();
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( m_padA2->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( 1, 3 ) );

    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( ratsnest().size(), 1 );

    // So do two that meet on the pad off its center
    for( PCB_TRACK* track : std::vector<PCB_TRACK*>( m_board->Tracks().begin(), m_board->Tracks().end() ) )
        m_board->Delete( track );

    addTrack( mm( 15.7, 13.2 ), mm( 10, 13.2 ) )->SetNet( m_netA );
    addTrack( mm( 15.7, 13.2 ), mm( 10, 17 ) )->SetNet( m_netA );
    m_board->BuildConnectivity();
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_OK );
    BOOST_CHECK( m_padA2->GetPosition() == mm( 17, 16 ) );
    BOOST_CHECK_EQUAL( ratsnest().size(), 1 );
}


BOOST_AUTO_TEST_CASE( KeepsAPlaneTogether )
{
    // Two pads joined by nothing but a strip of fill right in the way
    addPad( m_netB, mm( 10, 3 ) );
    addPad( m_netB, mm( 10, 17 ) );
    addZone( m_netB, mm( 8, 1 ), mm( 12, 19 ), LSET( { F_Cu } ) );
    KI_TEST::FillZones( m_board );
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    RouteConnection command = routeAcross();
    command.set_no_vias( true );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    if( response.status() == RTS_OK )
    {
        // Past the strip
        KI_TEST::FillZones( m_board );
        BOOST_CHECK( ratsnest().empty() );
    }
    else
    {
        BOOST_CHECK( response.message().find( "B" ) != std::string::npos );
        BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );
    }
}


BOOST_AUTO_TEST_CASE( LeavesThermalSpokes )
{
    // Past the pad its zone holds together, but the spoke on that side is gone
    addPad( m_netB, mm( 10, 11 ) );
    addPad( m_netB, mm( 10, 17 ) );
    ZONE* zone = addZone( m_netB, mm( 1, 1 ), mm( 19, 19 ), LSET( { F_Cu } ) );
    zone->SetThermalReliefGap( pcbIUScale.mmToIU( 0.5 ) );
    zone->SetThermalReliefSpokeWidth( pcbIUScale.mmToIU( 0.5 ) );
    m_board->GetDesignSettings().m_MinResolvedSpokes = 4;
    m_board->GetDesignSettings().m_DRCEngine->InitEngine( wxFileName() );
    KI_TEST::FillZones( m_board );
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    // No other way than past the pad
    RouteConnection command = routeAcross();
    command.set_no_vias( true );

    for( double x : { 9.0, 9.5, 10.0, 10.5, 11.0 } )
        setPosition( command.add_waypoints()->mutable_position(), mm( x, 10 ) );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK_MESSAGE( response.message().find( "spokes" ) != std::string::npos, response.message() );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );

    KI_TEST::FillZones( m_board );

    // Free to choose, it goes around
    command.clear_waypoints();
    response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK_MESSAGE( response.message().find( "spokes" ) == std::string::npos, response.message() );

    // Two will do now
    while( !m_board->Tracks().empty() )
        m_board->Delete( m_board->Tracks().front() );

    m_board->GetDesignSettings().m_MinResolvedSpokes = 2;
    m_board->GetDesignSettings().m_DRCEngine->InitEngine( wxFileName() );
    KI_TEST::FillZones( m_board );

    for( double x : { 9.0, 9.5, 10.0, 10.5, 11.0 } )
        setPosition( command.add_waypoints()->mutable_position(), mm( x, 10 ) );
    response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK_MESSAGE( response.message().find( "spokes" ) == std::string::npos, response.message() );
}


/// A zone that comes first and might grow must not hide what the new track does
BOOST_AUTO_TEST_CASE( SeesACutBesidesOnesThatMayBeThere )
{
    addPad( m_netB, mm( 10, 3 ) );
    addPad( m_netB, mm( 10, 17 ) );
    addZone( m_netB, mm( 8, 1 ), mm( 12, 19 ), LSET( { F_Cu } ) );
    addStoppedZone();

    // Newer than the fill
    addTrack( mm( 8.5, 6 ), mm( 9, 6 ) )->SetNet( m_board->FindNet( 3 ) );
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    command.add_layers( kiapi::board::types::BL_F_Cu );

    // On one attempt the last bit of the track runs back along the one before, and is tidied away by the router
    for( double x : { 7.0, 10.0, 13.0 } )
        setPosition( command.add_waypoints()->mutable_position(), mm( x, 10 ) );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK_MESSAGE( response.message().find( "of B " ) != std::string::npos, response.message() );
}


/// What moves away lets a zone grow, and that one cuts another far from there
BOOST_AUTO_TEST_CASE( LetsNoZoneGrowThroughAPlane )
{
    addPad( m_netB, mm( 10, 3 ) );
    addPad( m_netB, mm( 10, 17 ) );
    addZone( m_netB, mm( 8, 1 ), mm( 12, 19 ), LSET( { F_Cu } ) );
    PAD* stopper = addStoppedZone();

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( stopper->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( 0, 4 ) );

    DragItemsResponse response = send<DragItemsResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK_MESSAGE( response.message().find( "B" ) != std::string::npos, response.message() );
    BOOST_CHECK( stopper->GetPosition() == mm( 5, 13 ) );
}


/// A pad may keep a zone of its own net clear, too
BOOST_AUTO_TEST_CASE( DragsNoClearanceThroughAPlane )
{
    addPad( m_netB, mm( 10, 3 ) );
    addPad( m_netB, mm( 10, 17 ) );
    addZone( m_netB, mm( 9, 1 ), mm( 11, 19 ), LSET( { F_Cu } ) );

    PAD* apart = addPad( m_netB, mm( 16, 15 ) );
    apart->SetSize( PADSTACK::ALL_LAYERS, mm( 2, 1 ) );
    apart->SetLocalZoneConnection( PADSTACK::ALL_LAYERS, ZONE_CONNECTION::NONE );
    KI_TEST::FillZones( m_board );

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( apart->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( -6, -1 ) );
    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_BLOCKED );
    BOOST_CHECK( apart->GetPosition() == mm( 16, 15 ) );
}


BOOST_AUTO_TEST_CASE( DragsNothingThroughAPlane )
{
    addPad( m_netB, mm( 10, 3 ) );
    addPad( m_netB, mm( 10, 17 ) );
    addZone( m_netB, mm( 9.4, 1 ), mm( 10.6, 19 ), LSET( { F_Cu } ) )->SetPadConnection( ZONE_CONNECTION::FULL );
    KI_TEST::FillZones( m_board );
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( m_padA2->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( -5, 0 ) );

    DragItemsResponse response = send<DragItemsResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK( response.message().find( "B" ) != std::string::npos );
    BOOST_CHECK( m_padA2->GetPosition() == mm( 15, 10 ) );

    setPosition( command.mutable_offset(), mm( -2, 0 ) );
    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_OK );
}


/// Not only pads take room from a plane
BOOST_AUTO_TEST_CASE( DragsNoPartOfAFootprintThroughAPlane )
{
    addPad( m_netB, mm( 10, 3 ) );
    addPad( m_netB, mm( 10, 17 ) );
    ZONE* plane = addZone( m_netB, mm( 9.4, 1 ), mm( 10.6, 19 ), LSET( { F_Cu } ) );
    plane->SetPadConnection( ZONE_CONNECTION::FULL );

    /// 4 mm right of the middle, 2 x 1 mm, the pad 3 mm further
    auto addPart =
            [&]( const wxString& aWhat, bool aPad )
            {
                FOOTPRINT* footprint = new FOOTPRINT( m_board );
                footprint->SetPosition( mm( 14, 6 ) );

                if( aWhat == wxS( "area" ) )
                {
                    ZONE* area = new ZONE( footprint );
                    area->SetLayerSet( LSET( { F_Cu } ) );
                    area->SetIsRuleArea( true );
                    area->SetDoNotAllowTracks( false );
                    area->SetDoNotAllowVias( false );
                    area->SetDoNotAllowPads( false );
                    area->SetDoNotAllowFootprints( false );
                    area->SetDoNotAllowZoneFills( true );

                    // From the footprint's position
                    for( const VECTOR2I& corner : { mm( -1, -0.5 ), mm( 1, -0.5 ), mm( 1, 0.5 ), mm( -1, 0.5 ) } )
                        area->AppendCorner( corner, -1 );

                    footprint->Add( area );
                }
                else
                {
                    PCB_SHAPE* shape = new PCB_SHAPE( footprint, SHAPE_T::RECTANGLE );
                    shape->SetLayer( aWhat == wxS( "slot" ) ? Edge_Cuts : F_Cu );
                    shape->SetFilled( aWhat == wxS( "copper" ) );
                    shape->SetStart( mm( 13, 5.5 ) );
                    shape->SetEnd( mm( 15, 6.5 ) );
                    shape->SetWidth( pcbIUScale.mmToIU( 0.1 ) );
                    footprint->Add( shape );
                }

                if( aPad )
                {
                    PAD* pad = new PAD( footprint );
                    pad->SetAttribute( PAD_ATTRIB::SMD );
                    pad->SetLayerSet( LSET( { F_Cu } ) );
                    pad->SetSize( PADSTACK::ALL_LAYERS, mm( 0.5, 0.5 ) );
                    pad->SetPosition( mm( 17, 6 ) );
                    footprint->Add( pad );
                }

                m_board->Add( footprint );
                KI_TEST::FillZones( m_board );
                return footprint;
            };

    auto drag =
            [&]( const FOOTPRINT* aFootprint, double aBy )
            {
                DragItems command;
                *command.mutable_header()->mutable_document() = document();
                command.add_items()->set_value( aFootprint->m_Uuid.AsStdString() );
                setPosition( command.mutable_offset(), mm( aBy, 0 ) );
                return send<DragItemsResponse>( command );
            };

    for( const wxString& what : { wxS( "copper" ), wxS( "area" ), wxS( "slot" ) } )
    {
        for( bool pad : { true, false } )
        {
            BOOST_TEST_CONTEXT( what << ( pad ? " with a pad" : " alone" ) )
            {
                FOOTPRINT* part = addPart( what, pad );
                BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

                const DragItemsResponse response = drag( part, -4 );

                BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
                BOOST_CHECK_MESSAGE( response.message().find( "B" ) != std::string::npos, response.message() );
                BOOST_CHECK( part->GetPosition() == mm( 14, 6 ) );

                BOOST_CHECK_EQUAL( drag( part, -1 ).status(), RTS_OK );
                m_board->Delete( part );
            }
        }
    }

    // Two that part it only together, the first of them not known to the fill yet
    plane->Outline()->RemoveAllContours();

    for( const VECTOR2I& corner : { mm( 7.5, 1 ), mm( 10.6, 1 ), mm( 10.6, 19 ), mm( 7.5, 19 ) } )
        plane->AppendCorner( corner, -1 );

    for( const wxString& what : { wxS( "copper" ), wxS( "area" ), wxS( "slot" ) } )
    {
        BOOST_TEST_CONTEXT( "two of " << what )
        {
            FOOTPRINT* first = addPart( what, false );
            FOOTPRINT* second = addPart( what, false );

            BOOST_CHECK_EQUAL( drag( first, -4 ).status(), RTS_OK );
            BOOST_CHECK_EQUAL( drag( second, -6 ).status(), RTS_BLOCKED );

            m_board->Delete( first );
            m_board->Delete( second );
        }
    }
}


BOOST_AUTO_TEST_CASE( ObeysDisallowTrack )
{
    ZONE* area = addZone( nullptr, mm( 9, 5 ), mm( 11, 15 ), LSET( { F_Cu, B_Cu } ) );
    area->SetZoneName( wxS( "K" ) );
    setRules( "(rule keep_off (constraint disallow track) (condition \"A.intersectsArea('K')\"))" );
    m_board->BuildConnectivity();

    RouteConnectionResponse response = send<RouteConnectionResponse>( routeAcross() );

    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );

    for( const PCB_TRACK* track : m_board->Tracks() )
        BOOST_CHECK( !area->Outline()->Collide( track->GetEffectiveShape().get() ) );
}


BOOST_AUTO_TEST_CASE( ObeysDisallowVia )
{
    addTrack( mm( 10, 0.6 ), mm( 10, 19.4 ) )->SetLocked( true );
    setRules( "(rule no_vias (constraint disallow via))" );
    m_board->BuildConnectivity();

    BOOST_CHECK_NE( send<RouteConnectionResponse>( routeAcross() ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 1 );
}


BOOST_AUTO_TEST_CASE( ObeysWidthByPlace )
{
    addZone( nullptr, mm( 9, 0 ), mm( 11, 20 ), LSET( { F_Cu, B_Cu } ) )->SetZoneName( wxS( "K" ) );
    setRules( "(rule wide (constraint track_width (min 0.5mm)) (condition \"A.intersectsArea('K')\"))" );
    m_board->BuildConnectivity();

    BOOST_CHECK_NE( send<RouteConnectionResponse>( routeAcross() ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );
}


BOOST_AUTO_TEST_CASE( ObeysAnnularWidth )
{
    addTrack( mm( 10, 0.6 ), mm( 10, 19.4 ) )->SetLocked( true );
    setRules( "(rule ring (constraint annular_width (min 0.3mm)))" );
    m_board->BuildConnectivity();

    BOOST_CHECK_EQUAL( send<RouteConnectionResponse>( routeAcross() ).status(), RTS_OK );

    for( const PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
        {
            const PCB_VIA* via = static_cast<const PCB_VIA*>( track );
            BOOST_CHECK_GE( via->GetWidth( F_Cu ) - via->GetDrillValue(), 2 * pcbIUScale.mmToIU( 0.3 ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( ChecksCopperOfFootprintsWithoutPads )
{
    addTrack( mm( 8, 5 ), mm( 12, 5 ) );

    FOOTPRINT* footprint = new FOOTPRINT( m_board );
    footprint->SetPosition( mm( 10, 15 ) );
    PCB_SHAPE* bar = new PCB_SHAPE( footprint, SHAPE_T::SEGMENT );
    bar->SetLayer( F_Cu );
    bar->SetStart( mm( 9, 15 ) );
    bar->SetEnd( mm( 11, 15 ) );
    bar->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
    footprint->Add( bar );
    m_board->Add( footprint );
    m_board->BuildConnectivity();

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( footprint->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( 0, -10 ) );

    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_COLLISION );
    BOOST_CHECK( footprint->GetPosition() == mm( 10, 15 ) );

    setPosition( command.mutable_offset(), mm( 0, -5 ) );
    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_OK );
    BOOST_CHECK( footprint->GetPosition() == mm( 10, 10 ) );
}


BOOST_AUTO_TEST_CASE( DragsATrackAllTheWayOrNotAtAll )
{
    addTrack( mm( 0.6, 6 ), mm( 19.4, 6 ) )->SetLocked( true );
    PCB_TRACK* track = addTrack( mm( 8, 3 ), mm( 12, 3 ) );
    track->SetNet( m_netA );
    m_board->BuildConnectivity();

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( track->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( 0, 8 ) );

    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_COLLISION );
    BOOST_CHECK( track->GetStart() == mm( 8, 3 ) );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 2 );

    setPosition( command.mutable_offset(), mm( 0, 1 ) );
    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_OK );
}


BOOST_AUTO_TEST_CASE( ARefusalLeavesNoCommit )
{
    m_board->BuildConnectivity();

    RouteConnection route = routeAcross();
    route.mutable_end()->mutable_item()->set_value( KIID().AsStdString() );
    BOOST_CHECK( !handle( route ).has_value() );
    BOOST_CHECK( handle( kiapi::common::commands::BeginCommit(), "kicad.qa" ).has_value() );

    DragItems drag;
    *drag.mutable_header()->mutable_document() = document();
    drag.add_items()->set_value( KIID().AsStdString() );
    BOOST_CHECK( !handle( drag, "other" ).has_value() );
    BOOST_CHECK( handle( kiapi::common::commands::BeginCommit(), "other" ).has_value() );
}


BOOST_AUTO_TEST_CASE( MindsTheCommitsOfOthers )
{
    PAD* top = addPad( m_netB, mm( 10, 1 ) );
    PAD* bottom = addPad( m_netB, mm( 10, 19 ) );
    m_board->BuildConnectivity();

    send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit(), "other" );

    RouteConnection wall = routeAcross();
    wall.mutable_start()->mutable_item()->set_value( top->m_Uuid.AsStdString() );
    wall.mutable_end()->mutable_item()->set_value( bottom->m_Uuid.AsStdString() );
    BOOST_REQUIRE_EQUAL( send<RouteConnectionResponse>( wall, "other" ).status(), RTS_OK );

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    BOOST_CHECK_NE( send<RouteConnectionResponse>( command ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );
}


BOOST_AUTO_TEST_CASE( LeavesWhatOthersEditInPlace )
{
    PCB_TRACK* track = addTrack( mm( 8, 13 ), mm( 12, 13 ) );
    m_board->BuildConnectivity();

    auto begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit(), "other" );

    // Onto the straight line between the pads
    DragItems drag;
    *drag.mutable_header()->mutable_document() = document();
    drag.add_items()->set_value( track->m_Uuid.AsStdString() );
    drag.add_items()->set_value( addTrack( mm( 8, 17 ), mm( 12, 17 ) )->m_Uuid.AsStdString() );
    m_board->BuildConnectivity();
    setPosition( drag.mutable_offset(), mm( 0, -3 ) );
    BOOST_REQUIRE_EQUAL( send<DragItemsResponse>( drag, "other" ).status(), RTS_OK );

    const int count = m_board->Tracks().size();

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_EQUAL( response.shoved_items_size(), 0 );
    BOOST_CHECK_EQUAL( response.status(), RTS_OK );

    kiapi::common::commands::EndCommit end;
    *end.mutable_id() = begun.id();
    end.set_action( kiapi::common::commands::CMA_DROP );
    send<kiapi::common::commands::EndCommitResponse>( end, "other" );

    BOOST_CHECK_EQUAL( m_board->Tracks().size(), count + response.created_items_size() );
}


BOOST_AUTO_TEST_CASE( LeavesWhatOthersHoldInAnyMode )
{
    PAD* top = addPad( m_netB, mm( 10, 1 ) );
    PAD* bottom = addPad( m_netB, mm( 10, 19 ) );
    PAD* side = addPad( m_netB, mm( 17, 5 ) );
    m_board->BuildConnectivity();

    // From edge to edge, and not on the board yet
    auto begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit(), "other" );

    RouteConnection wall = routeAcross();
    wall.mutable_start()->mutable_item()->set_value( top->m_Uuid.AsStdString() );
    wall.mutable_end()->mutable_item()->set_value( bottom->m_Uuid.AsStdString() );
    const RouteConnectionResponse laid = send<RouteConnectionResponse>( wall, "other" );
    BOOST_REQUIRE_EQUAL( laid.status(), RTS_OK );
    BOOST_REQUIRE_EQUAL( laid.created_items_size(), 1 );

    RouteConnection command = routeAcross();
    command.set_no_vias( true );
    command.set_rip_up( true );
    RouteConnectionResponse response = send<RouteConnectionResponse>( command );

    BOOST_CHECK_NE( response.status(), RTS_OK );
    BOOST_CHECK_EQUAL( response.ripped_up_size(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );

    kiapi::common::commands::EndCommit end;
    *end.mutable_id() = begun.id();
    end.set_action( kiapi::common::commands::CMA_COMMIT );
    send<kiapi::common::commands::EndCommitResponse>( end, "other" );
    BOOST_REQUIRE_EQUAL( m_board->Tracks().size(), 1 );

    // One of the board that they move
    PCB_TRACK* track = m_board->Tracks().front();
    begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit(), "other" );

    DragItems drag;
    *drag.mutable_header()->mutable_document() = document();
    drag.add_items()->set_value( track->m_Uuid.AsStdString() );
    setPosition( drag.mutable_offset(), mm( 1, 0 ) );
    BOOST_REQUIRE_EQUAL( send<DragItemsResponse>( drag, "other" ).status(), RTS_OK );

    std::map<KIID, std::pair<VECTOR2I, VECTOR2I>> before;

    for( const PCB_TRACK* item : m_board->Tracks() )
        before[item->m_Uuid] = { item->GetStart(), item->GetEnd() };

    for( RouterMode mode : { RM_SHOVE, RM_HIGHLIGHT_COLLISIONS } )
    {
        BOOST_TEST_CONTEXT( RouterMode_Name( mode ) )
        {
            // Into the middle of it
            command = routeAcross();
            command.set_mode( mode );
            command.set_no_vias( true );
            command.mutable_start()->mutable_item()->set_value( side->m_Uuid.AsStdString() );
            command.mutable_end()->Clear();
            command.mutable_end()->mutable_item()->set_value( track->m_Uuid.AsStdString() );
            setPosition( command.mutable_end()->mutable_position(), ( track->GetStart() + track->GetEnd() ) / 2 );
            response = send<RouteConnectionResponse>( command );

            drag.set_mode( mode );
            BOOST_CHECK( !handle( drag ).has_value() );

            // A route may touch it, but not cut it up
            for( const auto& [id, ends] : before )
            {
                const PCB_TRACK* item = dynamic_cast<PCB_TRACK*>( m_board->ResolveItem( id, true ) );
                BOOST_REQUIRE( item );
                BOOST_CHECK( ends == std::make_pair( item->GetStart(), item->GetEnd() ) );
            }

            for( const google::protobuf::Any& item : response.created_items() )
            {
                kiapi::board::types::Track laid;
                BOOST_REQUIRE( item.UnpackTo( &laid ) );
                m_board->Delete( m_board->ResolveItem( KIID( laid.id().value() ), true ) );
            }

            m_board->BuildConnectivity();
        }
    }

    *end.mutable_id() = begun.id();
    end.set_action( kiapi::common::commands::CMA_DROP );
    send<kiapi::common::commands::EndCommitResponse>( end, "other" );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 1 );
}


BOOST_AUTO_TEST_CASE( RefusesPlacesFarOff )
{
    m_board->BuildConnectivity();

    RouteConnection command = routeAcross();
    command.mutable_end()->Clear();
    command.mutable_end()->mutable_position()->set_x_nm( 3'000'000'000 );
    BOOST_CHECK( !handle( command ).has_value() );

    command = routeAcross();
    command.add_waypoints()->mutable_position()->set_y_nm( -1'500'000'000 );
    BOOST_CHECK( !handle( command ).has_value() );
}


BOOST_AUTO_TEST_CASE( KeepsLocks )
{
    PCB_TRACK* locked = addTrack( mm( 5, 10 ), mm( 10, 10 ) );
    locked->SetNet( m_netA );
    locked->SetLocked( true );
    m_board->BuildConnectivity();

    auto lockedLength =
            [&]()
            {
                double length = 0;

                for( const PCB_TRACK* track : m_board->Tracks() )
                    length += track->IsLocked() ? track->GetLength() : 0;

                return length;
            };

    // Into the middle of the locked track
    RouteConnection route = routeAcross();
    route.mutable_start()->mutable_item()->set_value( m_padA2->m_Uuid.AsStdString() );
    route.mutable_end()->mutable_item()->set_value( locked->m_Uuid.AsStdString() );
    setPosition( route.mutable_end()->mutable_position(), mm( 8, 10 ) );
    setPosition( route.add_waypoints()->mutable_position(), mm( 8, 14 ) );

    BOOST_REQUIRE_EQUAL( send<RouteConnectionResponse>( route ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( lockedLength(), pcbIUScale.mmToIU( 5 ) );

    DragItems drag;
    *drag.mutable_header()->mutable_document() = document();
    drag.add_items()->set_value( m_padA1->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( drag.mutable_offset(), mm( 0, -3 ) );

    // It stays, as for a person, and would come off the pad
    DragItemsResponse response = send<DragItemsResponse>( drag );

    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK_EQUAL( lockedLength(), pcbIUScale.mmToIU( 5 ) );
    BOOST_CHECK( m_padA1->GetPosition() == mm( 5, 10 ) );
    BOOST_CHECK( wxString::FromUTF8( response.message() ).Contains( wxS( "locked" ) ) );
}


BOOST_AUTO_TEST_CASE( DragsATrackBetweenTwoPadsOfAPart )
{
    FOOTPRINT* footprint = m_padA2->GetParentFootprint();
    PAD*       second = new PAD( footprint );
    second->SetAttribute( PAD_ATTRIB::SMD );
    second->SetLayerSet( LSET( { F_Cu } ) );
    second->SetSize( PADSTACK::ALL_LAYERS, mm( 1, 1 ) );
    second->SetPosition( mm( 15, 13 ) );
    second->SetNet( m_netA );
    footprint->Add( second );

    // One end off the center
    addTrack( mm( 15, 10 ), mm( 15.3, 12.8 ) )->SetNet( m_netA );
    m_board->BuildConnectivity();
    BOOST_REQUIRE_EQUAL( ratsnest().size(), 1 );

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( footprint->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( 1, 3 ) );

    BOOST_CHECK_EQUAL( send<DragItemsResponse>( command ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( ratsnest().size(), 1 );
    BOOST_REQUIRE_EQUAL( m_board->Tracks().size(), 1 );
    BOOST_CHECK( m_board->Tracks().front()->GetStart() == mm( 16, 13 )
                 || m_board->Tracks().front()->GetEnd() == mm( 16, 13 ) );
}


BOOST_AUTO_TEST_CASE( SaysWhatAPersonShouldKnow )
{
    // An unfilled zone, and nothing else to connect to
    m_padA2->GetParentFootprint()->SetPosition( mm( 15, 10 ) );
    m_padA2->SetNet( m_netB );
    addZone( m_netA, mm( 8, 1 ), mm( 12, 19 ), LSET( { B_Cu } ) );
    m_board->BuildConnectivity();

    RouteConnection route = routeAcross();
    route.clear_end();
    BOOST_CHECK( send<RouteConnectionResponse>( route ).message().find( "fill" ) != std::string::npos );

    // A part off the board
    DragItems drag;
    *drag.mutable_header()->mutable_document() = document();
    drag.add_items()->set_value( m_padA2->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( drag.mutable_offset(), mm( 15, 0 ) );

    DragItemsResponse response = send<DragItemsResponse>( drag );
    BOOST_CHECK_EQUAL( response.status(), RTS_OK );
    BOOST_CHECK( !response.message().empty() );

    // Half of a differential pair
    NETINFO_ITEM* plus = addNet( wxS( "D+" ), 3 );
    addNet( wxS( "D-" ), 4 );
    m_padA1->SetNet( plus );
    m_padA2->SetNet( plus );
    setPosition( drag.mutable_offset(), mm( -15, 0 ) );
    BOOST_REQUIRE_EQUAL( send<DragItemsResponse>( drag ).status(), RTS_OK );
    m_board->BuildConnectivity();

    RouteConnectionResponse half = send<RouteConnectionResponse>( routeAcross() );
    BOOST_CHECK_EQUAL( half.status(), RTS_OK );
    BOOST_CHECK( half.message().find( "D-" ) != std::string::npos );
}


typedef PLANE_FIXTURE<30, 20> PLANE_30_20;
typedef PLANE_FIXTURE<30, 10> PLANE_30_10;


/// The codes of the nets follow the order in which they came, not that of their names, and one is missing
BOOST_FIXTURE_TEST_CASE( FillsOnTrialWithTheRightNets, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* hv = addNet( wxS( "HV" ), 2 );
    NETINFO_ITEM* unused = addNet( wxS( "UNUSED" ), 3 );
    NETINFO_ITEM* data = addNet( wxS( "DATA" ), 4 );

    auto settings = m_board->GetDesignSettings().m_NetSettings;
    auto wide = std::make_shared<NETCLASS>( wxS( "wide" ) );
    wide->SetClearance( pcbIUScale.mmToIU( 1.0 ) );
    settings->SetNetclass( wxS( "wide" ), wide );
    settings->SetNetclassPatternAssignment( wxS( "HV" ), wxS( "wide" ) );
    m_board->SynchronizeNetsAndNetClasses( true );
    setRules( "" );     // from which it learns the classes

    PAD* from = nullptr;
    PAD* to = nullptr;

    for( const auto& [net, x, y] : { std::tuple( gnd, 4.0, 10.0 ), { gnd, 26.0, 10.0 }, { hv, 15.0, 0.95 },
                                     { hv, 15.0, 18.3 }, { data, 4.0, 4.0 } } )
    {
        PAD* pad = addPad( net, mm( x, y ) );
        pad->SetSize( PADSTACK::ALL_LAYERS, mm( 1.2, 1.2 ) );
        from = net == hv && !from ? pad : from;
        to = net == hv ? pad : to;
    }

    addPlane( gnd, 0.4, 29.6, F_Cu, 0 );
    m_board->Remove( unused );
    delete unused;
    check( route( from, to ) );
}


/// What the track taken up kept out of the plane may come back
BOOST_FIXTURE_TEST_CASE( ShortensNothingAPlaneNeeds, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = addNet( wxS( "VCC" ), 2 );

    addRound( gnd, mm( 15, 10 ) );
    addRound( gnd, mm( 27, 10 ) );
    addRound( vcc, mm( 15, 3 ) );
    addRound( vcc, mm( 15, 17 ) );
    addWide( gnd, mm( 15, 10 ), mm( 18, 13 ) );
    addWide( gnd, mm( 18, 13 ), mm( 24, 13 ) );
    addWide( gnd, mm( 27, 10 ), mm( 27, 14 ) );
    addPlane( gnd, 0.4, 29.6, B_Cu, 0 )->SetPadConnection( ZONE_CONNECTION::NONE );
    addPlane( vcc, 8, 22, B_Cu, 1 );

    // Of no harm to anyone, and to be shortened all the same
    NETINFO_ITEM* detour = addNet( wxS( "DETOUR" ), 3 );
    addPad( detour, mm( 4, 10 ) );
    addPad( detour, mm( 10, 10 ) );

    addTrack( mm( 4, 10 ), mm( 4, 5 ) )->SetNet( detour );
    addTrack( mm( 4, 5 ), mm( 10, 5 ) )->SetNet( detour );
    addTrack( mm( 10, 5 ), mm( 10, 10 ) )->SetNet( detour );

    ShortenTracks command;
    *command.mutable_board() = document();
    command.add_layers( kiapi::board::types::BL_B_Cu );

    ShortenTracksResponse response;
    BOOST_REQUIRE( check( command )->message().UnpackTo( &response ) );
    BOOST_CHECK_LE( response.length().value_nm(), -pcbIUScale.mmToIU( 10 ) );
    BOOST_CHECK_GT( response.judging_seconds(), 0 );
}


BOOST_FIXTURE_TEST_CASE( RipsUpNothingAPlaneNeeds, PLANE_30_10 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = addNet( wxS( "VCC" ), 2 );
    NETINFO_ITEM* signal = addNet( wxS( "S" ), 3 );

    addRound( gnd, mm( 12, 5 ) );
    addRound( gnd, mm( 26, 1.5 ) );
    addRound( vcc, mm( 10, 1.5 ) );
    addWide( gnd, mm( 12, 5 ), mm( 29.2, 5 ) );
    addWide( gnd, mm( 26, 1.5 ), mm( 28, 1.5 ) );
    addPlane( gnd, 0.4, 29.6, B_Cu, 0 )->SetPadConnection( ZONE_CONNECTION::NONE );
    addPlane( vcc, 2, 22, B_Cu, 1 );

    addZone( nullptr, mm( 0, 0 ), mm( 8, 10 ), LSET( { B_Cu } ) )->SetDoNotAllowTracks( true );
    addZone( nullptr, mm( 0, 2.2 ), mm( 11.6, 10 ), LSET( { B_Cu } ) )->SetDoNotAllowTracks( true );

    RouteConnection command = route( addRound( signal, mm( 18, 0.95 ) ), addRound( signal, mm( 18, 9.05 ) ) );
    command.add_layers( kiapi::board::types::BL_B_Cu );
    command.set_rip_up( true );
    check( command );
}


/// A zone that comes first may get back a part that the filler had dropped, by a via of its net
BOOST_FIXTURE_TEST_CASE( WakesNoZoneByAVia, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = addNet( wxS( "VCC" ), 2 );

    addDormantZone( vcc, gnd );
    addWall( gnd, mm( 12.5, 0.8 ), mm( 12.5, 19.2 ), F_Cu );

    RouteConnection command = route( addRound( vcc, mm( 10, 3 ) ), addPad( vcc, mm( 15, 3 ) ) );
    command.set_no_vias( false );
    check( command, 1 );
}


/// As well by a track that runs through it
BOOST_FIXTURE_TEST_CASE( WakesNoZoneByATrack, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = addNet( wxS( "VCC" ), 2 );

    addDormantZone( vcc, gnd );

    RouteConnection command = route( addRound( vcc, mm( 10, 3 ) ), addRound( vcc, mm( 21, 3 ) ) );
    command.add_layers( kiapi::board::types::BL_B_Cu );
    check( command );
}


/// Or by another net that cuts its only pad off: the filler keeps all of a zone that is connected to nothing
BOOST_FIXTURE_TEST_CASE( WakesNoZoneByCuttingItOff, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = addNet( wxS( "VCC" ), 2 );
    NETINFO_ITEM* signal = addNet( wxS( "S" ), 3 );

    // An arm that but touches the pad, with room for a track between them
    addDormantZone( vcc, gnd, { mm( 8, 3.3 ), mm( 6.4, 3.3 ), mm( 6.4, 2.7 ), mm( 8, 2.7 ) } );
    addRound( vcc, mm( 6, 3 ) );

    RouteConnection command = route( addRound( signal, mm( 6.95, 1.2 ) ), addRound( signal, mm( 6.95, 5 ) ) );
    command.add_layers( kiapi::board::types::BL_B_Cu );
    check( command );
}


/// No need to have the zones filled
BOOST_FIXTURE_TEST_CASE( JudgesUnfilledZones, PLANE_30_10 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* signal = addNet( wxS( "S" ), 2 );

    addRound( gnd, mm( 5, 5 ) );
    addRound( gnd, mm( 25, 5 ) );
    addPlane( gnd, 0.4, 29.6, B_Cu, 0 );

    RouteConnection command = route( addRound( signal, mm( 15, 1.2 ) ), addRound( signal, mm( 15, 8.8 ) ) );
    command.add_layers( kiapi::board::types::BL_B_Cu );

    // Said beforehand, and nothing started
    command.set_max_seconds( 1e-6 );
    API_RESULT result = handle( command );
    BOOST_REQUIRE( !result.has_value() );
    BOOST_CHECK( result.error().error_message().find( "max_seconds" ) != std::string::npos );

    command.clear_max_seconds();

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );
    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK_MESSAGE( response.message().find( "GND" ) != std::string::npos, response.message() );
    BOOST_CHECK_GT( response.judging_seconds(), 0 );
}


/// Wherever the time runs out, nothing has changed
BOOST_FIXTURE_TEST_CASE( JudgesInTimeOrNotAtAll, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    PAD*          pad = addRound( gnd, mm( 5, 5 ) );

    for( int x = 8; x < 28; ++x )
        addRound( gnd, mm( x, 15 ) );

    addPlane( gnd, 0.4, 29.6, B_Cu, 0 );

    DragItems command;
    *command.mutable_header()->mutable_document() = document();
    command.add_items()->set_value( pad->GetParentFootprint()->m_Uuid.AsStdString() );
    setPosition( command.mutable_offset(), mm( 2, 0 ) );

    for( double seconds = 1e-4; pad->GetPosition() == mm( 5, 5 ); seconds *= 1.3 )
    {
        BOOST_REQUIRE_LT( seconds, 60 );
        command.set_max_seconds( seconds );

        DragItemsResponse response;
        API_RESULT        result = handle( command );

        if( !result.has_value() )
        {
            BOOST_CHECK( result.error().error_message().find( "max_seconds" ) != std::string::npos );
            continue;
        }

        BOOST_REQUIRE( result->message().UnpackTo( &response ) );
        BOOST_TEST_MESSAGE( seconds << ": " << response.ShortDebugString() );
        BOOST_CHECK_EQUAL( response.status() == RTS_OK, pad->GetPosition() != mm( 5, 5 ) );
    }

    BOOST_CHECK( pad->GetPosition() == mm( 7, 5 ) );
}


/// Who gives as much time as the last message asks for gets an answer, though the machine got slower on the way
BOOST_FIXTURE_TEST_CASE( AsksForEnoughTime, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* signal = addNet( wxS( "S" ), 2 );

    addRound( gnd, mm( 4, 10 ) );
    addRound( gnd, mm( 26, 10 ) );
    addPlane( gnd, 0.4, 29.6, B_Cu, 0 );

    RouteConnection command = route( addRound( signal, mm( 15, 1 ) ), addRound( signal, mm( 15, 19 ) ) );
    command.add_layers( kiapi::board::types::BL_B_Cu );
    BOOST_REQUIRE_EQUAL( openAfterFill( "GND" ), 0 );

    const std::regex asked( "max_seconds of (\\d+)" );
    std::string      message;
    double           seconds = 2.8;
    int              repeats = 0;

    for( SLOW_FILLS slow( 1500 );; ++repeats )
    {
        command.set_max_seconds( seconds );
        message = send<RouteConnectionResponse>( command ).message();
        BOOST_TEST_MESSAGE( seconds << " s: " << message );

        std::smatch found;

        if( !std::regex_search( message, found, asked ) )
            break;

        BOOST_REQUIRE_LT( repeats, 2 );
        BOOST_CHECK_GE( std::stod( found[1] ), 2 * seconds );
        seconds = std::stod( found[1] );
        PLANE_CHECK::s_leastPerFill = std::chrono::milliseconds( 6500 );
    }

    BOOST_CHECK_EQUAL( repeats, 2 );
    BOOST_CHECK_MESSAGE( message.find( "GND" ) != std::string::npos, message );
}


/// That there was no time for a second way says less than what is wrong with the first
BOOST_FIXTURE_TEST_CASE( KeepsTheHarmItFound, PLANE_30_20 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = addNet( wxS( "VCC" ), 2 );
    NETINFO_ITEM* signal = addNet( wxS( "S" ), 3 );

    addRound( gnd, mm( 15, 10 ) );
    addRound( gnd, mm( 27, 10 ) );
    addRound( vcc, mm( 15, 3 ) );
    addRound( vcc, mm( 15, 17 ) );
    addWide( gnd, mm( 15, 10 ), mm( 18, 13 ) );
    addWide( gnd, mm( 18, 13 ), mm( 24, 13 ) );
    addWide( gnd, mm( 27, 10 ), mm( 27, 14 ) );
    addPlane( gnd, 0.4, 29.6, B_Cu, 0 )->SetPadConnection( ZONE_CONNECTION::NONE );
    addPlane( vcc, 8, 22, B_Cu, 1 );

    PAD* from = addRound( signal, mm( 10, 1 ) );
    PAD* to = addRound( signal, mm( 10, 19 ) );
    addRound( vcc, mm( 9, 10 ) );
    BOOST_REQUIRE_EQUAL( openAfterFill( "GND" ), 0 );

    const size_t tracks = m_board->Tracks().size();
    SLOW_FILLS   slow( 1000 );

    ShortenTracks shorten;
    *shorten.mutable_board() = document();
    shorten.add_layers( kiapi::board::types::BL_B_Cu );
    shorten.set_max_seconds( 2.9 );

    std::string message = send<ShortenTracksResponse>( shorten ).message();
    BOOST_CHECK_MESSAGE( message.find( "GND apart" ) != std::string::npos, message );
    BOOST_CHECK_MESSAGE( message.find( "name fewer" ) != std::string::npos, message );

    RouteConnection command = route( from, to );
    command.add_layers( kiapi::board::types::BL_B_Cu );
    command.set_max_seconds( 2.9 );

    RouteConnectionResponse response = send<RouteConnectionResponse>( command );
    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK_MESSAGE( response.message().find( "VCC apart" ) != std::string::npos, response.message() );
    BOOST_CHECK_GT( response.judging_seconds(), 2.1 );     // so it did look for another
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), tracks );
}


/// Copper of any kind that the client is about to add leaves the plane less room
BOOST_FIXTURE_TEST_CASE( JudgesWithWhatIsStaged, PLANE_30_10 )
{
    NETINFO_ITEM* gnd = addNet( wxS( "GND" ), 1 );
    NETINFO_ITEM* signal = addNet( wxS( "S" ), 2 );

    addRound( gnd, mm( 5, 5 ) );
    addRound( gnd, mm( 25, 5 ) );
    addPlane( gnd, 0.4, 29.6, B_Cu, 0 );

    RouteConnection command = route( addRound( signal, mm( 15, 5 ) ), addRound( signal, mm( 15, 8.8 ) ) );
    command.add_layers( kiapi::board::types::BL_B_Cu );
    BOOST_REQUIRE_EQUAL( openAfterFill( "GND" ), 0 );

    PCB_TEXT text( m_board );
    text.SetText( wxS( "I" ) );
    text.SetTextSize( mm( 3.4, 3.4 ) );
    text.SetTextThickness( pcbIUScale.mmToIU( 0.4 ) );
    text.SetPosition( mm( 15, 2.25 ) );

    PCB_TEXTBOX box( m_board );
    box.SetText( wxS( "I" ) );
    box.SetTextSize( mm( 0.5, 0.5 ) );
    box.SetStart( mm( 14, 0.6 ) );
    box.SetEnd( mm( 16, 3.9 ) );
    box.SetBorderEnabled( true );
    box.SetBorderWidth( pcbIUScale.mmToIU( 0.2 ) );

    for( BOARD_ITEM* item : std::initializer_list<BOARD_ITEM*>{ &text, &box } )
    {
        item->SetLayer( B_Cu );

        auto begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit() );

        kiapi::common::commands::CreateItems create;
        *create.mutable_header()->mutable_document() = document();
        item->Serialize( *create.add_items() );

        auto created = send<kiapi::common::commands::CreateItemsResponse>( create );
        BOOST_REQUIRE_EQUAL( created.created_items_size(), 1 );
        BOOST_REQUIRE_EQUAL( created.created_items( 0 ).status().code(), kiapi::common::commands::ISC_OK );

        RouteConnectionResponse response = send<RouteConnectionResponse>( command );
        BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
        BOOST_CHECK_MESSAGE( response.message().find( "GND apart" ) != std::string::npos,
                             item->GetClass() << ": " << response.message() );

        kiapi::common::commands::EndCommit end;
        *end.mutable_id() = begun.id();
        end.set_action( kiapi::common::commands::CMA_DROP );
        send<kiapi::common::commands::EndCommitResponse>( end );
    }

    // It is them that make the difference
    check( command );
    BOOST_CHECK( !m_board->Tracks().empty() );
}


BOOST_AUTO_TEST_SUITE_END()
