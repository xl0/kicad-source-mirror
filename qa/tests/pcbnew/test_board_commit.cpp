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

#include <boost/test/unit_test.hpp>
#include <fstream>
#include <footprint_library_adapter.h>
#include <libraries/library_manager.h>
#include <netlist_reader/board_netlist_updater.h>
#include <netlist_reader/pcb_netlist.h>
#include <pgm_base.h>
#include <project.h>
#include <project_pcb.h>
#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_commit.h>
#include <connectivity/connectivity_data.h>
#include <netinfo.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_text.h>
#include <pcb_track.h>
#include <pcb_group.h>
#include <pcb_board_outline.h>
#include <lset.h>
#include <generators/pcb_via_stack.h>
#include <pcb_view.h>
#include <tools/generator_tool.h>
#include <tools/pcb_selection_tool.h>
#include <undo_connectivity.h>

BOOST_AUTO_TEST_SUITE( BoardCommit )

BOOST_AUTO_TEST_CASE( RecursesThroughGroups )
{
    BOARD board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL *dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );
    BOARD_COMMIT commit( dummyTool );

    PCB_SHAPE s1( nullptr, SHAPE_T::SEGMENT );
    PCB_SHAPE s2( nullptr, SHAPE_T::SEGMENT );
    PCB_GROUP group( nullptr );
    group.AddItem( &s1 );
    group.AddItem( &s2 );

    commit.Stage( &group, CHT_MODIFY, nullptr, RECURSE_MODE::RECURSE );

    BOOST_CHECK_EQUAL( commit.GetStatus( &s1 ), CHT_MODIFY );
    BOOST_CHECK_EQUAL( commit.GetStatus( &s2 ), CHT_MODIFY );
}

// Deleting a footprint child must drop it from connectivity, like a board level item.
BOOST_AUTO_TEST_CASE( RemovedFootprintChildLeavesConnectivity )
{
    BOARD        board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    board.Add( new NETINFO_ITEM( &board, wxT( "N1" ), 1 ) );

    FOOTPRINT* fp = new FOOTPRINT( &board );
    PAD*       pad = new PAD( fp );
    fp->Add( pad );
    board.Add( fp );
    pad->SetNetCode( 1 );

    board.BuildConnectivity();

    auto netPads = [&]()
    {
        return board.GetConnectivity()->GetNetItems( 1, { PCB_PAD_T } ).size();
    };

    BOOST_REQUIRE_EQUAL( netPads(), 1u );

    BOARD_COMMIT commit( dummyTool );
    commit.Remove( pad );
    commit.Push( wxT( "Delete Pad" ) );

    BOOST_CHECK_EQUAL( netPads(), 0u );
}


BOOST_AUTO_TEST_CASE( MakeImageCreatesTransientCopy )
{
    PCB_SHAPE shape( nullptr, SHAPE_T::SEGMENT );
    EDA_ITEM* copy = BOARD_COMMIT::MakeImage( &shape );

    BOOST_REQUIRE( copy );
    BOOST_CHECK( copy != &shape );
    BOOST_CHECK( copy->HasFlag( UR_TRANSIENT ) );

    delete copy;
}

BOOST_AUTO_TEST_CASE( ReturnsBoardFromManager )
{
    BOARD board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    BOARD_COMMIT commit( dummyTool );

    BOOST_CHECK_EQUAL( commit.GetBoard(), &board );
}

BOOST_AUTO_TEST_CASE( RemoveFootprintTextFromBoardEditor )
{
    BOARD        board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    FOOTPRINT* fp = new FOOTPRINT( &board );
    PCB_TEXT*  text = new PCB_TEXT( fp );
    text->SetText( wxT( "${REFERENCE}" ) );
    text->SetLayer( F_Fab );
    fp->Add( text );
    board.Add( fp );

    BOOST_REQUIRE_EQUAL( fp->GraphicalItems().size(), 1 );

    {
        BOARD_COMMIT commit( &mgr, true, false );
        commit.Remove( text );
        commit.Push( wxT( "Delete" ), SKIP_UNDO );
    }

    BOOST_CHECK_EQUAL( fp->GraphicalItems().size(), 0 );
}

