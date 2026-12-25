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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/from_to_cache.h>
#include <core/profile.h>
#include <drc/drc_engine.h>
#include <pad.h>
#include <pcb_track.h>
#include <pcb_marker.h>
#include <footprint.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <length_delay_calculation/length_delay_calculation.h>
#include <length_delay_calculation/length_delay_calculation_item.h>
#include <netinfo.h>
#include <settings/settings_manager.h>

#include <set>


namespace
{
struct DRC_REGRESSION_TEST_FIXTURE
{
    DRC_REGRESSION_TEST_FIXTURE() {}

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};
} // namespace


BOOST_FIXTURE_TEST_CASE( DRCLengths, DRC_REGRESSION_TEST_FIXTURE )
{
    // Check for minimum copper connection errors

    std::vector<std::pair<wxString, int>> tests = {
        { "length_calculations", 0 },
        { "time_calculations", 0 }, // Pair is skewed 4.45ps, which the CLASS7 rule asks for
        { "issue22536", 0 },        // Via electrical span calculation (GitLab #22536)
        { "via_off_center", 0 }     // Off-center VIA endpoints should not affect length calculation
    };

    for( const std::pair<wxString, int>& test : tests )
    {
        KI_TEST::LoadBoard( m_settingsManager, test.first, m_board );
        KI_TEST::FillZones( m_board.get() );

        std::vector<DRC_ITEM>  violations;
        BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

        // Disable DRC tests not useful or not handled in this testcase
        bds.m_DRCSeverities[DRCE_INVALID_OUTLINE] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_UNCONNECTED_ITEMS] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_COPPER_SLIVER] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_STARVED_THERMAL] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_DRILL_OUT_OF_RANGE] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_VIA_DIAMETER] = SEVERITY::RPT_SEVERITY_IGNORE;
        // These DRC tests are not useful and do not work because they need a footprint library
        // associated to the board
        bds.m_DRCSeverities[DRCE_LIB_FOOTPRINT_ISSUES] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_LIB_FOOTPRINT_MISMATCH] = SEVERITY::RPT_SEVERITY_IGNORE;
        bds.m_DRCSeverities[DRCE_DANGLING_VIA] = SEVERITY::RPT_SEVERITY_IGNORE;

        // Ensure that our desired error is fired
        bds.m_DRCSeverities[DRCE_LENGTH_OUT_OF_RANGE] = SEVERITY::RPT_SEVERITY_ERROR;

        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& aPathGenerator )
                {
                    if( bds.GetSeverity( aItem->GetErrorCode() ) == SEVERITY::RPT_SEVERITY_ERROR )
                        violations.push_back( *aItem );
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

        if( violations.size() == test.second )
        {
            BOOST_CHECK_EQUAL( 1, 1 ); // quiet "did not check any assertions" warning
            BOOST_TEST_MESSAGE( wxString::Format( "DRC lengths: %s, passed", test.first ) );
        }
        else
        {
            UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

            wxString report;
            BOARD_RC_ITEM_RESOLVER resolver( *m_board );

            for( const DRC_ITEM& item : violations )
                report += item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver );

            BOOST_ERROR( wxString::Format( "DRC lengths: %s\n"
                                           "%d violations found (expected %d)\n"
                                           "%s",
                                           test.first,
                                           (int) violations.size(),
                                           test.second,
                                           report ) );
        }
    }
}


