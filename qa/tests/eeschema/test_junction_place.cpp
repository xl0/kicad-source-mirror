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
 * A wire laid over split wires replaces them, but must be split at the same junctions again.
 * See: https://gitlab.com/kicad/code/kicad/-/issues/25002
 */
BOOST_AUTO_TEST_CASE( JunctionsSplitOverlappingWire )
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

    auto checkWireEnds =
            [&]( const std::multiset<int>& aExpected )
            {
                std::multiset<int> ends;

                for( SCH_ITEM* item : screen.Items().OfType( SCH_LINE_T ) )
                {
                    SCH_LINE* line = static_cast<SCH_LINE*>( item );

                    if( line->GetStartPoint().y == 0 && line->GetEndPoint().y == 0 )
                    {
                        ends.insert( line->GetStartPoint().x );
                        ends.insert( line->GetEndPoint().x );
                    }
                }

                BOOST_CHECK_EQUAL_COLLECTIONS( ends.begin(), ends.end(), aExpected.begin(), aExpected.end() );
            };

    // An unsplit wire with branches at x = 1000 and x = 2000
    addWire( VECTOR2I( 0, 0 ), VECTOR2I( 3000, 0 ) );

    for( int x : { 1000, 2000 } )
    {
        addWire( VECTOR2I( x, 0 ), VECTOR2I( x, 1000 ) );
        screen.Append( new SCH_JUNCTION( VECTOR2I( x, 0 ) ) );
    }

    // Cleanup without an edit, e.g. after loading a file, must not modify the schematic
    SCH_COMMIT noEdit( &mgr );
    schematic.CleanUp( &noEdit, &screen );
    BOOST_CHECK( noEdit.Empty() );
    checkWireEnds( { 0, 3000 } );

    SCH_COMMIT commit( &mgr );
    commit.Added( addWire( VECTOR2I( 0, 0 ), VECTOR2I( 4000, 0 ) ), &screen );
    schematic.CleanUp( &commit, &screen );
    checkWireEnds( { 0, 1000, 1000, 2000, 2000, 4000 } );

    // Now over wires that are split already
    SCH_COMMIT commit1( &mgr );
    commit1.Added( addWire( VECTOR2I( 0, 0 ), VECTOR2I( 4000, 0 ) ), &screen );
    schematic.CleanUp( &commit1, &screen );
    checkWireEnds( { 0, 1000, 1000, 2000, 2000, 4000 } );

    // The result is stable
    SCH_COMMIT commit2( &mgr );
    schematic.CleanUp( &commit2, &screen );
    BOOST_CHECK( commit2.Empty() );
}

/**
 * Wires and buses are divided where a bus entry touches them, and joined again once it is gone.
 * See: https://gitlab.com/kicad/code/kicad/-/issues/25373
 */
BOOST_AUTO_TEST_CASE( BusEntriesSplitLines )
{
    SCH_SCREEN   screen;
    TOOL_MANAGER mgr;
    SCHEMATIC    schematic( nullptr );

    // Both entries run from the bus (y = 0) to the wire (y = 100)
    SCH_LINE* bus = new SCH_LINE( VECTOR2I( -1000, 0 ), LAYER_BUS );
    bus->SetEndPoint( VECTOR2I( 1000, 0 ) );
    screen.Append( bus );

    SCH_LINE* wire = new SCH_LINE( VECTOR2I( -1000, 100 ), LAYER_WIRE );
    wire->SetEndPoint( VECTOR2I( 1000, 100 ) );
    screen.Append( wire );

    std::vector<SCH_BUS_WIRE_ENTRY*> entries;

    for( int x : { 0, 500 } )
    {
        SCH_BUS_WIRE_ENTRY* entry = new SCH_BUS_WIRE_ENTRY( VECTOR2I( x, 0 ) );
        entry->SetSize( VECTOR2I( 100, 100 ) );
        screen.Append( entry );
        entries.push_back( entry );
    }

    auto checkLines =
            [&]( const std::set<int>& aBusEnds, const std::set<int>& aWireEnds )
            {
                std::map<int, std::multiset<int>> ends;
                size_t                            count = 0;

                for( SCH_ITEM* item : screen.Items().OfType( SCH_LINE_T ) )
                {
                    SCH_LINE* line = static_cast<SCH_LINE*>( item );
                    ends[line->GetLayer()].insert( line->GetStartPoint().x );
                    ends[line->GetLayer()].insert( line->GetEndPoint().x );
                    count++;
                }

                BOOST_CHECK_EQUAL( count, aBusEnds.size() + aWireEnds.size() - 2 );

                for( const auto& [layer, expected] : { std::pair( LAYER_BUS, aBusEnds ),
                                                       std::pair( LAYER_WIRE, aWireEnds ) } )
                {
                    std::set<int> actual( ends[layer].begin(), ends[layer].end() );
                    BOOST_CHECK_EQUAL_COLLECTIONS( actual.begin(), actual.end(), expected.begin(), expected.end() );
                }
            };

    // Cleanup without an edit, e.g. after loading a file, must not modify the schematic
    SCH_COMMIT noEdit( &mgr );
    schematic.CleanUp( &noEdit, &screen );
    BOOST_CHECK( noEdit.Empty() );
    checkLines( { -1000, 1000 }, { -1000, 1000 } );

    // Adding an entry splits the lines there, and only there
    SCH_COMMIT commit( &mgr );
    commit.Added( entries[0], &screen );
    schematic.CleanUp( &commit, &screen );
    checkLines( { -1000, 0, 1000 }, { -1000, 100, 1000 } );

    // So does drawing lines across the entries, here over existing ones
    SCH_COMMIT commit1( &mgr );

    for( const auto& [y, layer] : { std::pair( 0, LAYER_BUS ), std::pair( 100, LAYER_WIRE ) } )
    {
        SCH_LINE* line = new SCH_LINE( VECTOR2I( -500, y ), layer );
        line->SetEndPoint( VECTOR2I( 1000, y ) );
        screen.Append( line );
        commit1.Added( line, &screen );
    }

    schematic.CleanUp( &commit1, &screen );
    checkLines( { -1000, 0, 500, 1000 }, { -1000, 100, 600, 1000 } );

    // The result is stable
    SCH_COMMIT commit2( &mgr );
    schematic.CleanUp( &commit2, &screen );
    BOOST_CHECK( commit2.Empty() );
    checkLines( { -1000, 0, 500, 1000 }, { -1000, 100, 600, 1000 } );

    screen.Remove( entries[0] );
    delete entries[0];

    SCH_COMMIT commit3( &mgr );
    schematic.CleanUp( &commit3, &screen );
    checkLines( { -1000, 500, 1000 }, { -1000, 600, 1000 } );
}

