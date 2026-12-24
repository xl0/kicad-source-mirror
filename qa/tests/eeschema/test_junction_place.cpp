/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <sch_line.h>
#include <sch_junction.h>
#include <sch_screen.h>
#include <sch_bus_entry.h>
#include <sch_group.h>
#include <schematic.h>
#include <schematic_holder.h>
#include <tool/tool_manager.h>
#include <sch_commit.h>
#include <tools/sch_selection_tool.h>
#include <view/view.h>

/// Gives a schematic without a frame a selection tool
struct SELECTION_HOLDER : public SCHEMATIC_HOLDER
{
    void AddToScreen( EDA_ITEM* aItem, SCH_SCREEN* aScreen ) override
    {
        aScreen->Append( static_cast<SCH_ITEM*>( aItem ) );
    }

    void RemoveFromScreen( EDA_ITEM* aItem, SCH_SCREEN* aScreen ) override
    {
        aScreen->Remove( static_cast<SCH_ITEM*>( aItem ) );
    }

    SCH_SELECTION_TOOL* GetSelectionTool() override { return m_tool; }

    SCH_SELECTION_TOOL* m_tool = nullptr;
};


BOOST_AUTO_TEST_SUITE( JunctionPlacement )

BOOST_AUTO_TEST_CASE( CrossingSegmentsKeepJunction )
{
    SCH_SCREEN screen;

    /*
     * Draw this:
     *            v1 v2
     *            |  |
     *   j1(0,0)-\|  |
     *     -------o--o----------- h1
     *            |  |\-j2(20,0)
     *            |  |
     *
     * j1 is at the intersection of the first two wires, but they're not broken
     * j2 is at the intersection of the second set of wires, after they've been broken
     */

    SCH_LINE* h1 = new SCH_LINE( VECTOR2I( -100, 0 ), LAYER_WIRE );
    h1->SetEndPoint( VECTOR2I( 100, 0 ) );
    screen.Append( h1 );

    SCH_LINE* v1 = new SCH_LINE( VECTOR2I( 0, -100 ), LAYER_WIRE );
    v1->SetEndPoint( VECTOR2I( 0, 100 ) );
    screen.Append( v1 );

    SCH_LINE* v2 = new SCH_LINE( VECTOR2I( 20, -100 ), LAYER_WIRE );
    v2->SetEndPoint( VECTOR2I( 20, 100 ) );
    screen.Append( v2 );

    TOOL_MANAGER mgr;
    SCH_COMMIT commit( &mgr );

    SCH_JUNCTION* j1 = new SCH_JUNCTION( VECTOR2I( 0, 0 ) );
    screen.Append( j1 );
    commit.Added( j1, &screen );

    SCHEMATIC schematic( nullptr);
    schematic.CleanUp( &commit, &screen );

    // The wires crossed without being split at j1.
    // Make sure it's still present
    BOOST_CHECK( screen.GetItem( VECTOR2I( 0, 0 ), 0, SCH_JUNCTION_T ) != nullptr );

    // Cleanup must not mark it as deleted.
    // See: https://gitlab.com/kicad/code/kicad/-/work_items/25844
    BOOST_CHECK( !j1->HasFlag( STRUCT_DELETED ) );

    SCH_COMMIT commit2( &mgr );

    SCH_LINE* h2 = h1->BreakAt( &commit2, VECTOR2I( 20, 0 ) );
    screen.Append( h2 );

    SCH_LINE* v3 = v2->BreakAt( &commit2, VECTOR2I( 20, 0 ) );
    screen.Append( v3 );

    SCH_JUNCTION* j2 = new SCH_JUNCTION( VECTOR2I( 20, 0 ) );
    screen.Append( j2 );
    commit2.Added( j2, &screen );

    schematic.CleanUp( &commit2, &screen );

    BOOST_CHECK( screen.IsExplicitJunction( VECTOR2I( 20, 0 ) ) );

    // There should be four wires connected at the explicit junction j2, the two
    // original h1, v2 and the two new segments h2, v3 after break.
    BOOST_CHECK_EQUAL( screen.GetBusesAndWires( VECTOR2I( 20, 0 ), false ).size(), 4 );
}