// Test that via electrical span is calculated from trace connections, not physical via span.
// GitLab issue #22536: TH vias near TH connector pads should use the electrical span
// (layers where traces connect) rather than spanning to layers where TH pads exist.
BOOST_FIXTURE_TEST_CASE( ViaElectricalSpan, DRC_REGRESSION_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "issue22536", m_board );

    LENGTH_DELAY_CALCULATION lengthCalc( m_board.get() );

    // Find vias on Net 3 (Net-(J1-Pin_3)) which has:
    // - TH vias with physical span F.Cu to B.Cu
    // - Traces on F.Cu and In1.Cu only
    // The electrical span should be F.Cu to In1.Cu, not F.Cu to B.Cu
    NETINFO_ITEM* net3 = m_board->FindNet( "Net-(J1-Pin_3)" );
    BOOST_REQUIRE( net3 != nullptr );

    int viaCount = 0;

    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->Type() != PCB_VIA_T )
            continue;

        if( track->GetNetCode() != net3->GetNetCode() )
            continue;

        PCB_VIA* via = static_cast<PCB_VIA*>( track );

        // Verify the via is physically a TH via spanning F.Cu to B.Cu
        BOOST_CHECK_EQUAL( via->TopLayer(), F_Cu );
        BOOST_CHECK_EQUAL( via->BottomLayer(), B_Cu );

        // Calculate the electrical span using CalculateViaLayers
        LENGTH_DELAY_CALCULATION_ITEM item = lengthCalc.GetLengthCalculationItem( via );
        auto [startLayer, endLayer] = item.GetLayers();

        // The electrical span should be F.Cu to In1.Cu (where traces connect),
        // not F.Cu to B.Cu (the physical via span)
        BOOST_CHECK_EQUAL( startLayer, F_Cu );
        BOOST_CHECK_EQUAL( endLayer, In1_Cu );

        viaCount++;
    }

    BOOST_CHECK_EQUAL( viaCount, 2 ); // Net 3 has 2 vias
}


// vme-wren's DDR4 copper loops at IC5 pad stubs and meander bends, so from-to paths must take the
// same route, along the track centrelines, whatever the address order of the connectivity items
BOOST_FIXTURE_TEST_CASE( FromToPathIgnoresConnectivityOrder, DRC_REGRESSION_TEST_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "vme-wren", m_board );

    const std::vector<std::pair<wxString, wxString>> fromTos = { { wxT( "IC13-*" ), wxT( "IC5-*" ) },
                                                                 { wxT( "IC14-*" ), wxT( "IC13-*" ) },
                                                                 { wxT( "IC14-*" ), wxT( "IC5-*" ) } };
    const std::vector<KIID> stubs = { KIID( "a3d802ab-9f62-4af9-bede-c434ed3c8a04" ),
                                      KIID( "8f7b701b-882b-4d7a-8bce-ee260d8cda20" ),
                                      KIID( "ae779f5e-ce97-494b-bcb4-6e638e9502e3" ) };

    // Track centrelines plus via heights. Skipping bridged short tracks loses up to 0.8 mm.
    const std::vector<std::pair<wxString, double>> expectedMm = { { wxT( "/DDR4-PS.A3" ), 17.9532 },
                                                                  { wxT( "/DDR4-PS.BA1" ), 17.6903 },
                                                                  { wxT( "/DDR4-PS.A13" ), 18.1286 },
                                                                  { wxT( "/DDR4-PS.A7" ), 19.1495 } };

    constexpr PATH_OPTIMISATIONS opts = {
        .OptimiseVias = true, .MergeTracks = true, .OptimiseTracesInPads = true, .InferViaInPad = false
    };

    std::shared_ptr<CONNECTIVITY_DATA> connectivity = m_board->GetConnectivity();
    LENGTH_DELAY_CALCULATION*          calc = m_board->GetLengthCalculation();
    std::vector<std::set<KIID>>        firstPaths;

    for( int pass = 0; pass < 6; ++pass )
    {
        // Each build reallocates the connectivity items, reordering their connections
        connectivity->Build( m_board.get() );

        std::shared_ptr<FROM_TO_CACHE> ftCache = connectivity->GetFromToCache();
        ftCache->Rebuild( m_board.get() );

        std::vector<std::set<KIID>> paths( fromTos.size() );

        for( PCB_TRACK* track : m_board->Tracks() )
        {
            for( size_t ii = 0; ii < fromTos.size(); ++ii )
            {
                if( ftCache->IsOnFromToPath( track, fromTos[ii].first, fromTos[ii].second ) )
                    paths[ii].insert( track->m_Uuid );
            }
        }

        if( pass == 0 )
            firstPaths = paths;

        for( size_t ii = 0; ii < fromTos.size(); ++ii )
        {
            BOOST_CHECK_MESSAGE( paths[ii] == firstPaths[ii], fromTos[ii].first.ToStdString() << " to "
                                                                      << fromTos[ii].second.ToStdString()
                                                                      << " changed on pass " << pass );
        }

        for( const auto& [netName, mm] : expectedMm )
        {
            NETINFO_ITEM* net = m_board->FindNet( netName );
            BOOST_REQUIRE( net );

            std::vector<LENGTH_DELAY_CALCULATION_ITEM> items;

            for( BOARD_CONNECTED_ITEM* item : connectivity->GetNetItems( net->GetNetCode(), { PCB_TRACE_T, PCB_ARC_T,
                                                                                              PCB_VIA_T, PCB_PAD_T } ) )
            {
                if( ftCache->IsOnFromToPath( item, wxT( "IC13-*" ), wxT( "IC5-*" ) ) )
                    items.emplace_back( calc->GetLengthCalculationItem( item ) );
            }

            double length = pcbIUScale.IUTomm( calc->CalculateLength( items, opts, nullptr, nullptr ) );

            BOOST_CHECK_MESSAGE( std::abs( length - mm ) < 0.003,
                                 netName.ToStdString() << " is " << length << " mm on pass " << pass );
        }
    }

    // The tracks end inside the IC5 pads, and the stubs lead on to the pad centres
    for( const std::set<KIID>& path : firstPaths )
        BOOST_CHECK( !path.empty() );

    for( const KIID& stub : stubs )
        BOOST_CHECK_MESSAGE( firstPaths[0].count( stub ), "stub " << stub.AsStdString() << " is not on its path" );
}