/**
 * A wire merged from several others, one of them selected, must be known to the selection tool.
 * Else it stays highlighted when the selection is cleared.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/17300
 */
BOOST_AUTO_TEST_CASE( MergedWireIsInSelection )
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
    for( int x : { 0, 1000, 2000 } )
    {
        SCH_LINE* wire = new SCH_LINE( VECTOR2I( x, 0 ), LAYER_WIRE );
        wire->SetEndPoint( VECTOR2I( x + 1000, 0 ) );
        screen.Append( wire );

        if( x == 1000 )
            holder.m_tool->AddItemToSel( wire, true );
    }

    SCH_COMMIT commit( &mgr );
    schematic.CleanUp( &commit, &screen );

    std::vector<SCH_ITEM*> wires;

    for( SCH_ITEM* item : screen.Items().OfType( SCH_LINE_T ) )
        wires.push_back( item );

    BOOST_REQUIRE_EQUAL( wires.size(), 1 );
    BOOST_CHECK( wires[0]->IsSelected() );
    BOOST_CHECK_EQUAL( holder.m_tool->GetSelection().GetSize(), 1 );
    BOOST_CHECK( holder.m_tool->GetSelection().Contains( wires[0] ) );

    holder.m_tool->ClearSelection( true );
    BOOST_CHECK( !wires[0]->IsSelected() );
}

/**
 * A wire of the entered group that is merged with wires outside of it stays in the group and selected.
 * Selecting the merged wire must not leave the group, which crashed SCH_COMMIT::Push().
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/17300
 */
BOOST_AUTO_TEST_CASE( MergedWireStaysInEnteredGroup )
{
    // The merged wire is a copy of the leftmost one.  Three wires take two merges.
    for( const auto& [count, grouped] : { std::pair( 2, 0 ), std::pair( 2, 1 ), std::pair( 3, 1 ) } )
    {
        BOOST_TEST_CONTEXT( count << " wires, number " << grouped << " is in the group" )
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

            SCH_GROUP* group = new SCH_GROUP();
            screen.Append( group );

            for( int ii = 0; ii < count; ++ii )
            {
                SCH_LINE* wire = new SCH_LINE( VECTOR2I( ii * 1000, 0 ), LAYER_WIRE );
                wire->SetEndPoint( VECTOR2I( ( ii + 1 ) * 1000, 0 ) );
                screen.Append( wire );

                if( ii == grouped )
                    group->AddItem( wire );
            }

            // Entering the group selects the wire in it
            holder.m_tool->AddItemToSel( group, true );
            holder.m_tool->EnterGroup();
            BOOST_REQUIRE( holder.m_tool->GetEnteredGroup() == group );

            SCH_COMMIT commit( &mgr );
            schematic.CleanUp( &commit, &screen );

            std::vector<SCH_ITEM*> wires;

            for( SCH_ITEM* item : screen.Items().OfType( SCH_LINE_T ) )
                wires.push_back( item );

            BOOST_REQUIRE_EQUAL( wires.size(), 1 );
            BOOST_CHECK( holder.m_tool->GetEnteredGroup() == group );
            BOOST_CHECK_EQUAL( holder.m_tool->GetSelection().GetSize(), 1 );
            BOOST_CHECK( holder.m_tool->GetSelection().Contains( wires[0] ) );

            // The commit takes the removed wire out of the group when it is pushed, but doesn't know
            // the result of the first of two merges any more
            BOOST_CHECK( wires[0]->GetParentGroup() == group );
            BOOST_CHECK( group->GetItems().contains( wires[0] ) );
            BOOST_CHECK_EQUAL( group->GetItems().size(), 2 );
            BOOST_CHECK_EQUAL( commit.GetStatus( group, &screen ), CHT_MODIFY );
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()
