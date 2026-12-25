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
#include <generators/pcb_tuning_pattern.h>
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

int mm( double aLength )
{
    return pcbIUScale.mmToIU( aLength );
}


/// 40 x 20 mm, two layers; nets are laid on it as straight tracks between two pads that end at x = 30 mm
struct LENGTH_FIXTURE
{
    LENGTH_FIXTURE()
    {
        m_settingsManager.LoadProject( "" );

        auto board = std::make_unique<BOARD>();
        m_board = board.get();
        m_board->SetProject( &m_settingsManager.Prj() );
        m_board->SetFileName( wxS( "length.kicad_pcb" ) );

        auto* outline = new PCB_SHAPE( m_board, SHAPE_T::RECTANGLE );
        outline->SetLayer( Edge_Cuts );
        outline->SetStart( VECTOR2I( 0, 0 ) );
        outline->SetEnd( VECTOR2I( mm( 40 ), mm( 20 ) ) );
        m_board->Add( outline );

        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( m_board, &bds );
        bds.m_DRCEngine->InitEngine( wxFileName() );

        m_context = std::make_shared<HEADLESS_PCB_CONTEXT>( std::move( board ), &m_settingsManager.Prj(), nullptr );
        m_handler = std::make_unique<API_HANDLER_PCB>( m_context );
    }

