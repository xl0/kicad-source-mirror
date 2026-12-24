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
#include <pad.h>
#include <project/net_settings.h>
#include <settings/settings_manager.h>
#include <qa_utils/wx_utils/unit_test_utils.h>


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25630
BOOST_AUTO_TEST_CASE( NoConnectPadsGetNetclassOfPin )
{
    SETTINGS_MANAGER settingsManager;
    settingsManager.LoadProject( "" );

    BOARD board;
    board.SetProject( &settingsManager.Prj() );

    FOOTPRINT* footprint = new FOOTPRINT( &board );
    board.Add( footprint );

    const wxString mountNet = wxS( "unconnected-(J1-MountPin-PadMP)" );
    const wxString stackedNet = wxS( "unconnected-(J1-NC-Pad1)" );

    // The nets are those BOARD_NETLIST_UPDATER makes: pins 1 and 2 are stacked, SIG_1 is the net of pin 4
    const std::vector<std::pair<wxString, wxString>> pads = {
        { wxS( "MP" ), mountNet },
        { wxS( "MP" ), mountNet + wxS( "_1" ) },
        { wxS( "MP" ), mountNet + wxS( "_2" ) },
        { wxS( "1" ), stackedNet },
        { wxS( "2" ), stackedNet + wxS( "_1" ) },
        { wxS( "3" ), wxS( "SIG" ) },
        { wxS( "3" ), wxS( "SIG_2" ) },
        { wxS( "4" ), wxS( "SIG_1" ) }
    };

    for( const auto& [number, netName] : pads )
    {
        PAD* pad = new PAD( footprint );
        pad->SetNumber( number );
        pad->SetPinType( wxS( "passive+no_connect" ) );
        footprint->Add( pad );
        pad->SetNet( board.FindOrAddNet( netName ) );
    }

    std::shared_ptr<NET_SETTINGS> netSettings = board.GetDesignSettings().m_NetSettings;

    for( const wxString& name : { wxS( "Wide" ), wxS( "Other" ) } )
    {
        std::shared_ptr<NETCLASS> netclass = std::make_shared<NETCLASS>( name, false );
        netSettings->SetNetclass( name, netclass );
    }

    netSettings->SetNetclassLabelAssignment( mountNet, { wxS( "Wide" ) } );
    netSettings->SetNetclassPatternAssignment( mountNet + wxS( "_2" ), wxS( "Other" ) );
    netSettings->SetNetclassPatternAssignment( stackedNet, wxS( "Wide" ) );
    netSettings->SetNetclassLabelAssignment( wxS( "SIG" ), { wxS( "Wide" ) } );

    auto hasNetclass = [&]( const wxString& aNet, const wxString& aNetclass )
    {
        return board.FindNet( aNet )->GetNetClass()->ContainsNetclassWithName( aNetclass );
    };

    board.SynchronizeNetsAndNetClasses( false );
    BOOST_CHECK( hasNetclass( mountNet + wxS( "_1" ), wxS( "Wide" ) ) );
    BOOST_CHECK( hasNetclass( mountNet + wxS( "_2" ), wxS( "Wide" ) ) );
    BOOST_CHECK( hasNetclass( mountNet + wxS( "_2" ), wxS( "Other" ) ) );
    BOOST_CHECK( hasNetclass( stackedNet + wxS( "_1" ), wxS( "Wide" ) ) );
    BOOST_CHECK( hasNetclass( wxS( "SIG_2" ), wxS( "Wide" ) ) );
    BOOST_CHECK( !hasNetclass( wxS( "SIG_1" ), wxS( "Wide" ) ) );

    // A netclass taken away from the pin leaves all its pads
    netSettings->ClearNetclassLabelAssignments();
    board.SynchronizeNetsAndNetClasses( false );
    BOOST_CHECK( !hasNetclass( mountNet + wxS( "_1" ), wxS( "Wide" ) ) );
}
