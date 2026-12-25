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

#include <boost/test/unit_test.hpp>

#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_data.h>
#include <drc/drc_engine.h>
#include <footprint.h>
#include <geometry/shape_rect.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <settings/settings_manager.h>
#include <wx/filename.h>
#include <zone.h>

#include <api/api_handler_pcb.h>
#include <api/headless_pcb_context.h>
#include <api/plane_check.h>
#include <api/board/board_routing.pb.h>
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


/// 30 x 20 mm, two layers, a footprint with a pad of D+ and one of D- at x = 5 mm and another at x = 25 mm
struct PAIR_FIXTURE
{
    PAIR_FIXTURE()
    {
        m_settingsManager.LoadProject( "" );

        auto board = std::make_unique<BOARD>();
        m_board = board.get();
        m_board->SetProject( &m_settingsManager.Prj() );
        m_board->SetFileName( wxS( "pair.kicad_pcb" ) );

        auto* outline = new PCB_SHAPE( m_board, SHAPE_T::RECTANGLE );
        outline->SetLayer( Edge_Cuts );
        outline->SetStart( mm( 0, 0 ) );
        outline->SetEnd( mm( 30, 20 ) );
        m_board->Add( outline );

        m_plus = addNet( wxS( "D+" ) );
        m_minus = addNet( wxS( "D-" ) );
        m_other = addNet( wxS( "X" ) );
        m_start = addPads( mm( 5, 10 ), m_plus, m_minus );
        m_end = addPads( mm( 25, 10 ), m_plus, m_minus );

        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board, &bds );
        bds.m_DRCEngine->InitEngine( wxFileName() );
        m_board->BuildConnectivity();

        m_context = std::make_shared<HEADLESS_PCB_CONTEXT>( std::move( board ), &m_settingsManager.Prj(), nullptr );
        m_handler = std::make_unique<API_HANDLER_PCB>( m_context );
    }

    NETINFO_ITEM* addNet( const wxString& aName )
    {
        NETINFO_ITEM* net = new NETINFO_ITEM( m_board, aName, ++m_netCount );
        m_board->Add( net );
        return net;
    }

    /// One above the other, 1 mm apart.  Returns the upper one.
    PAD* addPads( const VECTOR2I& aPos, NETINFO_ITEM* aUpper, NETINFO_ITEM* aLower )
    {
        FOOTPRINT* footprint = new FOOTPRINT( m_board );
        footprint->SetPosition( aPos );

        for( NETINFO_ITEM* net : { aUpper, aLower } )
        {
            PAD* pad = new PAD( footprint );
            pad->SetAttribute( PAD_ATTRIB::SMD );
            pad->SetLayerSet( LSET( { F_Cu } ) );
            pad->SetSize( PADSTACK::ALL_LAYERS, mm( 0.6, 0.4 ) );
            pad->SetPosition( aPos + mm( 0, net == aUpper ? -0.5 : 0.5 ) );
            pad->SetNet( net );
            footprint->Add( pad );
        }

        m_board->Add( footprint );
        return footprint->Pads().front();
    }

    PCB_TRACK* addWall( const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        PCB_TRACK* track = new PCB_TRACK( m_board );
        track->SetStart( aStart );
        track->SetEnd( aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetLayer( F_Cu );
        track->SetNet( m_other );
        m_board->Add( track );
        m_board->BuildConnectivity();
        return track;
    }

    void setRules( const std::string& aRules )
    {
        wxFileName file( wxFileName::CreateTempFileName( wxS( "pair" ) ) );
        std::ofstream( file.GetFullPath().fn_str() ) << "(version 1)\n" << aRules;
        m_board->GetDesignSettings().m_DRCEngine->InitEngine( file );
        wxRemoveFile( file.GetFullPath() );
    }

    template <typename REQUEST>
    API_RESULT handle( const REQUEST& aCommand )
    {
        kiapi::common::ApiRequest request;
        request.mutable_header()->set_client_name( "kicad.qa" );
        BOOST_REQUIRE( request.mutable_message()->PackFrom( aCommand ) );
        return m_handler->Handle( request );
    }

    template <typename RESPONSE, typename REQUEST>
    RESPONSE send( const REQUEST& aCommand )
    {
        API_RESULT result = handle( aCommand );

        BOOST_REQUIRE_MESSAGE( result.has_value(), result.error().error_message() );

        RESPONSE response;
        BOOST_REQUIRE( result->message().UnpackTo( &response ) );
        return response;
    }

    RouteDiffPair routeAcross() const
    {
        RouteDiffPair command;
        command.mutable_header()->mutable_document()->set_type( kiapi::common::types::DocumentType::DOCTYPE_PCB );
        command.mutable_header()->mutable_document()->set_board_filename( "pair.kicad_pcb" );
        command.mutable_start()->mutable_item()->set_value( m_start->m_Uuid.AsStdString() );
        command.mutable_end()->mutable_item()->set_value( m_end->m_Uuid.AsStdString() );
        return command;
    }

    static void setPosition( kiapi::common::types::Vector2* aOutput, const VECTOR2I& aPos )
    {
        aOutput->set_x_nm( aPos.x );
        aOutput->set_y_nm( aPos.y );
    }

    int missing() const
    {
        m_board->BuildConnectivity();
        return m_board->GetConnectivity()->GetUnconnectedCount( false );
    }

    SETTINGS_MANAGER                      m_settingsManager;
    BOARD*                                m_board;
    int                                   m_netCount = 0;
    NETINFO_ITEM*                         m_plus;
    NETINFO_ITEM*                         m_minus;
    NETINFO_ITEM*                         m_other;
    PAD*                                  m_start;
    PAD*                                  m_end;
    std::shared_ptr<HEADLESS_PCB_CONTEXT> m_context;
    std::unique_ptr<API_HANDLER_PCB>      m_handler;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( ApiPair, PAIR_FIXTURE )


BOOST_AUTO_TEST_CASE( LaysAPair )
{
    BOOST_CHECK_EQUAL( missing(), 2 );

    RouteDiffPairResponse response = send<RouteDiffPairResponse>( routeAcross() );

    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );
    BOOST_CHECK_EQUAL( response.net_p().name(), "D+" );
    BOOST_CHECK_EQUAL( response.net_n().name(), "D-" );
    BOOST_CHECK_EQUAL( response.via_count(), 0 );
    BOOST_CHECK_EQUAL( response.created_items_size(), m_board->Tracks().size() );
    BOOST_CHECK_EQUAL( missing(), 0 );

    // Straight across, and symmetrical
    BOOST_CHECK_LT( response.length_p().value_nm(), pcbIUScale.mmToIU( 21 ) );
    BOOST_CHECK_LT( response.uncoupled().value_nm(), pcbIUScale.mmToIU( 3 ) );
    BOOST_REQUIRE( response.has_skew() );
    BOOST_CHECK_LT( std::abs( response.skew().value_nm() ), pcbIUScale.mmToIU( 0.1 ) );
    BOOST_CHECK( !response.has_max_skew() );
    BOOST_CHECK( !response.has_max_uncoupled() );

    BOOST_CHECK_EQUAL( send<RouteDiffPairResponse>( routeAcross() ).status(), RTS_ALREADY_CONNECTED );
    BOOST_CHECK( PNS::ROUTER::GetInstance() == nullptr );
}