// A COMMIT object reused across Push() calls (such as the group tool's persistent commit)
// must not carry m_addedItems from one commit into the next.  If it does, modifying a
// previously-added item in a later commit is silently dropped and no undo entry is created.
// This is the root cause of nested-group undo corruption (work item 24146).
BOOST_AUTO_TEST_CASE( ReusedCommitModifyAfterAdd )
{
    BOARD        board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    BOARD_COMMIT commit( &mgr, true, false );

    PCB_SHAPE* shape = new PCB_SHAPE( &board, SHAPE_T::SEGMENT );

    // First commit adds the shape.  After Push the commit is reused.
    commit.Add( shape );
    commit.Push( wxT( "Add" ), SKIP_UNDO );

    // Modifying the already-added shape in the next commit must record a change.
    commit.Modify( shape );
    BOOST_CHECK_EQUAL( commit.GetStatus( shape ), CHT_MODIFY );
}

// Removing a footprint frees its pads, fields and other owned children with it.  A child that
// sits in the selection on its own (the footprint itself unselected) must be pruned as well, or
// PCB_SELECTION::updateDrawList() dereferences the freed child on the next repaint.
BOOST_AUTO_TEST_CASE( RemoveFootprintPrunesSelectedChildren )
{
    BOARD           board;
    KIGFX::PCB_VIEW view;
    TOOL_MANAGER    mgr;
    mgr.SetEnvironment( &board, &view, nullptr, nullptr, nullptr );

    PCB_SELECTION_TOOL* selTool = new PCB_SELECTION_TOOL;
    mgr.RegisterTool( selTool );

    FOOTPRINT* fp = new FOOTPRINT( &board );
    PAD*       pad = new PAD( fp );
    fp->Add( pad );
    board.Add( fp );

    selTool->AddItemToSel( pad, true );

    BOOST_REQUIRE( selTool->GetSelection().Contains( pad ) );
    BOOST_REQUIRE( !fp->IsSelected() );

    BOARD_COMMIT commit( &mgr, true, false );
    commit.Remove( fp );
    commit.Push( wxT( "Delete footprint" ), SKIP_UNDO | SKIP_TEARDROPS );

    BOOST_CHECK( !selTool->GetSelection().Contains( pad ) );

    // With SKIP_UNDO the removed footprint is ours to free
    delete fp;
}

// Moving a shape off Edge.Cuts must rebuild the board outline (issue 25551).
BOOST_AUTO_TEST_CASE( LayerChangeOffEdgeCutsUpdatesBoardOutline )
{
    // view must outlive board so board items unregister from a live view at teardown.
    KIGFX::PCB_VIEW view;
    BOARD           board;
    TOOL_MANAGER    mgr;
    mgr.SetEnvironment( &board, &view, nullptr, nullptr, nullptr );

    PCB_SHAPE* rect = new PCB_SHAPE( &board, SHAPE_T::RECTANGLE );
    rect->SetLayer( Edge_Cuts );
    rect->SetStart( VECTOR2I( 0, 0 ) );
    rect->SetEnd( VECTOR2I( 10000000, 10000000 ) );
    board.Add( rect );
    board.UpdateBoardOutline();

    BOOST_REQUIRE_GT( board.BoardOutline()->GetOutline().OutlineCount(), 0 );

    BOARD_COMMIT commit( &mgr, true, false );
    commit.Modify( rect );
    rect->SetLayer( Cmts_User );
    commit.Push( wxT( "Change layer" ), SKIP_UNDO );

    BOOST_CHECK_EQUAL( board.BoardOutline()->GetOutline().OutlineCount(), 0 );
}

