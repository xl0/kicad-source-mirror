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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file
 * Copper keeps a net when a netlist update renames the net it was on.
 */

#include <board.h>
#include <footprint.h>
#include <netinfo.h>
#include <netlist_reader/board_netlist_updater.h>
#include <netlist_reader/pcb_netlist.h>
#include <pad.h>
#include <pcb_track.h>
#include <project.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <zone.h>
#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>


namespace
{

/// A row of one-pad parts R1, R2... on net /OLD, 5 mm apart, joined by one track per gap
struct COPPER_NETS_FIXTURE
{
    COPPER_NETS_FIXTURE()
    {
        m_settingsManager.LoadProject( "" );
        m_board = std::make_unique<BOARD>();
        m_board->SetProject( &m_settingsManager.Prj() );
        m_toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        m_toolMgr.RegisterTool( new KI_TEST::DUMMY_TOOL() );

        m_old = new NETINFO_ITEM( m_board.get(), wxS( "/OLD" ) );
        m_board->Add( m_old );

        for( int ii = 0; ii < PARTS; ii++ )
        {
            FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
            fp->SetReference( wxString::Format( wxS( "R%d" ), ii + 1 ) );
            fp->SetFPID( LIB_ID( wxS( "TestLib" ), wxS( "R" ) ) );

            PAD* pad = new PAD( fp );
            pad->SetNumber( wxS( "1" ) );
            pad->SetAttribute( PAD_ATTRIB::SMD );
            pad->SetLayerSet( LSET( { F_Cu } ) );
            pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( mm( 1 ), mm( 1 ) ) );
            fp->Add( pad );
            fp->SetPosition( VECTOR2I( mm( 5 * ii ), 0 ) );
            m_board->Add( fp );
            pad->SetNet( m_old );
        }

        for( int ii = 0; ii + 1 < PARTS; ii++ )
        {
            PCB_TRACK* track = new PCB_TRACK( m_board.get() );
            track->SetStart( VECTOR2I( mm( 5 * ii ), 0 ) );
            track->SetEnd( VECTOR2I( mm( 5 * ( ii + 1 ) ), 0 ) );
            track->SetWidth( mm( 0.2 ) );
            track->SetLayer( F_Cu );
            m_board->Add( track );
            track->SetNet( m_old );
        }

        m_loose = new PCB_TRACK( m_board.get() );
        m_loose->SetStart( VECTOR2I( 0, mm( 20 ) ) );
        m_loose->SetEnd( VECTOR2I( mm( 5 ), mm( 20 ) ) );
        m_loose->SetWidth( mm( 0.2 ) );
        m_loose->SetLayer( F_Cu );
        m_board->Add( m_loose );
        m_loose->SetNet( m_old );

        PCB_VIA* via = new PCB_VIA( m_board.get() );
        via->SetPosition( VECTOR2I( mm( 5 ), 0 ) );
        via->SetWidth( PADSTACK::ALL_LAYERS, mm( 0.6 ) );
        via->SetDrill( mm( 0.3 ) );
        m_board->Add( via );
        via->SetNet( m_old );
    }

    static int mm( double aMm ) { return pcbIUScale.mmToIU( aMm ); }

    /// Update the board from a netlist with these nets of R1.1, R2.1...
    void update( const std::vector<wxString>& aNets, bool aDryRun = false )
    {
        BOOST_REQUIRE_EQUAL( aNets.size(), PARTS );
        m_board->BuildConnectivity();

        NETLIST netlist;

        for( int ii = 0; ii < PARTS; ii++ )
        {
            const wxString ref = wxString::Format( wxS( "R%d" ), ii + 1 );
            COMPONENT*     component = new COMPONENT( LIB_ID( wxS( "TestLib" ), wxS( "R" ) ), ref, ref, KIID_PATH(),
                                                      std::vector<KIID>{ KIID() } );
            component->AddNet( wxS( "1" ), aNets[ii], wxEmptyString, wxS( "passive" ) );
            netlist.AddComponent( component );
        }

        BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
        updater.SetIsDryRun( aDryRun );
        updater.SetLookupByTimestamp( false );
        updater.SetReplaceFootprints( false );
        updater.SetDeleteUnusedFootprints( false );
        BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );
    }

    void checkTracks( const wxString& aNet )
    {
        for( const PCB_TRACK* track : m_board->Tracks() )
            BOOST_CHECK_EQUAL( track->GetNetname(), aNet );
    }

    static constexpr int   PARTS = 4;
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    TOOL_MANAGER           m_toolMgr;
    NETINFO_ITEM*          m_old = nullptr;
    PCB_TRACK*             m_loose = nullptr;   ///< A track that touches no pad
};

} // namespace


BOOST_AUTO_TEST_SUITE( BoardNetlistUpdaterCopperNets )


BOOST_FIXTURE_TEST_CASE( RenamedNetTakesItsCopperAlong, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ) } );

    checkTracks( wxS( "/NEW" ) );
    BOOST_CHECK( !m_board->FindNet( wxS( "/OLD" ) ) );
}


// The last pad goes to another new net: its wrong connection is the DRC's business, and the rest of
// the copper must not end without a net
BOOST_FIXTURE_TEST_CASE( RenamedNetWithOnePadMovedElsewhere, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) } );

    checkTracks( wxS( "/NEW" ) );
}


// As above, but to a net that is on the board already, which used to take over the copper
BOOST_FIXTURE_TEST_CASE( RenamedNetWithOnePadMovedToExistingNet, COPPER_NETS_FIXTURE )
{
    m_board->Add( new NETINFO_ITEM( m_board.get(), wxS( "/PRESENT" ) ) );

    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/PRESENT" ) } );

    checkTracks( wxS( "/NEW" ) );
}


BOOST_FIXTURE_TEST_CASE( KeptNetKeepsItsCopper, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/OLD" ), wxS( "/OLD" ), wxS( "/OLD" ), wxS( "/OTHER" ) } );

    checkTracks( wxS( "/OLD" ) );
}


BOOST_FIXTURE_TEST_CASE( RenamedNetTakesZoneByMostOfItsPads, COPPER_NETS_FIXTURE )
{
    ZONE* zone = new ZONE( m_board.get() );
    zone->SetLayer( F_Cu );
    zone->AppendCorner( VECTOR2I( mm( -2 ), mm( -2 ) ), -1 );
    zone->AppendCorner( VECTOR2I( mm( 20 ), mm( -2 ) ), -1 );
    zone->AppendCorner( VECTOR2I( mm( 20 ), mm( 2 ) ), -1 );
    zone->AppendCorner( VECTOR2I( mm( -2 ), mm( 2 ) ), -1 );
    m_board->Add( zone );
    zone->SetNet( m_old );

    update( { wxS( "/A_OTHER" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ) } );

    BOOST_CHECK_EQUAL( zone->GetNetname(), wxS( "/NEW" ) );
}


BOOST_FIXTURE_TEST_CASE( DryRunLeavesTheCopper, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) }, true );

    checkTracks( wxS( "/OLD" ) );
    BOOST_CHECK( m_loose->GetNet() == m_old );
}


BOOST_AUTO_TEST_SUITE_END()