/**
 * A wire laid over split wires replaces them, but must be split at the same junction again.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25002
 */
BOOST_AUTO_TEST_CASE( JunctionSplitsOverlappingWire )
{
    SCH_SCREEN   screen;
    TOOL_MANAGER mgr;
    SCHEMATIC    schematic( nullptr );

    auto addWire =
            [&]( const VECTOR2I& aStart, const VECTOR2I& aEnd )
            {
                SCH_LINE* wire = new SCH_LINE( aStart, LAYER_WIRE );
                wire->SetEndPoint( aEnd );
                screen.Append( wire );
                return wire;
            };

    // An unsplit wire with a branch
    const VECTOR2I branch( 1000, 0 );
    addWire( { 0, 0 }, { 3000, 0 } );
    addWire( branch, { 1000, 1000 } );
    screen.Append( new SCH_JUNCTION( branch ) );

    // Cleanup without an edit, e.g. after loading a file, must not modify the schematic
    SCH_COMMIT noEdit( &mgr );
    schematic.CleanUp( &noEdit, &screen );
    BOOST_CHECK( noEdit.Empty() );
    BOOST_CHECK_EQUAL( screen.GetBusesAndWires( branch, false ).size(), 2 );

    // The second time the wire below is split already
    for( int ii = 0; ii < 2; ++ii )
    {
        SCH_COMMIT commit( &mgr );
        commit.Added( addWire( { 0, 0 }, { 4000, 0 } ), &screen );
        schematic.CleanUp( &commit, &screen );
        BOOST_CHECK_EQUAL( screen.GetBusesAndWires( branch, false ).size(), 3 );
        BOOST_CHECK_EQUAL( screen.GetBusesAndWires( { 2000, 0 }, false ).size(), 1 );
    }
}

/**
 * Wires and buses are divided where a bus entry touches them, and joined again once it is gone.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25373
 */
BOOST_AUTO_TEST_CASE( BusEntriesSplitLines )
{
    SCH_SCREEN   screen;
    TOOL_MANAGER mgr;
    SCHEMATIC    schematic( nullptr );

    // Draws a bus at y = 0 and a wire at y = 100
    auto drawLines =
            [&]( SCH_COMMIT& aCommit )
            {
                for( const auto& [y, layer] : { std::pair( 0, LAYER_BUS ), std::pair( 100, LAYER_WIRE ) } )
                {
                    SCH_LINE* line = new SCH_LINE( VECTOR2I( -1000, y ), layer );
                    line->SetEndPoint( VECTOR2I( 1000, y ) );
                    screen.Append( line );
                    aCommit.Added( line, &screen );
                }
            };

    // 2 where a line is divided, 1 where it is not
    auto linesAt =
            [&]( int aX, int aY )
            {
                return screen.GetBusesAndWires( VECTOR2I( aX, aY ), false ).size();
            };

    SCH_COMMIT unused( &mgr );
    drawLines( unused );

    std::vector<SCH_BUS_WIRE_ENTRY*> entries;

    for( int x : { 0, 500 } )
    {
        entries.push_back( new SCH_BUS_WIRE_ENTRY( VECTOR2I( x, 0 ) ) );
        entries.back()->SetSize( VECTOR2I( 100, 100 ) );
        screen.Append( entries.back() );
    }

    // Cleanup without an edit, e.g. after loading a file, must not modify the schematic
    SCH_COMMIT noEdit( &mgr );
    schematic.CleanUp( &noEdit, &screen );
    BOOST_CHECK( noEdit.Empty() );

    // Adding an entry divides the lines there, and only there
    SCH_COMMIT addEntry( &mgr );
    addEntry.Added( entries[0], &screen );
    schematic.CleanUp( &addEntry, &screen );
    BOOST_CHECK_EQUAL( linesAt( 0, 0 ), 2 );
    BOOST_CHECK_EQUAL( linesAt( 100, 100 ), 2 );
    BOOST_CHECK_EQUAL( linesAt( 500, 0 ), 1 );
    BOOST_CHECK_EQUAL( linesAt( 600, 100 ), 1 );

    // So does drawing lines across the entries, here over existing ones
    SCH_COMMIT addLines( &mgr );
    drawLines( addLines );
    schematic.CleanUp( &addLines, &screen );
    BOOST_CHECK_EQUAL( linesAt( 0, 0 ), 2 );
    BOOST_CHECK_EQUAL( linesAt( 100, 100 ), 2 );
    BOOST_CHECK_EQUAL( linesAt( 500, 0 ), 2 );
    BOOST_CHECK_EQUAL( linesAt( 600, 100 ), 2 );

    screen.Remove( entries[0] );
    delete entries[0];

    SCH_COMMIT removeEntry( &mgr );
    schematic.CleanUp( &removeEntry, &screen );
    BOOST_CHECK_EQUAL( linesAt( 0, 0 ), 1 );
    BOOST_CHECK_EQUAL( linesAt( 500, 0 ), 2 );
}