BOOST_AUTO_TEST_CASE( ChangesLayersInPairs )
{
    addWall( mm( 15, 0.5 ), mm( 15, 19.5 ) );

    RouteDiffPair command = routeAcross();
    command.set_no_vias( true );

    RouteDiffPairResponse response = send<RouteDiffPairResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_NO_PATH );
    BOOST_CHECK_GT( response.obstacles_size(), 0 );
    BOOST_CHECK_GT( response.reached().x_nm(), pcbIUScale.mmToIU( 13 ) );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 1 );

    command.set_no_vias( false );
    response = send<RouteDiffPairResponse>( command );

    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );
    BOOST_CHECK_EQUAL( response.via_count(), 4 );
    BOOST_CHECK_EQUAL( missing(), 0 );
}


BOOST_AUTO_TEST_CASE( LeavesPadsByVias )
{
    // Each pad in a room of its own: the tracks can't be coupled before they have changed layers
    for( double y : { 8.0, 10.0, 12.0 } )
        addWall( mm( 3, y ), mm( 8, y ) );

    for( double x : { 3.0, 8.0 } )
        addWall( mm( x, 8 ), mm( x, 12 ) );

    RouteDiffPair command = routeAcross();
    command.set_no_vias( true );
    BOOST_CHECK_NE( send<RouteDiffPairResponse>( command ).status(), RTS_OK );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 5 );

    // At the end of the way as at its start
    for( bool turned : { false, true } )
    {
        command = routeAcross();

        if( turned )
            command.mutable_start()->Swap( command.mutable_end() );

        auto begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit() );
        RouteDiffPairResponse response = send<RouteDiffPairResponse>( command );

        BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );
        BOOST_CHECK_EQUAL( response.via_count(), 4 );

        kiapi::common::commands::EndCommit end;
        *end.mutable_id() = begun.id();
        end.set_action( turned ? kiapi::common::commands::CMA_COMMIT : kiapi::common::commands::CMA_DROP );
        send<kiapi::common::commands::EndCommitResponse>( end );

        BOOST_CHECK_EQUAL( missing(), turned ? 0 : 2 );
    }
}