// Undo after a drag must put the hops back with the stack.
BOOST_AUTO_TEST_CASE( RevertAfterDraggingAViaStackRestoresItsHops )
{
    BOARD        board;
    TOOL_MANAGER mgr;

    board.SetCopperLayerCount( 4 );
    board.SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    VECTOR2I origin( 10000000, 10000000 );

    PCB_VIA_STACK* stack = new PCB_VIA_STACK( &board, F_Cu );
    stack->SetStartLayer( F_Cu );
    stack->SetEndLayer( In2_Cu );
    stack->SetViaSize( 300000 );
    stack->SetViaDrill( 150000 );
    stack->SetPosition( origin );
    board.Add( stack );
    stack->Regenerate( &board, nullptr );

    std::map<BOARD_ITEM*, VECTOR2I> before;

    for( BOARD_ITEM* item : stack->GetBoardItems() )
        before[item] = item->GetPosition();

    BOOST_REQUIRE_EQUAL( before.size(), 2u );

    BOARD_COMMIT commit( &mgr, true, false );

    stack->EditStart( nullptr, &board, &commit );

    // A drag is a stream of motion events.
    for( const VECTOR2I& step : { VECTOR2I( 500000, 0 ), VECTOR2I( 500000, 250000 ) } )
    {
        stack->Move( step );
        stack->Update( nullptr, &board, &commit );
    }

    stack->EditFinish( nullptr, &board, &commit );

    commit.Revert();

    BOOST_CHECK_EQUAL( stack->GetPosition(), origin );

    for( const auto& [item, pos] : before )
    {
        BOOST_CHECK_MESSAGE( item->GetPosition() == pos,
                             "hop left behind at " + item->GetPosition().Format() + " instead of " + pos.Format() );
    }
}


// Editing a stack stages its members, then rebuilds them. A member must not carry both a
// modify and a remove line, or redo trips over the pair.
BOOST_AUTO_TEST_CASE( RegeneratingAViaStackDoesNotDoubleStageItsHops )
{
    BOARD        board;
    TOOL_MANAGER mgr;

    board.SetCopperLayerCount( 6 );
    board.SetEnabledLayers( LSET::AllCuMask( 6 ) | LSET::AllTechMask() );
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    PCB_VIA_STACK* stack = new PCB_VIA_STACK( &board, F_Cu );
    stack->SetStartLayer( F_Cu );
    stack->SetEndLayer( In2_Cu );
    stack->SetViaSize( 300000 );
    stack->SetViaDrill( 150000 );
    stack->SetPosition( VECTOR2I( 10000000, 10000000 ) );
    board.Add( stack );
    stack->Regenerate( &board, nullptr );

    const auto originalItems = stack->GetBoardItems();
    std::vector<BOARD_ITEM*> original( originalItems.begin(), originalItems.end() );
    BOOST_REQUIRE_EQUAL( original.size(), 2u );

    BOARD_COMMIT commit( &mgr, true, false );

    stack->EditStart( nullptr, &board, &commit );

    // Widening the span changes the hop set, so the members are replaced rather than reused.
    stack->SetEndLayer( In3_Cu );
    stack->Update( nullptr, &board, &commit );
    stack->EditFinish( nullptr, &board, &commit );

    for( BOARD_ITEM* item : original )
    {
        BOOST_CHECK_MESSAGE( commit.GetStatus( item ) == CHT_REMOVE,
                             "replaced hop is staged as " << commit.GetStatus( item ) << ", expected CHT_REMOVE only" );
    }

    commit.Revert();
}


