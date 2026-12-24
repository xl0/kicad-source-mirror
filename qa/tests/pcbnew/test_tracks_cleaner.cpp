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
#include <boost/test/data/test_case.hpp>

#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_commit.h>
#include <pcb_track.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <connectivity/connectivity_data.h>
#include <tracks_cleaner.h>
#include <lset.h>
#include <generators/pcb_tuning_pattern.h>
#include <generators/pcb_via_stack.h>
#include <generators/pcb_via_stitch.h>
#include <cleanup_item.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>

namespace
{
struct TRACK_CLEANER_TEST_FIXTURE
{
    TRACK_CLEANER_TEST_FIXTURE()
    { }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


struct TEST_DESCRIPTION
{
    wxString m_File;
    bool     m_Shorts;
    bool     m_RedundantVias;
    bool     m_RedundantTracks;
    bool     m_DanglingTracks;
    bool     m_TracksInPads;
    bool     m_DanglingVias;
    int      m_Expected;

    friend std::ostream& operator<<( std::ostream& os, const TEST_DESCRIPTION& aDesc )
    {
        os << aDesc.m_File;
        return os;
    }
};

/*
* This one ensures that certain cleanup items are indeed found and marked for cleanup.
*/
std::vector<TEST_DESCRIPTION> FailedToCleanRegressionTests_tests =
{
                    //   short    redundant  redundant  dangling   tracks    dangling
                    //  circuits    vias      tracks     tracks    in pads     vias    expected
    { "issue2904",    false,     false,    false,     true,      false,    false,       9    },
    { "issue5093",    false,     false,    false,     false,     true,     false,     117    },
    { "issue7004",    false,     true,     false,     false,     false,    true,       25    },
    { "issue8883",    true,      true,     true,      true,      false,    true,       81    },
    { "issue10916",   false,     false,    true,      false,     false,    false,       0    },
    { "issue19574",   false,     false,    true,      false,     false,    false,       2    },
};

} // namespace


BOOST_DATA_TEST_CASE_F( TRACK_CLEANER_TEST_FIXTURE, FailedToCleanRegressionTests,
                        boost::unit_test::data::make( FailedToCleanRegressionTests_tests ), entry )
{
    KI_TEST::LoadBoard( m_settingsManager, entry.m_File, m_board );
    KI_TEST::FillZones( m_board.get() );
    m_board->GetConnectivity()->RecalculateRatsnest();
    m_board->UpdateRatsnestExclusions();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT                                 commit( dummyTool );
    TRACKS_CLEANER                               cleaner( m_board.get(), commit );
    std::vector< std::shared_ptr<CLEANUP_ITEM> > dryRunItems;
    std::vector< std::shared_ptr<CLEANUP_ITEM> > realRunItems;

    cleaner.CleanupBoard( true, &dryRunItems, entry.m_Shorts,
                                              entry.m_RedundantVias,
                                              entry.m_RedundantTracks,
                                              entry.m_DanglingTracks,
                                              entry.m_TracksInPads,
                                              entry.m_DanglingVias );

    cleaner.CleanupBoard( true, &realRunItems, entry.m_Shorts,
                                               entry.m_RedundantVias,
                                               entry.m_RedundantTracks,
                                               entry.m_DanglingTracks,
                                               entry.m_TracksInPads,
                                               entry.m_DanglingVias );

    if( dryRunItems.size() == entry.m_Expected && realRunItems.size() == entry.m_Expected )
    {
        BOOST_CHECK_EQUAL( 1, 1 );  // quiet "did not check any assertions" warning
        BOOST_TEST_MESSAGE( wxString::Format( "Track cleaner regression: %s, passed",
                                                entry.m_File ) );
    }
    else
    {
        BOOST_CHECK_EQUAL( dryRunItems.size(), entry.m_Expected );
        BOOST_CHECK_EQUAL( realRunItems.size(), entry.m_Expected );

        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const std::shared_ptr<CLEANUP_ITEM>& item : realRunItems )
            BOOST_TEST_MESSAGE( item->ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );

        BOOST_ERROR( wxString::Format( "Track cleaner regression: %s, failed", entry.m_File ) );
    }
}