// Short pieces of track are bridged by the width of their neighbours, but they are part of the routed length.
// A track that leads on from a mid-line pad is not, even if it runs over the pad centre and the incoming one does not.
//
// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24652
BOOST_AUTO_TEST_CASE( FromToPathKeepsShortTracks )
{
    BOARD board;

    NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "A" ), 1 );
    board.Add( net );

    auto mm = []( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    };

    auto addPad = [&]( const wxString& aRef, const VECTOR2I& aPos )
    {
        FOOTPRINT* footprint = new FOOTPRINT( &board );
        footprint->SetReference( aRef );
        footprint->SetPosition( aPos );

        PAD* pad = new PAD( footprint );
        pad->SetNumber( wxT( "1" ) );
        pad->SetAttribute( PAD_ATTRIB::SMD );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
        pad->SetSize( PADSTACK::ALL_LAYERS, mm( 0.6, 0.6 ) );
        pad->SetPosition( aPos );
        pad->SetNet( net );
        footprint->Add( pad );
        board.Add( footprint );
    };

    auto addTrack = [&]( PCB_TRACK* aTrack, const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        aTrack->SetStart( aStart );
        aTrack->SetEnd( aEnd );
        aTrack->SetWidth( mm( 0.1, 0 ).x );
        aTrack->SetLayer( F_Cu );
        aTrack->SetNet( net );
        board.Add( aTrack );
    };

    addPad( wxT( "R1" ), mm( 0, 0 ) );
    addPad( wxT( "R2" ), mm( 5.05, 5 ) );
    addPad( wxT( "R3" ), mm( 5.05, 10 ) );

    // A stub in the first pad, a short segment and a short arc between long tracks
    addTrack( new PCB_TRACK( &board ), mm( 0, 0 ), mm( 0.05, 0.05 ) );
    addTrack( new PCB_TRACK( &board ), mm( 0.05, 0.05 ), mm( 3, 0.05 ) );
    addTrack( new PCB_TRACK( &board ), mm( 3, 0.05 ), mm( 3.03, 0.08 ) );
    addTrack( new PCB_TRACK( &board ), mm( 3.03, 0.08 ), mm( 5, 0.08 ) );

    PCB_ARC* arc = new PCB_ARC( &board );
    arc->SetMid( mm( 5.035355, 0.094645 ) );
    addTrack( arc, mm( 5, 0.08 ), mm( 5.05, 0.13 ) );
    addTrack( new PCB_TRACK( &board ), mm( 5.05, 0.13 ), mm( 5.05, 4.75 ) );

    // The way on to the third pad starts where the last track ends, short of the centre of the second pad
    std::set<PCB_TRACK*> downstream = { new PCB_TRACK( &board ), new PCB_TRACK( &board ) };
    addTrack( *downstream.begin(), mm( 5.05, 4.75 ), mm( 5.05, 5.45 ) );
    addTrack( *downstream.rbegin(), mm( 5.05, 5.45 ), mm( 5.05, 10 ) );

    board.BuildListOfNets();
    board.BuildConnectivity();

    std::shared_ptr<FROM_TO_CACHE> ftCache = board.GetConnectivity()->GetFromToCache();
    ftCache->Rebuild( &board );

    for( PCB_TRACK* track : board.Tracks() )
    {
        const double length = pcbIUScale.IUTomm( track->GetLength() );
        const bool   isDownstream = downstream.count( track );

        BOOST_CHECK_MESSAGE( ftCache->IsOnFromToPath( track, wxT( "R1-1" ), wxT( "R2-1" ) ) == !isDownstream,
                             "R1 to R2: wrong for the track of " << length << " mm" );
        BOOST_CHECK_MESSAGE( ftCache->IsOnFromToPath( track, wxT( "R2-1" ), wxT( "R3-1" ) ) == isDownstream,
                             "R2 to R3: wrong for the track of " << length << " mm" );
        BOOST_CHECK_MESSAGE( ftCache->IsOnFromToPath( track, wxT( "R1-1" ), wxT( "R3-1" ) ),
                             "R1 to R3: the track of " << length << " mm is missing" );
    }
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26013
// A from/to pair without a path was searched for again for every item.
BOOST_FIXTURE_TEST_CASE( FromToWithoutPathIsCached, DRC_REGRESSION_TEST_FIXTURE )
{
    constexpr int lookups = 2000;

    m_board = std::make_unique<BOARD>();
    BOARD* board = m_board.get();

    NETINFO_ITEM* net = new NETINFO_ITEM( board, wxT( "N1" ), 1 );
    board->Add( net );

    for( int ii = 1; ii <= 1000; ++ii )
    {
        FOOTPRINT* footprint = new FOOTPRINT( board );
        footprint->SetReference( wxString::Format( wxT( "R%d" ), ii ) );

        PAD* pad = new PAD( footprint );
        pad->SetNumber( wxT( "1" ) );
        pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
        pad->SetAttribute( PAD_ATTRIB::SMD );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        footprint->Add( pad );
        footprint->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 5 * ii ), 0 ) );

        if( ii <= 2 )
            pad->SetNet( net );

        board->Add( footprint );
    }

    PCB_TRACK* track = new PCB_TRACK( board );
    track->SetLayer( F_Cu );
    track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
    track->SetStart( VECTOR2I( pcbIUScale.mmToIU( 5 ), 0 ) );
    track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 7 ), 0 ) );
    track->SetNet( net );
    board->Add( track );
    board->BuildConnectivity();

    std::shared_ptr<CONNECTIVITY_DATA> connectivity = board->GetConnectivity();
    std::shared_ptr<FROM_TO_CACHE>     ftCache = connectivity->GetFromToCache();
    ftCache->Rebuild( board );

    PROF_TIMER first;
    BOOST_CHECK( !ftCache->IsOnFromToPath( track, wxT( "R1-1" ), wxT( "R2-1" ) ) );
    first.Stop();

    bool       found = false;
    PROF_TIMER repeated;

    for( int ii = 0; ii < lookups; ++ii )
        found |= ftCache->IsOnFromToPath( track, wxT( "R1-1" ), wxT( "R2-1" ) );

    repeated.Stop();

    BOOST_CHECK( !found );
    BOOST_CHECK_MESSAGE( repeated.msecs() < first.msecs() * lookups / 4,
                         lookups << " repeated lookups took " << repeated.msecs() << " ms, the first one "
                                 << first.msecs() << " ms" );

    // Routing the rest must be noticed without a rebuild of the cache
    PCB_TRACK* rest = static_cast<PCB_TRACK*>( track->Duplicate( IGNORE_PARENT_GROUP ) );
    rest->SetStart( track->GetEnd() );
    rest->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ) );
    board->Add( rest );
    connectivity->RecalculateRatsnest();

    BOOST_CHECK( ftCache->IsOnFromToPath( track, wxT( "R1-1" ), wxT( "R2-1" ) ) );
    BOOST_CHECK( ftCache->IsOnFromToPath( rest, wxT( "R1-1" ), wxT( "R2-1" ) ) );
}