// Update outside an edit must do nothing. Regenerating there would delete and rebuild the
// hops behind the back of whatever holds them.
BOOST_AUTO_TEST_CASE( UpdateOutsideAnEditIsInert )
{
    BOARD        board;
    TOOL_MANAGER mgr;

    board.SetCopperLayerCount( 4 );
    board.SetEnabledLayers( LSET::AllCuMask( 4 ) | LSET::AllTechMask() );
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    PCB_VIA_STACK* stack = new PCB_VIA_STACK( &board, F_Cu );
    stack->SetStartLayer( F_Cu );
    stack->SetEndLayer( In2_Cu );
    stack->SetViaSize( 300000 );
    stack->SetViaDrill( 150000 );
    stack->SetPosition( VECTOR2I( 10000000, 10000000 ) );
    board.Add( stack );
    stack->Regenerate( &board, nullptr );

    const auto beforeItems = stack->GetBoardItems();
    std::vector<BOARD_ITEM*> before( beforeItems.begin(), beforeItems.end() );
    BOOST_REQUIRE_EQUAL( before.size(), 2u );

    BOARD_COMMIT commit( &mgr, true, false );

    // No EditStart, so IN_EDIT is not set.
    BOOST_CHECK( !stack->Update( nullptr, &board, &commit ) );

    const auto afterItems = stack->GetBoardItems();
    std::vector<BOARD_ITEM*> after( afterItems.begin(), afterItems.end() );

    BOOST_REQUIRE_EQUAL( after.size(), before.size() );
    BOOST_CHECK_MESSAGE( std::set<BOARD_ITEM*>( before.begin(), before.end() )
                                 == std::set<BOARD_ITEM*>( after.begin(), after.end() ),
                         "the hops were rebuilt outside an edit" );
}


// A reverted commit must forget what it staged, or the next edit of the same item is skipped
// and the commit pushes empty, leaving the change on the board with no undo entry.
BOOST_AUTO_TEST_CASE( RevertedCommitStagesTheSameItemAgain )
{
    BOARD        board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    PCB_SHAPE* shape = new PCB_SHAPE( &board, SHAPE_T::SEGMENT );
    shape->SetStart( VECTOR2I( 0, 0 ) );
    shape->SetEnd( VECTOR2I( 100000, 0 ) );
    board.Add( shape );

    BOARD_COMMIT commit( dummyTool );

    commit.Modify( shape );
    BOOST_REQUIRE( !commit.Empty() );

    shape->SetEnd( VECTOR2I( 200000, 0 ) );
    commit.Revert();
    BOOST_REQUIRE( commit.Empty() );
    BOOST_REQUIRE( shape->GetEnd() == VECTOR2I( 100000, 0 ) );

    commit.Modify( shape );
    BOOST_CHECK( !commit.Empty() );
    BOOST_CHECK_EQUAL( commit.GetStatus( shape ), CHT_MODIFY );
}


// Regenerating a tuning pattern replaces tracks, its neighbors too.  Reverting must bring them back as
// they were before the commit: also those it had changed, or staged unchanged as the properties panel
// does with the members.
BOOST_AUTO_TEST_CASE( RevertRestoresTracksReplacedByTuningPattern )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;
    KI_TEST::LoadBoard( settingsManager, "tuning_generators_load_save", board );
    BOOST_REQUIRE_EQUAL( board->Generators().size(), 1 );

    TOOL_MANAGER mgr;
    mgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
    GENERATOR_TOOL* tool = new GENERATOR_TOOL;
    mgr.RegisterTool( tool );
    mgr.ResetTools( TOOL_BASE::RUN );

    PCB_GENERATOR* pattern = board->Generators().front();

    auto state = [&]()
    {
        std::map<KIID, std::tuple<VECTOR2I, VECTOR2I, int, bool>> tracks;

        for( PCB_TRACK* track : board->Tracks() )
        {
            tracks[track->m_Uuid] = { track->GetStart(), track->GetEnd(), track->GetWidth(),
                                      track->GetParentGroup() == pattern };
        }

        return tracks;
    };

    const auto   before = state();
    BOARD_COMMIT commit( tool );

    for( const char* staged : { "nothing", "members", "widened" } )
    {
        BOOST_TEST_CONTEXT( "Staged before: " << staged )
        {
            if( staged == std::string( "members" ) )
                commit.Modify( pattern, nullptr, RECURSE_MODE::RECURSE );

            if( staged == std::string( "widened" ) )
            {
                for( PCB_TRACK* track : board->Tracks() )
                {
                    commit.Modify( track );
                    track->SetWidth( track->GetWidth() + 100000 );
                }
            }

            pattern->EditStart( tool, board.get(), &commit );
            BOOST_CHECK( pattern->Update( tool, board.get(), &commit ) );
            pattern->EditFinish( tool, board.get(), &commit );

            int removed = 0;

            for( PCB_TRACK* track : board->Tracks() )
            {
                if( ( commit.GetStatus( track ) & CHT_TYPE ) == CHT_REMOVE )
                    removed++;
            }

            BOOST_CHECK_GT( removed, 0 );

            commit.Revert();
            BOOST_CHECK( state() == before );
        }
    }
}