namespace
{

std::vector<wxString> TrackCleanerRegressionTests_tests = {
    //"issue832",
    "issue4257",
    //"issue8909"
};

} // namespace

/*
 * This one just makes sure that the dry-run counts agree with the "real" counts, and that
 * the cleaning doesn't produce any connectivity changes.
 */
BOOST_DATA_TEST_CASE_F( TRACK_CLEANER_TEST_FIXTURE, TrackCleanerRegressionTests,
                        boost::unit_test::data::make( TrackCleanerRegressionTests_tests ), relPath )
{
    KI_TEST::LoadBoard( m_settingsManager, relPath, m_board );
    KI_TEST::FillZones( m_board.get() );
    m_board->GetConnectivity()->RecalculateRatsnest();
    m_board->UpdateRatsnestExclusions();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT                                 commit( dummyTool );
    TRACKS_CLEANER                               cleaner( m_board.get(), commit );
    std::vector< std::shared_ptr<CLEANUP_ITEM> > dryRunItems;
    std::vector< std::shared_ptr<CLEANUP_ITEM> > realRunItems;

    cleaner.CleanupBoard( true, &dryRunItems, true,   // short circuits
                                              true,   // redundant vias
                                              true,   // redundant tracks
                                              true,   // dangling tracks
                                              true,   // tracks in pads
                                              true ); // dangling vias

    cleaner.CleanupBoard( true, &realRunItems, true,   // short circuits
                                               true,   // redundant vias
                                               true,   // redundant tracks
                                               true,   // dangling tracks
                                               true,   // tracks in pads
                                               true ); // dangling vias

    BOOST_CHECK_EQUAL( dryRunItems.size(), realRunItems.size() );

    std::vector<DRC_ITEM>  violations;
    BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();

    // Disable some DRC tests not useful in this testcase
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_ISSUES ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_LIB_FOOTPRINT_MISMATCH ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_COPPER_SLIVER ] = SEVERITY::RPT_SEVERITY_IGNORE;
    bds.m_DRCSeverities[ DRCE_STARVED_THERMAL ] = SEVERITY::RPT_SEVERITY_IGNORE;
    // Also disable this test: for some reason it generate an exception inside this QA
    // test ans it is useless
    bds.m_DRCSeverities[ DRCE_SOLDERMASK_BRIDGE ] = SEVERITY::RPT_SEVERITY_IGNORE;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() == DRCE_UNCONNECTED_ITEMS )
                    violations.push_back( *aItem );
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    if( violations.empty() )
    {
        BOOST_TEST_MESSAGE( wxString::Format( "Track cleaner regression: %s, passed", relPath ) );
    }
    else
    {
        UNITS_PROVIDER unitsProvider( pcbIUScale, EDA_UNITS::INCH );

        BOARD_RC_ITEM_RESOLVER resolver( *m_board );

        for( const DRC_ITEM& item : violations )
            BOOST_TEST_MESSAGE( item.ShowReport( &unitsProvider, RPT_SEVERITY_ERROR, resolver ) );

        BOOST_ERROR( wxString::Format( "Track cleaner regression: %s, failed", relPath ) );
    }
}


// A stack dropped under a BGA before anything is routed to it connects only to itself, which is
// what the dangling-via test looks for. The cleaner must not eat it.
BOOST_FIXTURE_TEST_CASE( CleanupKeepsAnUnlandedMicroviaStack, TRACK_CLEANER_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();
    m_board->SetCopperLayerCount( 4 );
    m_board->SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );

    PCB_VIA_STACK* stack = new PCB_VIA_STACK( m_board.get(), F_Cu );
    stack->SetStartLayer( F_Cu );
    stack->SetEndLayer( In2_Cu );
    stack->SetViaSize( 300000 );
    stack->SetViaDrill( 150000 );
    stack->SetPosition( VECTOR2I( 10000000, 10000000 ) );
    m_board->Add( stack );
    stack->Regenerate( m_board.get(), nullptr );

    const size_t hops = stack->GetBoardItems().size();
    BOOST_REQUIRE_EQUAL( hops, 2u );

    m_board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT                               commit( dummyTool );
    TRACKS_CLEANER                             cleaner( m_board.get(), commit );
    std::vector<std::shared_ptr<CLEANUP_ITEM>> items;

    cleaner.CleanupBoard( false, &items, false, false, false, false, false, true );

    BOOST_CHECK_MESSAGE( stack->GetBoardItems().size() == hops,
                         "cleanup deleted hops of a stack nothing has been routed to yet" );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), hops );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25681