/**
 * A wire merged from several others, one of them selected, must be known to the selection tool, else it
 * stays highlighted.  Selecting it must not leave the entered group, which crashed SCH_COMMIT::Push().
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/17300
 */
BOOST_AUTO_TEST_CASE( MergedWireIsInSelection )
{
    for( bool inGroup : { false, true } )
    {
        BOOST_TEST_CONTEXT( "in group: " << inGroup )
        {
            KIGFX::VIEW      view;
            SCH_SCREEN       screen;
            TOOL_MANAGER     mgr;
            SELECTION_HOLDER holder;
            SCHEMATIC        schematic( nullptr );

            holder.m_tool = new SCH_SELECTION_TOOL();
            mgr.SetEnvironment( nullptr, &view, nullptr, nullptr, nullptr );
            mgr.RegisterTool( holder.m_tool );
            schematic.SetSchematicHolder( &holder );

            // Three wires end to end take two merges
            std::vector<SCH_LINE*> wires;

            for( int x : { 0, 1000, 2000 } )
            {
                wires.push_back( new SCH_LINE( VECTOR2I( x, 0 ), LAYER_WIRE ) );
                wires.back()->SetEndPoint( VECTOR2I( x + 1000, 0 ) );
                screen.Append( wires.back() );
            }

            SCH_GROUP* group = nullptr;

            if( inGroup )
            {
                group = new SCH_GROUP();
                group->AddItem( wires[1] );
                screen.Append( group );

                // Entering the group selects the wire in it
                holder.m_tool->AddItemToSel( group, true );
                holder.m_tool->EnterGroup();
            }
            else
            {
                holder.m_tool->AddItemToSel( wires[1], true );
            }

            SCH_COMMIT commit( &mgr );
            schematic.CleanUp( &commit, &screen );

            SCH_LINE* merged = screen.GetWire( VECTOR2I( 1500, 0 ) );

            BOOST_REQUIRE( merged && merged->GetLength() == 3000 );
            BOOST_CHECK_EQUAL( holder.m_tool->GetSelection().GetSize(), 1 );
            BOOST_CHECK( holder.m_tool->GetSelection().Contains( merged ) );
            BOOST_CHECK( holder.m_tool->GetEnteredGroup() == group );
            BOOST_CHECK( merged->GetParentGroup() == group );

            // The original wire leaves the group when the commit is pushed, but the result of the first
            // merge must be gone from it
            if( group )
                BOOST_CHECK_EQUAL( group->GetItems().size(), 2 );
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()