// Regression test for a fault seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/21091
// The pads of a footprint new from the netlist (FP_JUST_ADDED) must not drive their nets onto a via under
// the initial position until the footprint is placed, also not after a cancelled move.  They do count as
// unconnected all the while, and every way of moving the footprint places it.
BOOST_AUTO_TEST_CASE( NewFootprintKeepsViaNetUntilPlaced )
{
    BOARD        board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    board.Add( new NETINFO_ITEM( &board, wxT( "GND" ), 1 ) );
    board.Add( new NETINFO_ITEM( &board, wxT( "N2" ), 2 ) );

    const VECTOR2I target( pcbIUScale.mmToIU( 50 ), 0 );

    auto addVia =
            [&]( const VECTOR2I& aPos, int aNet )
            {
                PCB_VIA* via = new PCB_VIA( &board );
                via->SetPosition( aPos );
                via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
                via->SetNetCode( aNet );
                board.Add( via );
                return via;
            };

    auto addFootprint =
            [&]( const VECTOR2I& aPos, int aAttributes )
            {
                FOOTPRINT* fp = new FOOTPRINT( &board );
                PAD*       pad = new PAD( fp );
                pad->SetAttribute( PAD_ATTRIB::PTH );
                pad->SetLayerSet( PAD::PTHMask() );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 2 ) ) );
                fp->Add( pad );
                fp->SetPosition( aPos );
                fp->SetAttributes( FP_THROUGH_HOLE | aAttributes );
                board.Add( fp );
                pad->SetNetCode( 2 );
                return fp;
            };

    PCB_VIA*   via = addVia( VECTOR2I( 0, 0 ), 1 );
    PCB_VIA*   targetVia = addVia( target, 0 );
    FOOTPRINT* fp = addFootprint( VECTOR2I( 0, 0 ), FP_JUST_ADDED );

    addFootprint( VECTOR2I( 0, pcbIUScale.mmToIU( 50 ) ), 0 );

    auto checkNotPlaced =
            [&]()
            {
                board.BuildConnectivity();
                BOOST_CHECK( fp->GetAttributes() & FP_JUST_ADDED );
                BOOST_CHECK_EQUAL( via->GetNetCode(), 1 );
                BOOST_CHECK_EQUAL( targetVia->GetNetCode(), 0 );
                BOOST_CHECK_EQUAL( board.GetConnectivity()->GetUnconnectedCount( false ), 1u );
            };

    checkNotPlaced();

    const std::vector<std::pair<std::string, std::function<void()>>> placements = {
        { "move", [&]() { fp->Move( target ); } },
        { "set position", [&]() { fp->SetPosition( target ); } },
        { "rotate", [&]() { fp->Rotate( fp->GetPosition(), ANGLE_90 ); } },
        { "flip", [&]() { fp->Flip( fp->GetPosition(), FLIP_DIRECTION::LEFT_RIGHT ); } }
    };

    BOARD_COMMIT commit( dummyTool );

    for( const auto& [name, place] : placements )
    {
        BOOST_TEST_CONTEXT( name )
        {
            commit.Modify( fp, nullptr, RECURSE_MODE::RECURSE );
            place();
            BOOST_CHECK( !( fp->GetAttributes() & FP_JUST_ADDED ) );
            commit.Revert();
            checkNotPlaced();
        }
    }

    // An edit that doesn't move the footprint doesn't place it
    commit.Modify( fp, nullptr, RECURSE_MODE::RECURSE );
    fp->SetPosition( fp->GetPosition() );
    fp->SetOrientation( fp->GetOrientation() );
    fp->SetValue( wxT( "new" ) );
    commit.Push( wxT( "Edit" ) );
    checkNotPlaced();

    // Neither does replacing it with a fresh copy from the library
    FOOTPRINT* fresh = static_cast<FOOTPRINT*>( fp->Clone() );
    fresh->SetAttributes( FP_THROUGH_HOLE );
    board.ExchangeFootprint( fp, fresh, commit, FLIP_DIRECTION::LEFT_RIGHT, false );
    commit.Push( wxT( "Update Footprint" ) );
    fp = fresh;
    checkNotPlaced();

    // Once placed it drives its net like any other footprint
    commit.Modify( fp, nullptr, RECURSE_MODE::RECURSE );
    fp->Move( target );
    commit.Push( wxT( "Move" ) );
    board.BuildConnectivity();

    BOOST_CHECK_EQUAL( via->GetNetCode(), 1 );
    BOOST_CHECK_EQUAL( targetVia->GetNetCode(), 2 );
    BOOST_CHECK_EQUAL( board.GetConnectivity()->GetUnconnectedCount( false ), 1u );
}