// Tuning patterns which lose all their tracks go too, both by the cleaner, which takes the tracks off
// the board at once, and by Global Deletions, which only stages their removal. Undo restores the members
// in the image of the pattern.
struct PATTERN_IMAGE_COMMIT : public BOARD_COMMIT
{
    using BOARD_COMMIT::BOARD_COMMIT;

    EDA_ITEM* makeImage( EDA_ITEM* aItem ) const override
    {
        if( PCB_TUNING_PATTERN* pattern = dynamic_cast<PCB_TUNING_PATTERN*>( aItem ) )
            m_imageMembers = pattern->GetItems().size();

        return BOARD_COMMIT::makeImage( aItem );
    }

    mutable size_t m_imageMembers = 0;
};


BOOST_DATA_TEST_CASE_F( TRACK_CLEANER_TEST_FIXTURE, RemoveEmptiedGenerators,
                        boost::unit_test::data::make( { true, false } ), aUseCleaner )
{
    m_board = std::make_unique<BOARD>();

    PCB_TUNING_PATTERN* emptied = new PCB_TUNING_PATTERN( m_board.get(), F_Cu );
    PCB_TUNING_PATTERN* kept = new PCB_TUNING_PATTERN( m_board.get(), F_Cu );
    PCB_VIA_STITCH*     stitch = new PCB_VIA_STITCH( m_board.get() );

    auto addMember =
            [&]( PCB_GENERATOR* aGenerator, PCB_TRACK* aTrack, const VECTOR2I& aStart, const VECTOR2I& aEnd )
            {
                aTrack->SetStart( aStart );
                aTrack->SetEnd( aEnd );
                m_board->Add( aTrack );
                aGenerator->AddItem( aTrack );
            };

    for( PCB_GENERATOR* generator : std::initializer_list<PCB_GENERATOR*>{ emptied, kept, stitch } )
        m_board->Add( generator );

    PCB_TRACK* locked = new PCB_TRACK( m_board.get() );
    locked->SetLocked( true );

    // The cleaner leaves unconnected vias without a net alone
    NETINFO_ITEM* net = new NETINFO_ITEM( m_board.get(), wxT( "GND" ), 1 );
    m_board->Add( net );

    PCB_VIA* via = new PCB_VIA( m_board.get() );
    via->SetNet( net );

    addMember( emptied, new PCB_TRACK( m_board.get() ), { 0, 0 }, { 1000000, 1000000 } );
    addMember( emptied, new PCB_TRACK( m_board.get() ), { 1000000, 1000000 }, { 2000000, 0 } );
    addMember( kept, new PCB_TRACK( m_board.get() ), { 0, 10000000 }, { 1000000, 11000000 } );
    addMember( kept, locked, { 1000000, 11000000 }, { 2000000, 10000000 } );
    addMember( stitch, via, { 0, 20000000 }, { 0, 20000000 } );

    m_board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    PATTERN_IMAGE_COMMIT commit( &toolMgr, true, false );

    if( aUseCleaner )
    {
        std::vector<std::shared_ptr<CLEANUP_ITEM>> items;

        TRACKS_CLEANER( m_board.get(), commit )
                .CleanupBoard( false, &items, false, false, false, true, false, true );

        // The zone refill regenerates the stitching before the push and must not see the removed via
        BOOST_CHECK( stitch->GetItems().empty() );
    }
    else
    {
        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( !track->IsLocked() )
                commit.Remove( track );
        }
    }

    commit.Push( wxT( "Test" ), SKIP_TEARDROPS );

    BOOST_CHECK_EQUAL( commit.m_imageMembers, 2u );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), 1u );
    BOOST_CHECK( m_board->Generators() == GENERATORS( { kept, stitch } ) );
}