    PAD* addPad( NETINFO_ITEM* aNet, double aX, double aY )
    {
        FOOTPRINT* footprint = new FOOTPRINT( m_board );
        footprint->SetPosition( VECTOR2I( mm( aX ), mm( aY ) ) );

        PAD* pad = new PAD( footprint );
        pad->SetAttribute( PAD_ATTRIB::SMD );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( mm( 0.4 ), mm( 0.3 ) ) );
        pad->SetPosition( footprint->GetPosition() );
        pad->SetNet( aNet );
        footprint->Add( pad );
        m_board->Add( footprint );
        return pad;
    }

    PCB_TRACK* addTrack( NETINFO_ITEM* aNet, double aFrom, double aTo, double aY, PCB_LAYER_ID aLayer = F_Cu )
    {
        PCB_TRACK* track = new PCB_TRACK( m_board );
        track->SetStart( VECTOR2I( mm( aFrom ), mm( aY ) ) );
        track->SetEnd( VECTOR2I( mm( aTo ), mm( aY ) ) );
        track->SetWidth( mm( 0.15 ) );
        track->SetLayer( aLayer );
        track->SetNet( aNet );
        m_board->Add( track );
        return track;
    }

    /// Returns its track
    PCB_TRACK* addNet( const wxString& aName, double aLength, double aY )
    {
        NETINFO_ITEM* net = new NETINFO_ITEM( m_board, aName, ++m_netCount );
        m_board->Add( net );
        addPad( net, 30 - aLength, aY );
        addPad( net, 30, aY );
        return addTrack( net, 30 - aLength, 30, aY );
    }

    void setRules( const std::string& aRules )
    {
        wxFileName file( wxFileName::CreateTempFileName( wxS( "length" ) ) );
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

    kiapi::common::types::DocumentSpecifier document() const
    {
        kiapi::common::types::DocumentSpecifier spec;
        spec.set_type( kiapi::common::types::DocumentType::DOCTYPE_PCB );
        spec.set_board_filename( "length.kicad_pcb" );
        return spec;
    }

    NetLength lengthOf( const std::string& aNet )
    {
        GetNetLengths command;
        *command.mutable_board() = document();
        command.add_nets()->set_name( aNet );

        NetLengthsResponse response = send<NetLengthsResponse>( command );
        BOOST_REQUIRE_EQUAL( response.lengths_size(), 1 );
        return response.lengths( 0 );
    }

    MatchLengths matching( const std::vector<std::vector<std::string>>& aPaths ) const
    {
        MatchLengths command;
        *command.mutable_header()->mutable_document() = document();

        for( const std::vector<std::string>& nets : aPaths )
        {
            LengthPath* path = command.add_paths();

            for( const std::string& net : nets )
                path->add_nets()->set_name( net );
        }

        return command;
    }

    std::vector<PCB_TUNING_PATTERN*> patterns() const
    {
        std::vector<PCB_TUNING_PATTERN*> found;

        for( PCB_GENERATOR* generator : m_board->Generators() )
            found.push_back( dynamic_cast<PCB_TUNING_PATTERN*>( generator ) );

        return found;
    }

    SETTINGS_MANAGER                      m_settingsManager;
    BOARD*                                m_board;
    int                                   m_netCount = 0;
    std::shared_ptr<HEADLESS_PCB_CONTEXT> m_context;
    std::unique_ptr<API_HANDLER_PCB>      m_handler;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( ApiLength, LENGTH_FIXTURE )


BOOST_AUTO_TEST_CASE( TellsLengths )
{
    PCB_TRACK* track = addNet( wxS( "A" ), 10, 5 );
    addNet( wxS( "B" ), 12, 10 );
    setRules( "(rule bus (condition \"A.NetName == 'A'\") (constraint length (min 11mm)) (constraint skew (max 2mm)))" );
    m_board->BuildConnectivity();

    NetLength length = lengthOf( "A" );

    BOOST_CHECK_EQUAL( length.total().value_nm(), mm( 10 ) );
    BOOST_CHECK_EQUAL( length.pad_count(), 2 );
    BOOST_CHECK( length.connected() );
    BOOST_CHECK_EQUAL( length.allowed().min(), mm( 11 ) );
    BOOST_CHECK_EQUAL( length.max_skew().value_nm(), mm( 2 ) );
    BOOST_CHECK( !lengthOf( "B" ).has_max_skew() );

    // Inside the package, and only half of the track left
    for( PAD* pad : m_board->GetPads() )
    {
        if( pad->GetPosition() == track->GetStart() )
            pad->SetPadToDieLength( mm( 1.5 ) );
    }

    track->SetEnd( track->GetStart() + VECTOR2I( mm( 5 ), 0 ) );
    m_board->BuildConnectivity();
    length = lengthOf( "A" );

    BOOST_CHECK_EQUAL( length.pad_to_die().value_nm(), mm( 1.5 ) );
    BOOST_CHECK_EQUAL( length.tracks().value_nm(), mm( 5 ) );
    BOOST_CHECK_EQUAL( length.total().value_nm(), mm( 6.5 ) );
    BOOST_CHECK( !length.connected() );
    BOOST_CHECK( PNS::ROUTER::GetInstance() == nullptr );
}


BOOST_AUTO_TEST_CASE( KeepsToRulesFromPadToPad )
{
    addNet( wxS( "A" ), 20, 4 );
    addNet( wxS( "B" ), 17, 8 );

    for( FOOTPRINT* footprint : m_board->Footprints() )
        footprint->SetReference( footprint->GetPosition().x == mm( 30 ) ? wxS( "U2" ) : wxS( "U1" ) );

    setRules( "(rule bus (condition \"A.fromTo('U1', 'U2')\") (constraint length (min 15mm) (max 19mm)))" );
    m_board->BuildConnectivity();

    BOOST_CHECK_EQUAL( lengthOf( "A" ).allowed().max(), mm( 19 ) );

    // A is too long already, which is no reason to make B so, too
    MatchLengthsResponse response = send<MatchLengthsResponse>( matching( { { "A" }, { "B" } } ) );

    BOOST_CHECK_EQUAL( response.target().value_nm(), mm( 19 ) );
    BOOST_CHECK_EQUAL( response.paths( 0 ).status(), LMS_TOO_LONG );
    BOOST_CHECK_EQUAL( response.paths( 1 ).status(), LMS_TUNED );
    BOOST_CHECK_LE( lengthOf( "B" ).total().value_nm(), mm( 19 ) );
}


BOOST_AUTO_TEST_CASE( KeepsToHardLimits )
{
    addNet( wxS( "A" ), 20, 3 );
    addNet( wxS( "B" ), 17, 8 );
    addNet( wxS( "C" ), 17, 13 );
    setRules( "(rule least (condition \"A.NetName == 'A' || A.NetName == 'B'\") (constraint length (min 25mm) (max 30mm)))" );
    m_board->BuildConnectivity();

    // Not almost what the rule asks for
    MatchLengths         command = matching( { { "A" }, { "B" }, { "C" } } );
    MatchLengthsResponse response = send<MatchLengthsResponse>( command );

    BOOST_REQUIRE_MESSAGE( response.matched(), response.DebugString() );
    BOOST_CHECK_GE( lengthOf( "A" ).total().value_nm(), mm( 25 ) );
    BOOST_CHECK_GE( lengthOf( "B" ).total().value_nm(), mm( 25 ) );

    // Nor within the tolerance of a target, but against the rule
    command = matching( { { "A" }, { "B" }, { "C" } } );
    command.mutable_target()->set_value_nm( mm( 30.05 ) );
    response = send<MatchLengthsResponse>( command );

    BOOST_CHECK_LE( lengthOf( "A" ).total().value_nm(), mm( 30 ) );

    command.mutable_target()->set_value_nm( mm( 35 ) );
    response = send<MatchLengthsResponse>( command );

    BOOST_CHECK( !response.matched() );
    BOOST_CHECK_EQUAL( response.paths( 0 ).status(), LMS_OFF_LIMITS );
    BOOST_CHECK_LE( lengthOf( "A" ).total().value_nm(), mm( 30 ) );
}


BOOST_AUTO_TEST_CASE( MatchesToTheLongest )
{
    addNet( wxS( "A" ), 20, 4 );
    addNet( wxS( "B" ), 17, 8 );
    addNet( wxS( "C" ), 14, 12 );
    m_board->BuildConnectivity();

    MatchLengthsResponse response = send<MatchLengthsResponse>( matching( { { "A" }, { "B" }, { "C" } } ) );

    BOOST_REQUIRE_MESSAGE( response.matched(), response.DebugString() );
    BOOST_CHECK_EQUAL( response.target().value_nm(), mm( 20 ) );
    BOOST_CHECK_EQUAL( response.tolerance().value_nm(), mm( 0.1 ) );
    BOOST_CHECK_EQUAL( response.paths( 0 ).status(), LMS_WITHIN );
    BOOST_CHECK_EQUAL( response.paths( 1 ).status(), LMS_TUNED );
    BOOST_CHECK_EQUAL( response.paths( 2 ).status(), LMS_TUNED );
    BOOST_CHECK_EQUAL( response.paths( 2 ).before().value_nm(), mm( 14 ) );
    BOOST_CHECK_EQUAL( response.removed_items_size(), 2 );

    for( const char* net : { "A", "B", "C" } )
    {
        const NetLength length = lengthOf( net );

        BOOST_CHECK( length.connected() );
        BOOST_CHECK_LE( std::abs( length.total().value_nm() - mm( 20 ) ), mm( 0.1 ) );
    }

    // Patterns that can be edited, each with the meander it stands for
    BOOST_REQUIRE_EQUAL( patterns().size(), 2 );

    for( PCB_TUNING_PATTERN* pattern : patterns() )
    {
        BOOST_REQUIRE( pattern );
        BOOST_CHECK_GT( pattern->GetItems().size(), 4 );

        for( EDA_ITEM* item : pattern->GetItems() )
            BOOST_CHECK_EQUAL( static_cast<PCB_TRACK*>( item )->GetNetname(), pattern->GetLastNetName() );
    }

    // It is as asked for now
    response = send<MatchLengthsResponse>( matching( { { "A" }, { "B" }, { "C" } } ) );
    BOOST_CHECK( response.matched() );
    BOOST_CHECK_EQUAL( response.created_items_size(), 0 );
}


BOOST_AUTO_TEST_CASE( AddsUpNetsInARow )
{
    addNet( wxS( "A" ), 20, 4 );
    addNet( wxS( "B1" ), 8, 8 );
    addNet( wxS( "B2" ), 9, 12 );
    m_board->BuildConnectivity();

    MatchLengthsResponse response = send<MatchLengthsResponse>( matching( { { "A" }, { "B1", "B2" } } ) );

    BOOST_CHECK( response.matched() );
    BOOST_CHECK_EQUAL( response.paths( 1 ).before().value_nm(), mm( 17 ) );
    BOOST_CHECK_LE( std::abs( lengthOf( "B1" ).total().value_nm() + lengthOf( "B2" ).total().value_nm() - mm( 20 ) ),
                    mm( 0.1 ) );
}


BOOST_AUTO_TEST_CASE( LeavesWhatFindsNoRoom )
{
    addNet( wxS( "A" ), 20, 5 );
    addNet( wxS( "B" ), 16, 5.4 );
    addNet( wxS( "C" ), 20, 5.8 );
    addNet( wxS( "D" ), 16, 10 )->SetLocked( true );
    m_board->BuildConnectivity();

    MatchLengthsResponse response = send<MatchLengthsResponse>( matching( { { "A" }, { "B" }, { "C" }, { "D" } } ) );

    BOOST_CHECK( !response.matched() );
    BOOST_CHECK_EQUAL( response.paths( 1 ).status(), LMS_NO_ROOM );
    BOOST_CHECK_GT( response.paths( 1 ).obstacles_size(), 0 );
    BOOST_CHECK_EQUAL( response.paths( 3 ).status(), LMS_NO_ROOM );
    BOOST_CHECK( response.paths( 3 ).message().find( "locked" ) != std::string::npos );
    BOOST_CHECK_EQUAL( response.created_items_size(), 0 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 4 );
    BOOST_CHECK_EQUAL( lengthOf( "B" ).total().value_nm(), mm( 16 ) );
}


BOOST_AUTO_TEST_CASE( KeepsAPlaneTogether )
{
    // On one side of B is a strip of fill that joins two pads, on the other a track; C has room
    addNet( wxS( "A" ), 19, 2 );
    addNet( wxS( "B" ), 16, 8 );
    addNet( wxS( "W" ), 16, 8.7 );
    addNet( wxS( "C" ), 16, 16 );

    NETINFO_ITEM* ground = new NETINFO_ITEM( m_board, wxS( "GND" ), ++m_netCount );
    m_board->Add( ground );
    addPad( ground, 13, 7 );
    addPad( ground, 31, 7 );

    ZONE* zone = new ZONE( m_board );
    zone->SetLayerSet( LSET( { F_Cu } ) );
    zone->SetNet( ground );
    zone->SetMinThickness( mm( 0.2 ) );
    zone->SetPadConnection( ZONE_CONNECTION::FULL );

    for( const VECTOR2I& corner : { VECTOR2I( mm( 12.5 ), mm( 6.5 ) ), VECTOR2I( mm( 31.5 ), mm( 6.5 ) ),
                                    VECTOR2I( mm( 31.5 ), mm( 7.5 ) ), VECTOR2I( mm( 12.5 ), mm( 7.5 ) ) } )
    {
        zone->AppendCorner( corner, -1 );
    }

    m_board->Add( zone );
    KI_TEST::FillZones( m_board );
    m_board->BuildConnectivity();

    auto missing =
            [&]()
            {
                KI_TEST::FillZones( m_board );
                m_board->BuildConnectivity();
                return m_board->GetConnectivity()->GetUnconnectedCount( false );
            };

    BOOST_REQUIRE_EQUAL( missing(), 0 );

    // Wide ones, that reach over the edge of the strip
    MatchLengths command = matching( { { "A" }, { "B" }, { "C" } } );
    command.mutable_settings()->mutable_min_amplitude()->set_value_nm( mm( 1.2 ) );
    command.mutable_settings()->mutable_max_amplitude()->set_value_nm( mm( 2 ) );

    // Without time to judge it, nothing is laid
    const auto before = std::exchange( PLANE_CHECK::s_leastPerFill, std::chrono::milliseconds( 1500 ) );
    command.set_max_seconds( 1 );
    MatchLengthsResponse response = send<MatchLengthsResponse>( command );
    PLANE_CHECK::s_leastPerFill = before;

    BOOST_CHECK( !response.matched() );
    BOOST_CHECK_EQUAL( response.paths( 2 ).status(), LMS_NO_TIME );
    BOOST_CHECK_MESSAGE( response.message().find( "allow max_seconds of " ) != std::string::npos, response.message() );
    BOOST_CHECK( !m_context->IsContentModified() );

    command.clear_max_seconds();
    response = send<MatchLengthsResponse>( command );

    // What cuts it is left out, the others are matched all the same
    BOOST_TEST_MESSAGE( response.paths( 1 ).message() );
    BOOST_CHECK_EQUAL( response.paths( 1 ).status(), LMS_NO_ROOM );
    BOOST_CHECK_MESSAGE( response.paths( 1 ).message().find( "GND" ) != std::string::npos, response.DebugString() );
    BOOST_CHECK_EQUAL( response.paths( 2 ).status(), LMS_TUNED );
    BOOST_CHECK_GT( response.judging_seconds(), 0 );
    BOOST_CHECK_EQUAL( missing(), 0 );
}


BOOST_AUTO_TEST_CASE( MatchesInAnOpenCommit )
{
    addNet( wxS( "A" ), 20, 4 );
    addNet( wxS( "B" ), 16, 8 );
    m_board->BuildConnectivity();

    auto begun = send<kiapi::common::commands::BeginCommitResponse>( kiapi::common::commands::BeginCommit() );

    BOOST_CHECK( send<MatchLengthsResponse>( matching( { { "A" }, { "B" } } ) ).matched() );

    // Only the commit knows
    BOOST_CHECK_LE( std::abs( lengthOf( "B" ).total().value_nm() - mm( 20 ) ), mm( 0.1 ) );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 2 );

    kiapi::common::commands::EndCommit end;
    *end.mutable_id() = begun.id();
    end.set_action( kiapi::common::commands::CMA_DROP );
    send<kiapi::common::commands::EndCommitResponse>( end );

    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 2 );
    BOOST_CHECK( m_board->Generators().empty() );
    BOOST_CHECK_EQUAL( lengthOf( "B" ).total().value_nm(), mm( 16 ) );
}