// Regression test for a fault seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/21091
// A caller without a drag adds footprints from a netlist and places them after the commit.  Neither
// that nor undo and redo may change the net of the copper under the initial position.
BOOST_AUTO_TEST_CASE( NetlistFootprintsPlacedWithoutDragKeepNets )
{
    KI_TEST::SCOPED_TEMP_DIR projectDir( wxS( "netlist_placed_without_drag" ) );
    const wxString           libPath = wxString::FromUTF8( KI_TEST::GetTestDataRootDir() )
                                       + wxS( "/libraries/Resistor_SMD.pretty" );

    std::ofstream( projectDir.Path() / "fp-lib-table" )
            << "(fp_lib_table (version 7) (lib (name \"Resistor_SMD\") (type \"KiCad\") (uri \""
            << libPath.ToStdString( wxConvUTF8 ) << "\") (options \"\") (descr \"\")))";

    SETTINGS_MANAGER& settingsManager = Pgm().GetSettingsManager();
    settingsManager.LoadProject( FromFsPath( projectDir.Path() / "placed.kicad_pro" ) );
    PROJECT& project = settingsManager.Prj();

    Pgm().GetLibraryManager().LoadProjectTables( project.GetProjectDirectory() );
    PROJECT_PCB::FootprintLibAdapter( &project )->LoadOne( wxS( "Resistor_SMD" ) );

    BOARD        board;
    TOOL_MANAGER mgr;
    board.SetProject( &project );
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    mgr.RegisterTool( new KI_TEST::DUMMY_TOOL() );

    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxT( "GND" ), 1 );
    board.Add( gnd );

    // The new footprints land on the origin.  The via is under pad 1 of both, and the track goes from
    // under pad 2 to where pad 2 of R2 is placed.  They don't touch: GND of R2 must not hold the via.
    const VECTOR2I pad1( pcbIUScale.mmToIU( -0.825 ), 0 );
    const VECTOR2I pad2( pcbIUScale.mmToIU( 0.825 ), 0 );
    const VECTOR2I r1Pos( pcbIUScale.mmToIU( 20 ), 0 );
    const VECTOR2I r2Pos( 0, pcbIUScale.mmToIU( 20 ) );

    std::vector<PCB_TRACK*> copper;

    PCB_VIA* via = new PCB_VIA( &board );
    via->SetPosition( pad1 );
    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
    copper.push_back( via );

    PCB_TRACK* track = new PCB_TRACK( &board );
    track->SetStart( pad2 );
    track->SetEnd( r2Pos + pad2 );
    track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
    track->SetLayer( F_Cu );
    copper.push_back( track );

    for( PCB_TRACK* item : copper )
    {
        item->SetNet( gnd );
        board.Add( item );
    }

    board.BuildConnectivity();

    auto checkCopper =
            [&]()
            {
                for( PCB_TRACK* item : copper )
                    BOOST_CHECK( item->GetNet() == gnd );
            };

    NETLIST netlist;

    auto addComponent =
            [&]( const wxString& aRef, const wxString& aNet1, const wxString& aNet2 )
            {
                COMPONENT* component = new COMPONENT( LIB_ID( wxS( "Resistor_SMD" ), wxS( "R_0603_1608Metric" ) ),
                                                      aRef, aRef, KIID_PATH(), std::vector<KIID>{ KIID() } );
                component->AddNet( wxT( "1" ), aNet1, wxEmptyString, wxT( "passive" ) );
                component->AddNet( wxT( "2" ), aNet2, wxEmptyString, wxT( "passive" ) );
                netlist.AddComponent( component );
            };

    addComponent( wxT( "R1" ), wxT( "N1" ), wxT( "N2" ) );
    addComponent( wxT( "R2" ), wxT( "N1" ), wxT( "GND" ) );

    BOARD_NETLIST_UPDATER updater( &mgr, &board );
    updater.SetIsDryRun( false );
    updater.SetWillDrag( true );
    updater.SetLookupByTimestamp( false );
    updater.SetReplaceFootprints( false );
    updater.SetDeleteUnusedFootprints( false );

    BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );
    BOOST_REQUIRE_EQUAL( updater.GetErrorCount(), 0 );

    const std::vector<FOOTPRINT*> added = updater.GetAddedFootprints();
    BOOST_REQUIRE_EQUAL( added.size(), 2 );

    FOOTPRINT* r1 = added[0];
    FOOTPRINT* r2 = added[1];
    BOOST_REQUIRE( r1->GetReference() == wxT( "R1" ) );
    BOOST_REQUIRE( r1->FindPadByNumber( wxT( "1" ) )->GetPosition() == pad1 );
    BOOST_REQUIRE( r2->FindPadByNumber( wxT( "2" ) )->GetPosition() == pad2 );

    // The push does this in the board editor
    board.CompileRatsnest();
    checkCopper();

    r1->SetPosition( r1Pos );
    r2->SetPosition( r2Pos );

    for( FOOTPRINT* footprint : added )
    {
        footprint->SetAttributes( footprint->GetAttributes() & ~FP_JUST_ADDED );
        board.GetConnectivity()->Update( footprint );
    }

    board.CompileRatsnest();

    auto checkPlaced =
            [&]()
            {
                checkCopper();

                // R2 is placed on the end of the track
                const std::vector<BOARD_CONNECTED_ITEM*> connected =
                        board.GetConnectivity()->GetConnectedItems( r2->FindPadByNumber( wxT( "2" ) ) );

                BOOST_CHECK_EQUAL( std::count( connected.begin(), connected.end(), track ), 1 );
            };

    checkPlaced();

    // One airline is N1 from R1 to R2, the other GND from the via to the track.  Not checked after redo, which doesn't restore pads on nets
    // that were new in the commit.
    BOOST_CHECK_EQUAL( board.GetConnectivity()->GetUnconnectedCount( false ), 2u );

    // Undo and redo as PCB_BASE_EDIT_FRAME::PutDataInPreviousState() does, which needs a frame
    std::vector<BOARD_ITEM*> newItems( added.begin(), added.end() );

    for( const wxString& name : { wxT( "N1" ), wxT( "N2" ) } )
    {
        BOOST_REQUIRE( board.FindNet( name ) );
        newItems.push_back( board.FindNet( name ) );
    }

    auto undoRedo =
            [&]( bool aUndo )
            {
                UNDO_CONNECTIVITY connectivityUpdate;

                for( BOARD_ITEM* item : newItems )
                {
                    connectivityUpdate.NoteItem( item );

                    if( aUndo )
                        board.Remove( item, REMOVE_MODE::BULK );
                    else
                        board.Add( item, ADD_MODE::BULK_APPEND );
                }

                board.SanitizeNetcodes();
                connectivityUpdate.Update( board );
                std::reverse( newItems.begin(), newItems.end() );
            };

    auto checkUndone =
            [&]()
            {
                checkCopper();
                BOOST_CHECK( board.Footprints().empty() );
                BOOST_CHECK_EQUAL( board.GetConnectivity()->GetUnconnectedCount( false ), 1u );
            };

    std::reverse( newItems.begin(), newItems.end() );

    undoRedo( true );
    checkUndone();

    undoRedo( false );
    checkPlaced();

    undoRedo( true );
    checkUndone();

    // The footprints go first, their pads refer to the nets
    for( BOARD_ITEM* item : newItems )
        delete item;
}


