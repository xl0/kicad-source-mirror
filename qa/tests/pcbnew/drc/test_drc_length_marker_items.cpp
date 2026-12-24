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

/**
 * @file test_drc_length_marker_items.cpp
 *
 * Skew and via count markers must list every item of the offending net.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26240
 */

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <base_units.h>
#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <netinfo.h>
#include <pcb_marker.h>
#include <pcb_track.h>

#include <fstream>
#include <set>


namespace
{

struct LENGTH_MARKER_FIXTURE
{
    LENGTH_MARKER_FIXTURE()
    {
        NETINFO_ITEM* shortNet = new NETINFO_ITEM( &m_board, wxT( "short" ), 1 );
        NETINFO_ITEM* longNet = new NETINFO_ITEM( &m_board, wxT( "long" ), 2 );
        m_board.Add( shortNet );
        m_board.Add( longNet );

        // "short" is 50 mm in five segments, with two vias; "long" is a single 80 mm segment
        for( int ii = 0; ii < 5; ++ii )
            m_shortNetIds.insert( addTrack( shortNet, ii * 10, ( ii + 1 ) * 10, 0, ii == 2 ? B_Cu : F_Cu ) );

        m_shortNetIds.insert( addVia( shortNet, 20 ) );
        m_shortNetIds.insert( addVia( shortNet, 30 ) );
        addTrack( longNet, 0, 80, 10, F_Cu );

        m_board.BuildConnectivity();
    }

    static VECTOR2I mmPoint( int aX, int aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    }

    KIID addTrack( NETINFO_ITEM* aNet, int aStartX, int aEndX, int aY, PCB_LAYER_ID aLayer )
    {
        PCB_TRACK* track = new PCB_TRACK( &m_board );
        track->SetLayer( aLayer );
        track->SetStart( mmPoint( aStartX, aY ) );
        track->SetEnd( mmPoint( aEndX, aY ) );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetNet( aNet );
        m_board.Add( track );
        return track->m_Uuid;
    }

    KIID addVia( NETINFO_ITEM* aNet, int aX )
    {
        PCB_VIA* via = new PCB_VIA( &m_board );
        via->SetPosition( mmPoint( aX, 0 ) );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
        via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
        via->SetLayerPair( F_Cu, B_Cu );
        via->SetNet( aNet );
        m_board.Add( via );
        return via->m_Uuid;
    }

    /// Run DRC and add a marker to the board for each violation of the given type.
    void runDrc( int aErrorCode )
    {
        KI_TEST::SCOPED_TEMP_DIR tmpDir( wxS( "kicad_drc_length_marker_items" ) );
        std::filesystem::path    druPath = tmpDir.Path() / "rules.kicad_dru";

        {
            std::ofstream druOut( druPath );
            druOut << "(version 1)\n"
                      "(rule \"match\"\n"
                      "    (constraint skew (max 1mm))\n"
                      "    (constraint via_count (max 1)))\n";
        }

        BOARD_DESIGN_SETTINGS& bds = m_board.GetDesignSettings();

        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &m_board, &bds );
        bds.m_DRCEngine->InitEngine( wxFileName( wxString( druPath.string() ) ) );
        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& )
                {
                    if( aItem->GetErrorCode() == aErrorCode )
                        m_board.Add( new PCB_MARKER( aItem, aPos, aLayer ) );
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );
        bds.m_DRCEngine->ClearViolationHandler();
    }

    BOARD          m_board;
    std::set<KIID> m_shortNetIds;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( DrcLengthMarkerItems, LENGTH_MARKER_FIXTURE )


BOOST_AUTO_TEST_CASE( MarkersListAllItems )
{
    for( int errorCode : { DRCE_SKEW_OUT_OF_RANGE, DRCE_VIA_COUNT_OUT_OF_RANGE } )
    {
        BOOST_TEST_CONTEXT( "error code " << errorCode )
        {
            m_board.DeleteMARKERs();
            runDrc( errorCode );
            BOOST_REQUIRE_EQUAL( m_board.Markers().size(), 1 );

            std::vector<KIID> ids = m_board.Markers().front()->GetRCItem()->GetIDs();

            BOOST_CHECK_EQUAL( ids.size(), m_shortNetIds.size() );
            BOOST_CHECK( std::set<KIID>( ids.begin(), ids.end() ) == m_shortNetIds );
        }
    }
}


// Exclusions are matched by the items of the marker, so a marker recreated from a saved exclusion
// must keep all of them. Otherwise the exclusion is lost by the next DRC run.
BOOST_AUTO_TEST_CASE( ExclusionSurvivesReload )
{
    for( int errorCode : { DRCE_SKEW_OUT_OF_RANGE, DRCE_VIA_COUNT_OUT_OF_RANGE } )
    {
        BOOST_TEST_CONTEXT( "error code " << errorCode )
        {
            m_board.DeleteMARKERs();
            runDrc( errorCode );
            BOOST_REQUIRE_EQUAL( m_board.Markers().size(), 1 );

            m_board.Markers().front()->SetExcluded( true );
            m_board.RecordDRCExclusions();
            m_board.DeleteMARKERs();

            // As on loading the board
            for( PCB_MARKER* marker : m_board.ResolveDRCExclusions( true ) )
                m_board.Add( marker );

            BOOST_REQUIRE_EQUAL( m_board.Markers().size(), 1 );

            // As on running DRC
            m_board.RecordDRCExclusions();
            m_board.DeleteMARKERs();
            runDrc( errorCode );
            m_board.ResolveDRCExclusions( false );

            BOOST_REQUIRE_EQUAL( m_board.Markers().size(), 1 );
            BOOST_CHECK( m_board.Markers().front()->IsExcluded() );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