// Grouping all tracks of a tuning pattern empties it, too. The pattern is staged as modified by then.
BOOST_FIXTURE_TEST_CASE( RemoveRegroupedGenerator, TRACK_CLEANER_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    PCB_TUNING_PATTERN* pattern = new PCB_TUNING_PATTERN( m_board.get(), F_Cu );
    PCB_GROUP*          group = new PCB_GROUP( m_board.get() );
    PCB_TRACK*          tracks[] = { new PCB_TRACK( m_board.get() ), new PCB_TRACK( m_board.get() ) };

    m_board->Add( pattern );

    for( PCB_TRACK* track : tracks )
    {
        m_board->Add( track );
        pattern->AddItem( track );
    }

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    PATTERN_IMAGE_COMMIT commit( &toolMgr, true, false );

    commit.Modify( pattern );

    for( PCB_TRACK* track : tracks )
    {
        commit.Modify( track );
        group->AddItem( track );
    }

    commit.Add( group );
    commit.Push( wxT( "Test" ), SKIP_TEARDROPS );

    BOOST_CHECK_EQUAL( commit.m_imageMembers, 2u );
    BOOST_CHECK( m_board->Generators().empty() );
    BOOST_CHECK_EQUAL( group->GetItems().size(), 2u );
}


/*
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/16309
 *
 * Track ends which overlap but don't meet in one point stop the length tuner.
 */
BOOST_FIXTURE_TEST_CASE( CleanupJoinsOverlappingEnds, TRACK_CLEANER_TEST_FIXTURE )
{
    m_board = std::make_unique<BOARD>();

    auto addTrack =
            [&]( const VECTOR2I& aStart, const VECTOR2I& aEnd )
            {
                PCB_TRACK* track = new PCB_TRACK( m_board.get() );
                track->SetStart( aStart );
                track->SetEnd( aEnd );
                track->SetWidth( 200000 );
                track->SetLayer( F_Cu );
                m_board->Add( track );
            };

    // A corner with a gap which is to be joined
    addTrack( { -2000000, 0 }, { 0, 0 } );
    addTrack( { 40000, 40000 }, { 40000, 2000000 } );

    // Too far apart
    addTrack( { -2000000, 10000000 }, { 0, 10000000 } );
    addTrack( { 90000, 10090000 }, { 90000, 12000000 } );

    // One end is already continued by a third track
    addTrack( { -2000000, 20000000 }, { 0, 20000000 } );
    addTrack( { 40000, 20040000 }, { 40000, 22000000 } );
    addTrack( { 0, 20000000 }, { 2000000, 19000000 } );

    // A gap on each side of a tiny segment: the first is to be joined to its closer end
    addTrack( { 120000, 30080000 }, { 120000, 32000000 } );
    addTrack( { 70000, 30050000 }, { 10000, 30005000 } );
    addTrack( { -2000000, 30000000 }, { 0, 30000000 } );

    m_board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT                               commit( dummyTool );
    TRACKS_CLEANER                             cleaner( m_board.get(), commit );
    std::vector<std::shared_ptr<CLEANUP_ITEM>> items;
    const size_t                               trackCount = m_board->Tracks().size();

    cleaner.CleanupBoard( true, &items, false, false, true, false, false, false );
    BOOST_CHECK_EQUAL( items.size(), 3 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), trackCount );

    items.clear();
    cleaner.CleanupBoard( false, &items, false, false, true, false, false, false );
    BOOST_CHECK_EQUAL( items.size(), 3 );
    BOOST_CHECK_EQUAL( m_board->Tracks().size(), trackCount + 3 );

    BOOST_CHECK( std::ranges::any_of( m_board->Tracks(),
            []( PCB_TRACK* aTrack )
            {
                return aTrack->IsPointOnEnds( { 0, 0 } ) && aTrack->IsPointOnEnds( { 40000, 40000 } );
            } ) );
}