BOOST_AUTO_TEST_CASE( GoesOnFromPoints )
{
    RouteDiffPair command = routeAcross();
    command.mutable_end()->Clear();
    setPosition( command.mutable_end()->mutable_position(), mm( 15, 5 ) );

    // As one undo step of two requests, the second of which begins where the first has ended
    auto begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit() );

    RouteDiffPairResponse response = send<RouteDiffPairResponse>( command );

    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );
    BOOST_CHECK( !response.has_skew() );
    BOOST_CHECK( m_board->Tracks().empty() );

    command = routeAcross();
    command.mutable_start()->Clear();
    setPosition( command.mutable_start()->mutable_position(), mm( 15, 5 ) );
    response = send<RouteDiffPairResponse>( command );

    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );
    BOOST_CHECK( response.has_skew() );
    BOOST_CHECK_LT( response.uncoupled().value_nm(), pcbIUScale.mmToIU( 3 ) );

    kiapi::common::commands::EndCommit end;
    *end.mutable_id() = begun.id();
    end.set_action( kiapi::common::commands::CMA_COMMIT );
    send<kiapi::common::commands::EndCommitResponse>( end );

    BOOST_CHECK_EQUAL( missing(), 0 );
}


BOOST_AUTO_TEST_CASE( PassesWaypoints )
{
    RouteDiffPair command = routeAcross();
    RouteWaypoint* waypoint = command.add_waypoints();
    setPosition( waypoint->mutable_position(), mm( 12, 4 ) );
    waypoint->set_layer( kiapi::board::types::BL_B_Cu );
    waypoint = command.add_waypoints();
    setPosition( waypoint->mutable_position(), mm( 18, 15 ) );
    waypoint->set_layer( kiapi::board::types::BL_F_Cu );
    command.set_no_vias( true );

    RouteDiffPairResponse response = send<RouteDiffPairResponse>( command );

    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );
    BOOST_CHECK_EQUAL( response.via_count(), 4 );
    BOOST_CHECK_EQUAL( missing(), 0 );

    // The middle of each two vias
    VECTOR2I middle;

    for( const PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() == PCB_VIA_T )
            middle += track->GetPosition() / 4;
    }

    BOOST_CHECK_LT( ( middle - mm( 15, 9.5 ) ).EuclideanNorm(), pcbIUScale.mmToIU( 0.1 ) );
}