// Rolling back to a checkpoint must leave the earlier changes staged and drop the later ones.
// An item still staged after its change was dropped is skipped on the next edit, so that edit
// gets no undo entry.
BOOST_AUTO_TEST_CASE( RevertToCheckpointKeepsEarlierItemsStaged )
{
    BOARD board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    mgr.RegisterTool( dummyTool );

    PCB_SHAPE* kept = new PCB_SHAPE( &board, SHAPE_T::SEGMENT );
    board.Add( kept );

    PCB_SHAPE* rolledBack = new PCB_SHAPE( &board, SHAPE_T::SEGMENT );
    rolledBack->SetStart( VECTOR2I( 0, 100000 ) );
    rolledBack->SetEnd( VECTOR2I( 100000, 100000 ) );
    board.Add( rolledBack );

    BOARD_COMMIT commit( dummyTool );

    commit.Modify( kept );
    int checkpoint = commit.Checkpoint();

    commit.Modify( rolledBack );
    rolledBack->SetEnd( VECTOR2I( 200000, 100000 ) );
    commit.RevertToCheckpoint( checkpoint );

    BOOST_REQUIRE( rolledBack->GetEnd() == VECTOR2I( 100000, 100000 ) );
    BOOST_CHECK_EQUAL( commit.GetStatus( kept ), CHT_MODIFY );

    commit.Modify( rolledBack );
    BOOST_CHECK_EQUAL( commit.GetStatus( rolledBack ), CHT_MODIFY );
}


