/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/gpl-3.0.html
 * or you may search the http://www.gnu.org website for the version 3 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <board.h>
#include <board_design_settings.h>
#include <footprint.h>
#include <netclass.h>
#include <netinfo.h>
#include <netlist_reader/board_netlist_updater.h>
#include <netlist_reader/pcb_netlist.h>
#include <pad.h>
#include <project.h>
#include <project/net_settings.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>


namespace
{

struct NO_CONNECT_NETCLASS_FIXTURE
{
    NO_CONNECT_NETCLASS_FIXTURE()
    {
        m_settingsManager.LoadProject( "" );
        m_board = std::make_unique<BOARD>();
        m_board->SetProject( &m_settingsManager.Prj() );

        m_toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        m_toolMgr.RegisterTool( new KI_TEST::DUMMY_TOOL() );

        m_netSettings = m_board->GetDesignSettings().m_NetSettings;

        for( const wxString& name : { wxS( "Wide" ), wxS( "Other" ) } )
        {
            std::shared_ptr<NETCLASS> netclass = std::make_shared<NETCLASS>( name, false );
            m_netSettings->SetNetclass( name, netclass );
        }

        m_footprint = new FOOTPRINT( m_board.get() );
        m_footprint->SetReference( wxS( "J1" ) );
        BOOST_REQUIRE_EQUAL( m_fpid.Parse( wxS( "TestLib:Conn" ) ), -1 );
        m_footprint->SetFPID( m_fpid );
        m_board->Add( m_footprint );
    }

    void addPads( const wxString& aNumber, int aCount )
    {
        for( int ii = 0; ii < aCount; ++ii )
        {
            PAD* pad = new PAD( m_footprint );
            pad->SetNumber( aNumber );
            m_footprint->Add( pad, ADD_MODE::APPEND );
        }
    }

    /// Update the board from a netlist with these no-connect pins, given as pad number and net name.
    void update( const std::vector<std::pair<wxString, wxString>>& aPins )
    {
        COMPONENT* component = new COMPONENT( m_fpid, wxS( "J1" ), wxS( "J1" ), KIID_PATH(),
                                              std::vector<KIID>{ KIID() } );

        for( const auto& [number, net] : aPins )
            component->AddNet( number, net, wxS( "Pin" ), wxS( "passive+no_connect" ) );

        NETLIST netlist;
        netlist.AddComponent( component );

        BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
        updater.SetIsDryRun( false );
        updater.SetLookupByTimestamp( false );
        updater.SetReplaceFootprints( false );
        updater.SetDeleteUnusedFootprints( false );
        BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );
    }

    void checkNet( const wxString& aNet, const std::set<wxString>& aNetclasses )
    {
        BOOST_TEST_CONTEXT( aNet )
        {
            NETINFO_ITEM* net = m_board->FindNet( aNet );
            BOOST_REQUIRE( net );

            for( const wxString& name : { wxS( "Wide" ), wxS( "Other" ) } )
            {
                BOOST_CHECK_EQUAL( net->GetNetClass()->ContainsNetclassWithName( name ),
                                   aNetclasses.contains( name ) );
            }
        }
    }

    SETTINGS_MANAGER              m_settingsManager;
    std::unique_ptr<BOARD>        m_board;
    TOOL_MANAGER                  m_toolMgr;
    std::shared_ptr<NET_SETTINGS> m_netSettings;
    LIB_ID                        m_fpid;
    FOOTPRINT*                    m_footprint = nullptr;
};

} // namespace


// https://gitlab.com/kicad/code/kicad/-/issues/25630
BOOST_FIXTURE_TEST_SUITE( BoardNetlistUpdaterNoConnectNetclass, NO_CONNECT_NETCLASS_FIXTURE )


BOOST_AUTO_TEST_CASE( SchematicNetclassReachesAllPads )
{
    const wxString net = wxS( "unconnected-(J1-MountPin-PadMP)" );

    addPads( wxS( "MP" ), 3 );
    m_netSettings->SetNetclassLabelAssignment( net, { wxS( "Wide" ) } );
    m_netSettings->SetNetclassPatternAssignment( net + wxS( "_2" ), wxS( "Other" ) );
    update( { { wxS( "MP" ), net } } );

    checkNet( net, { wxS( "Wide" ) } );
    checkNet( net + wxS( "_1" ), { wxS( "Wide" ) } );

    // The net keeps what is assigned to its own name
    checkNet( net + wxS( "_2" ), { wxS( "Wide" ), wxS( "Other" ) } );

    // The board's nets must not leak into the assignments saved with the project
    BOOST_CHECK_EQUAL( m_netSettings->GetNetclassLabelAssignments().size(), 1 );

    // A netclass taken away from the pin leaves all its pads
    m_netSettings->ClearNetclassLabelAssignments();
    m_board->SynchronizeNetsAndNetClasses( false );
    checkNet( net, {} );
    checkNet( net + wxS( "_1" ), {} );
}


BOOST_AUTO_TEST_CASE( PatternForSchematicNetReachesAllPads )
{
    const wxString net = wxS( "unconnected-(J1-MountPin-PadMP)" );

    addPads( wxS( "MP" ), 2 );
    m_netSettings->SetNetclassPatternAssignment( net, wxS( "Wide" ) );
    update( { { wxS( "MP" ), net } } );

    checkNet( net, { wxS( "Wide" ) } );
    checkNet( net + wxS( "_1" ), { wxS( "Wide" ) } );
}


BOOST_AUTO_TEST_CASE( StackedPins )
{
    const wxString net = wxS( "unconnected-(J1-NC-Pad1)" );

    addPads( wxS( "1" ), 1 );
    addPads( wxS( "2" ), 1 );
    m_netSettings->SetNetclassLabelAssignment( net, { wxS( "Wide" ) } );
    update( { { wxS( "1" ), net }, { wxS( "2" ), net } } );

    checkNet( net, { wxS( "Wide" ) } );
    checkNet( net + wxS( "_1" ), { wxS( "Wide" ) } );
}


// SIG_1 is a schematic net here, SIG_2 is the net of the second pad of SIG
BOOST_AUTO_TEST_CASE( NamedNets )
{
    addPads( wxS( "1" ), 2 );
    addPads( wxS( "2" ), 1 );

    const std::vector<wxString> padNets = { wxS( "SIG" ), wxS( "SIG_2" ), wxS( "SIG_1" ) };

    for( size_t ii = 0; ii < padNets.size(); ++ii )
    {
        NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), padNets[ii] );
        m_board->Add( net );
        m_footprint->Pads()[ii]->SetPinType( wxS( "passive+no_connect" ) );
        m_footprint->Pads()[ii]->SetNet( net );
    }

    m_netSettings->SetNetclassLabelAssignment( wxS( "SIG" ), { wxS( "Wide" ) } );
    m_board->SynchronizeNetsAndNetClasses( false );

    checkNet( wxS( "SIG" ), { wxS( "Wide" ) } );
    checkNet( wxS( "SIG_1" ), {} );
    checkNet( wxS( "SIG_2" ), { wxS( "Wide" ) } );
}


BOOST_AUTO_TEST_SUITE_END()