BOOST_AUTO_TEST_CASE( RefusesWhatMakesNoSense )
{
    addNet( wxS( "A" ), 20, 4 );
    addNet( wxS( "B" ), 16, 8 );
    m_board->BuildConnectivity();

    BOOST_CHECK( !handle( matching( {} ) ) );
    BOOST_CHECK( !handle( matching( { { "A" }, {} } ) ) );
    BOOST_CHECK( !handle( matching( { { "A" }, { "nowhere" } } ) ) );
    BOOST_CHECK( !handle( matching( { { "A" }, { "" } } ) ) );
    BOOST_CHECK( !handle( matching( { { "A" }, { "B", "A" } } ) ) );

    MatchLengths command = matching( { { "A" }, { "B" } } );
    command.mutable_tolerance()->set_value_nm( -1 );
    BOOST_CHECK( !handle( command ) );

    command.clear_tolerance();
    command.mutable_target()->set_value_nm( mm( 18 ) );
    MatchLengthsResponse response = send<MatchLengthsResponse>( command );
    BOOST_CHECK_EQUAL( response.paths( 0 ).status(), LMS_TOO_LONG );
    BOOST_CHECK_EQUAL( response.paths( 1 ).status(), LMS_TUNED );
}


BOOST_AUTO_TEST_SUITE_END()