BOOST_AUTO_TEST_CASE( TellsTheLimits )
{
    setRules( "(rule pair (condition \"A.inDiffPair('*')\") (constraint diff_pair_uncoupled (max 0.1mm))"
              " (constraint skew (max 1mm) (within_diff_pairs)))" );

    // No way can keep to 0.1 mm: it is laid and told all the same
    RouteDiffPairResponse response = send<RouteDiffPairResponse>( routeAcross() );

    BOOST_CHECK_EQUAL( response.max_uncoupled().value_nm(), pcbIUScale.mmToIU( 0.1 ) );
    BOOST_CHECK_EQUAL( response.max_skew().value_nm(), pcbIUScale.mmToIU( 1 ) );
    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );
    BOOST_CHECK_GT( response.uncoupled().value_nm(), response.max_uncoupled().value_nm() );
    BOOST_CHECK( response.message().find( "design rules" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( KeepsAPlaneTogether )
{
    // Pads joined by nothing but a strip of fill right in the way
    addPads( mm( 15, 3 ), m_other, m_other );
    addPads( mm( 15, 17 ), m_other, m_other );

    ZONE* zone = new ZONE( m_board );
    zone->SetLayerSet( LSET( { F_Cu } ) );
    zone->SetNet( m_other );

    for( const VECTOR2I& corner : { mm( 13, 1 ), mm( 17, 1 ), mm( 17, 19 ), mm( 13, 19 ) } )
        zone->AppendCorner( corner, -1 );

    m_board->Add( zone );
    KI_TEST::FillZones( m_board );
    BOOST_REQUIRE_EQUAL( missing(), 2 );

    // Across it is the only way
    RouteDiffPair command = routeAcross();
    command.set_no_vias( true );
    setPosition( command.add_waypoints()->mutable_position(), mm( 15, 10 ) );

    RouteDiffPairResponse response = send<RouteDiffPairResponse>( command );

    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_CHECK_MESSAGE( response.message().find( "of X " ) != std::string::npos, response.message() );
    BOOST_CHECK_GT( response.judging_seconds(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 0 );
    BOOST_CHECK( !m_context->IsContentModified() );

    // Free to choose, it is laid somewhere else or not at all
    response = send<RouteDiffPairResponse>( routeAcross() );

    KI_TEST::FillZones( m_board );
    BOOST_CHECK_EQUAL( missing(), response.status() == RTS_OK ? 0 : 2 );
}


BOOST_AUTO_TEST_CASE( LeavesZonesToTheClient )
{
    ZONE* zone = new ZONE( m_board );
    zone->SetLayerSet( LSET( { F_Cu } ) );
    zone->SetNet( m_other );

    for( const VECTOR2I& corner : { mm( 13, 1 ), mm( 17, 1 ), mm( 17, 19 ), mm( 13, 19 ) } )
        zone->AppendCorner( corner, -1 );

    m_board->Add( zone );
    addPads( mm( 15, 3 ), m_other, m_other );
    addPads( mm( 15, 17 ), m_other, m_other );
    KI_TEST::FillZones( m_board );

    RouteDiffPair command = routeAcross();
    command.set_no_vias( true );
    setPosition( command.add_waypoints()->mutable_position(), mm( 15, 10 ) );

    // A fill that takes longer than the client has: told how long, and laid with that
    const auto     before = std::exchange( PLANE_CHECK::s_leastPerFill, std::chrono::milliseconds( 300 ) );
    const wxString asked = wxS( "allow max_seconds of " );
    command.set_max_seconds( 0.4 );
    RouteDiffPairResponse response = send<RouteDiffPairResponse>( command );
    PLANE_CHECK::s_leastPerFill = before;

    long           enough = 0;
    const wxString message = wxString::FromUTF8( response.message() );

    BOOST_CHECK_EQUAL( response.status(), RTS_BLOCKED );
    BOOST_REQUIRE_MESSAGE( message.Contains( asked ), message );
    message.Mid( message.Find( asked ) + asked.Length() ).BeforeFirst( ' ' ).ToLong( &enough );
    BOOST_CHECK_GE( enough, 5 );

    command.set_ignore_zones( true );
    response = send<RouteDiffPairResponse>( command );
    BOOST_CHECK_MESSAGE( response.status() == RTS_OK, response.DebugString() );
    BOOST_CHECK_EQUAL( response.judging_seconds(), 0 );
}


BOOST_AUTO_TEST_CASE( KeepsOutOfMaskOpenings )
{
    // Right in the way, and one that is there for the pads
    const std::pair<VECTOR2I, VECTOR2I> boxes[] = { { mm( 14, 6 ), mm( 16, 14 ) }, { mm( 4, 9 ), mm( 6, 11 ) } };

    for( const auto& [start, end] : boxes )
    {
        auto* opening = new PCB_SHAPE( m_board, SHAPE_T::RECTANGLE );
        opening->SetLayer( F_Mask );
        opening->SetStart( start );
        opening->SetEnd( end );
        opening->SetFilled( true );
        m_board->Add( opening );
    }

    RouteDiffPair command = routeAcross();
    command.set_no_vias( true );
    RouteDiffPairResponse response = send<RouteDiffPairResponse>( command );

    BOOST_REQUIRE_MESSAGE( response.status() == RTS_OK, response.DebugString() );

    const SHAPE_RECT box( boxes[0].first, boxes[0].second );

    for( const PCB_TRACK* track : m_board->Tracks() )
        BOOST_CHECK( !box.Collide( SEG( track->GetStart(), track->GetEnd() ), track->GetWidth() / 2 ) );
}


BOOST_AUTO_TEST_CASE( RefusesWhatIsNoPair )
{
    PAD*          lone = addPads( mm( 15, 15 ), m_other, m_other );
    RouteDiffPair command = routeAcross();

    command.mutable_end()->mutable_item()->set_value( lone->m_Uuid.AsStdString() );
    BOOST_CHECK( !handle( command ) );

    command.mutable_start()->mutable_item()->set_value( lone->m_Uuid.AsStdString() );
    BOOST_CHECK( !handle( command ) );

    // Two of the same net
    command = routeAcross();
    command.mutable_start()->mutable_partner()->set_value( m_end->m_Uuid.AsStdString() );
    BOOST_CHECK( !handle( command ) );

    command = routeAcross();
    command.mutable_end()->Clear();
    BOOST_CHECK( !handle( command ) );
    BOOST_CHECK( m_board->Tracks().empty() );
}


BOOST_AUTO_TEST_SUITE_END()
