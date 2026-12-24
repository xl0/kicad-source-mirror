/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <netinfo.h>
#include <pcb_marker.h>
#include <pcb_track.h>

#include <fstream>
#include <set>


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26240
BOOST_AUTO_TEST_CASE( DRCSkewAndViaCountMarkersListAllItems )
{
    BOARD          board;
    std::set<KIID> shortNetIds;

    NETINFO_ITEM* shortNet = new NETINFO_ITEM( &board, wxT( "short" ), 1 );
    NETINFO_ITEM* longNet = new NETINFO_ITEM( &board, wxT( "long" ), 2 );
    board.Add( shortNet );
    board.Add( longNet );

    auto mm = []( int aX, int aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    };

    auto addTrack = [&]( NETINFO_ITEM* aNet, const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        PCB_TRACK* track = new PCB_TRACK( &board );
        track->SetStart( aStart );
        track->SetEnd( aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetNet( aNet );
        board.Add( track );
        return track->m_Uuid;
    };

    for( int x : { 10, 20, 30, 40 } )
    {
        PCB_VIA* via = new PCB_VIA( &board );
        via->SetPosition( mm( x, 0 ) );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
        via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
        via->SetNet( shortNet );
        board.Add( via );

        shortNetIds.insert( via->m_Uuid );
        shortNetIds.insert( addTrack( shortNet, mm( x - 10, 0 ), mm( x, 0 ) ) );
    }

    addTrack( longNet, mm( 0, 10 ), mm( 80, 10 ) );
    board.BuildConnectivity();

    KI_TEST::SCOPED_TEMP_DIR tmpDir( wxS( "kicad_drc_length_marker_items" ) );
    wxString                 druPath = tmpDir.ChildPathStr( wxS( "rules.kicad_dru" ) );

    std::ofstream( druPath.fn_str() ) << "(version 1)\n"
                                         "(rule \"match\"\n"
                                         "    (constraint skew (max 1mm))\n"
                                         "    (constraint via_count (max 1)))\n";

    BOARD_DESIGN_SETTINGS& bds = board.GetDesignSettings();

    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &board, &bds );
    bds.m_DRCEngine->InitEngine( wxFileName( druPath ) );
    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& )
            {
                if( aItem->GetErrorCode() == DRCE_SKEW_OUT_OF_RANGE
                    || aItem->GetErrorCode() == DRCE_VIA_COUNT_OUT_OF_RANGE )
                {
                    board.Add( new PCB_MARKER( aItem, aPos, aLayer ) );
                }
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );

    auto checkMarkers = [&]( const std::vector<PCB_MARKER*>& aMarkers )
    {
        BOOST_CHECK_EQUAL( aMarkers.size(), 2 );

        for( PCB_MARKER* marker : aMarkers )
        {
            std::vector<KIID> ids = marker->GetRCItem()->GetIDs();
            BOOST_CHECK( std::set<KIID>( ids.begin(), ids.end() ) == shortNetIds );
        }
    };

    checkMarkers( board.Markers() );

    // A marker made from a saved exclusion must keep all items too, as the next DRC run matches it by them
    for( PCB_MARKER* marker : board.Markers() )
        marker->SetExcluded( true );

    board.RecordDRCExclusions();
    board.DeleteMARKERs();

    std::vector<PCB_MARKER*> reloaded = board.ResolveDRCExclusions( true );
    checkMarkers( reloaded );

    for( PCB_MARKER* marker : reloaded )
        delete marker;
}