// Locked items of an appended board must follow the cursor until they are placed, and be held by
// their locks from then on.
// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25449
BOOST_AUTO_TEST_CASE( LockHoldsAppendedItemsOnlyOncePlaced )
{
    BOARD        board;
    TOOL_MANAGER mgr;
    mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    mgr.RegisterTool( new KI_TEST::DUMMY_TOOL );

    auto addShape =
            [&]()
            {
                PCB_SHAPE* shape = new PCB_SHAPE( &board, SHAPE_T::SEGMENT );
                shape->SetLayer( Dwgs_User );
                shape->SetEnd( VECTOR2I( 1000000, 0 ) );
                shape->SetLocked( true );
                board.Add( shape );
                return shape;
            };

    PCB_SHAPE* existing = addShape();
    PCB_SHAPE* appended = addShape();
    PCB_SHAPE* member = addShape();
    PCB_GROUP* group = new PCB_GROUP( &board );
    group->AddItem( member );
    board.Add( group );

    BOARD_COMMIT commit( &mgr, true, false );

    for( BOARD_ITEM* item : std::initializer_list<BOARD_ITEM*>{ appended, member, group } )
    {
        item->SetFlags( IS_PASTED );
        commit.Added( item );
    }

    BOOST_CHECK( PCB_SELECTION_TOOL::IsLockedForEdit( *existing ) );
    BOOST_CHECK( !PCB_SELECTION_TOOL::IsLockedForEdit( *appended ) );
    BOOST_CHECK( !PCB_SELECTION_TOOL::IsLockedForEdit( *group ) );

    commit.Push( wxT( "Append Board" ), SKIP_UNDO );

    BOOST_CHECK( appended->IsLocked() );
    BOOST_CHECK( member->IsLocked() );
    BOOST_CHECK( PCB_SELECTION_TOOL::IsLockedForEdit( *existing ) );
    BOOST_CHECK( PCB_SELECTION_TOOL::IsLockedForEdit( *appended ) );
    BOOST_CHECK( PCB_SELECTION_TOOL::IsLockedForEdit( *group ) );
}


BOOST_AUTO_TEST_SUITE_END()

