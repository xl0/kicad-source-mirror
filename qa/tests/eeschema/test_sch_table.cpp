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
#include <eeschema_test_utils.h>
#include <sch_edit_frame.h>
#include <sch_group.h>
#include <sch_screen.h>
#include <sch_table.h>
#include <sch_tablecell.h>
#include <tool/tool_manager.h>
#include <tools/sch_edit_table_tool.h>
#include <trigo.h>


BOOST_AUTO_TEST_SUITE( SchTable )


static SCH_TABLE* createTable( int aColCount, int aCellCount, int aX, int aY )
{
    SCH_TABLE* table = new SCH_TABLE( schIUScale.mmToIU( 0.1 ) );
    table->SetColCount( aColCount );

    for( int i = 0; i < aCellCount; ++i )
    {
        SCH_TABLECELL* cell = new SCH_TABLECELL();

        if( i == 0 )
            cell->SetPosition( VECTOR2I( aX, aY ) );

        table->AddCell( cell );
    }

    return table;
}


BOOST_AUTO_TEST_CASE( TableCompareByPosition )
{
    // Issue 22559: Tables with different positions were not compared correctly because
    // operator< had bugs comparing positions (comparing self to self instead of other).

    std::unique_ptr<SCH_TABLE> table1( createTable( 2, 4, 100, 200 ) );
    std::unique_ptr<SCH_TABLE> table2( createTable( 2, 4, 300, 200 ) );
    std::unique_ptr<SCH_TABLE> table3( createTable( 2, 4, 100, 400 ) );

    // Table1 should be < Table2 (different X positions)
    BOOST_CHECK( *table1 < *table2 );
    BOOST_CHECK( !( *table2 < *table1 ) );

    // Table1 should be < Table3 (same X, different Y positions)
    BOOST_CHECK( *table1 < *table3 );
    BOOST_CHECK( !( *table3 < *table1 ) );

    // Table2 should be > Table3 (X comparison takes precedence: 300 > 100)
    BOOST_CHECK( *table3 < *table2 );
    BOOST_CHECK( !( *table2 < *table3 ) );

    // Test reflexivity: table should not be less than itself
    BOOST_CHECK( !( *table1 < *table1 ) );
    BOOST_CHECK( !( *table2 < *table2 ) );
    BOOST_CHECK( !( *table3 < *table3 ) );
}


BOOST_AUTO_TEST_CASE( TableCompareOrdering )
{
    // Test that table comparison produces consistent ordering for sorting.

    std::unique_ptr<SCH_TABLE> tableA( createTable( 2, 4, 100, 100 ) );
    std::unique_ptr<SCH_TABLE> tableB( createTable( 2, 4, 200, 100 ) );
    std::unique_ptr<SCH_TABLE> tableC( createTable( 2, 4, 100, 200 ) );
    std::unique_ptr<SCH_TABLE> tableD( createTable( 2, 4, 200, 200 ) );

    // Verify strict weak ordering for all pairs
    // Each table should compare consistently against all others

    // A < B (X: 100 < 200)
    BOOST_CHECK( *tableA < *tableB );
    BOOST_CHECK( !( *tableB < *tableA ) );

    // A < C (same X, Y: 100 < 200)
    BOOST_CHECK( *tableA < *tableC );
    BOOST_CHECK( !( *tableC < *tableA ) );

    // A < D (X: 100 < 200)
    BOOST_CHECK( *tableA < *tableD );
    BOOST_CHECK( !( *tableD < *tableA ) );

    // B > C (X: 200 > 100)
    BOOST_CHECK( *tableC < *tableB );
    BOOST_CHECK( !( *tableB < *tableC ) );

    // B < D (same X: 200, Y: 100 < 200)
    BOOST_CHECK( *tableB < *tableD );
    BOOST_CHECK( !( *tableD < *tableB ) );

    // C < D (X: 100 < 200)
    BOOST_CHECK( *tableC < *tableD );
    BOOST_CHECK( !( *tableD < *tableC ) );
}


BOOST_AUTO_TEST_CASE( TableCompareByCellCount )
{
    // Tables with different cell counts should compare by cell count first

    std::unique_ptr<SCH_TABLE> smallTable( createTable( 2, 4, 100, 100 ) );
    std::unique_ptr<SCH_TABLE> largeTable( createTable( 3, 9, 100, 100 ) );

    // Smaller table should be < larger table
    BOOST_CHECK( *smallTable < *largeTable );
    BOOST_CHECK( !( *largeTable < *smallTable ) );
}


BOOST_AUTO_TEST_CASE( CellAddrCarriesPastZ )
{
    // Issue 25799: column 26 was named "A" again.

    std::unique_ptr<SCH_TABLE> table( createTable( 703, 1406, 0, 0 ) );

    BOOST_CHECK_EQUAL( table->GetCell( 0, 0 )->GetAddr(), "A0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 25 )->GetAddr(), "Z0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 26 )->GetAddr(), "AA0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 27 )->GetAddr(), "AB0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 51 )->GetAddr(), "AZ0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 52 )->GetAddr(), "BA0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 701 )->GetAddr(), "ZZ0" );
    BOOST_CHECK_EQUAL( table->GetCell( 0, 702 )->GetAddr(), "AAA0" );
    BOOST_CHECK_EQUAL( table->GetCell( 1, 26 )->GetAddr(), "AA1" );
}


BOOST_AUTO_TEST_CASE( CellAddrResolvesThroughCellFunction )
{
    // A reference built from a cell's own address has to reach that cell.

    std::unique_ptr<SCH_TABLE> table( createTable( 30, 30, 0, 0 ) );

    SCH_TABLECELL* target = table->GetCell( 0, 26 );
    SCH_TABLECELL* source = table->GetCell( 0, 0 );

    target->SetText( wxT( "target" ) );
    source->SetText( wxString::Format( wxT( "${CELL(\"%s\")}" ), target->GetAddr() ) );

    BOOST_CHECK_EQUAL( source->GetShownText( nullptr, nullptr, INTERNAL ), "target" );
}


BOOST_AUTO_TEST_CASE( LockedTableLocksItsCells )
{
    // Locking a table has to reach the cells, or Delete still clears them.

    std::unique_ptr<SCH_TABLE> table( createTable( 2, 4, 0, 0 ) );

    table->SetLocked( true );

    BOOST_CHECK( table->GetCell( 0, 0 )->IsLocked() );
}


// Issue 26357, a group rotates its members directly, so a table must keep its own place
BOOST_FIXTURE_TEST_CASE( GroupedTableRotatesInPlace, KI_TEST::SCHEMATIC_TEST_FIXTURE )
{
    LoadSchematic( wxFileName( KI_TEST::GetEeschemaTestDataDir(), wxS( "api_kitchen_sink.kicad_sch" ) ) );

    SCH_TABLE* table = nullptr;

    for( SCH_ITEM* item : m_schematic->RootScreen()->Items().OfType( SCH_TABLE_T ) )
        table = static_cast<SCH_TABLE*>( item );

    BOOST_REQUIRE( table );

    VECTOR2I pivot = table->GetPosition();
    VECTOR2I expected = table->GetCenter();
    RotatePoint( expected, pivot, ANGLE_270 );

    SCH_GROUP group;
    group.AddItem( table );
    group.Rotate( pivot, false );
    group.RemoveAll();

    BOOST_CHECK_EQUAL( table->GetCenter(), expected );
}


/// Runs the table tool without a frame, on a table of 4 x 3 cells with the first 3 x 2 merged.
class MERGED_CELLS_TOOL : public SCH_EDIT_TABLE_TOOL
{
public:
    using ACTION = int ( SCH_EDIT_TABLE_TOOL::* )( const TOOL_EVENT& );

    MERGED_CELLS_TOOL() :
            m_table( createTable( 4, 12, 0, 0 ) )
    {
        m_screen.Append( m_table );

        for( SCH_TABLECELL* cell : m_table->GetCells() )
            cell->SetText( wxString::Format( wxT( "%d%d" ), cell->GetRow(), cell->GetColumn() ) );

        Run( &SCH_EDIT_TABLE_TOOL::MergeCells, { { 0, 0 }, { 0, 1 }, { 0, 2 }, { 1, 0 }, { 1, 1 }, { 1, 2 } } );
        m_table->GetCell( 0, 0 )->SetText( wxT( "M" ) );
    }

    /// Run an action with the given cells (row, column) selected.
    void Run( ACTION aAction, const std::vector<std::pair<int, int>>& aCells )
    {
        for( const auto& [row, col] : aCells )
        {
            m_table->GetCell( row, col )->SetSelected();
            m_selected.Add( m_table->GetCell( row, col ) );
        }

        ( this->*aAction )( TOOL_EVENT() );
        clearSelection();
    }

    /// The texts of the cells, with [columns x rows] unless 1 x 1. "-" is a covered cell, "*" a selected one.
    std::string Layout() const
    {
        wxString layout;

        for( SCH_TABLECELL* cell : m_table->GetCells() )
        {
            int cols = cell->GetColSpan();
            int rows = cell->GetRowSpan();

            if( cell->GetColumn() == 0 && cell->GetRow() > 0 )
                layout += wxT( "| " );

            if( cols == 0 && rows == 0 )
                layout += wxT( "-" );
            else
                layout += cell->GetText().IsEmpty() ? wxString( wxT( "." ) ) : cell->GetText();

            if( cols != rows || cols > 1 )
                layout += wxString::Format( wxT( "[%dx%d]" ), cols, rows );

            layout += cell->IsSelected() ? wxT( "* " ) : wxT( " " );
        }

        return layout.Trim().ToStdString();
    }

    SCH_TABLE* m_table; ///< Owned by the screen

private:
    TOOL_MANAGER*    getToolMgr() override { return &m_manager; }
    BASE_SCREEN*     getScreen() override { return &m_screen; }
    const SELECTION& getTableCellSelection() override { return m_selected; }

    void clearSelection() override
    {
        for( EDA_ITEM* item : m_selected )
            item->ClearSelected();

        m_selected.Clear();
    }

    TOOL_MANAGER m_manager;
    SCH_SCREEN   m_screen;
    SELECTION    m_selected;
};


BOOST_AUTO_TEST_CASE( EditRowsAndColumnsAtMergedCells )
{
    // Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24277

    using TOOL = SCH_EDIT_TABLE_TOOL;

    auto check =
            []( MERGED_CELLS_TOOL::ACTION aAction, const std::vector<std::pair<int, int>>& aCells, const std::string& aExpected )
            {
                MERGED_CELLS_TOOL tool;
                BOOST_REQUIRE_EQUAL( tool.Layout(), "M[3x2] - - 03 | - - - 13 | 20 21 22 23" );

                tool.Run( aAction, aCells );
                BOOST_CHECK_EQUAL( tool.Layout(), aExpected );
            };

    // Beside the merged cell, from a cell in line with it and from itself
    check( &TOOL::AddColumnAfter, { { 2, 2 } }, "M[3x2] - - . 03 | - - - . 13 | 20 21 22 . 23" );
    check( &TOOL::AddColumnAfter, { { 0, 0 } }, "M[3x2] - - . 03 | - - - . 13 | 20 21 22 . 23" );
    check( &TOOL::AddColumnBefore, { { 2, 0 } }, ". M[3x2] - - 03 | . - - - 13 | . 20 21 22 23" );
    check( &TOOL::AddRowBelow, { { 0, 0 } }, "M[3x2] - - 03 | - - - 13 | . . . . | 20 21 22 23" );
    check( &TOOL::AddRowAbove, { { 0, 3 } }, ". . . . | M[3x2] - - 03 | - - - 13 | 20 21 22 23" );

    // From a covered cell: selecting whole rows or columns selects these too
    check( &TOOL::AddRowBelow, { { 1, 0 } }, "M[3x2] - - 03 | - - - 13 | . . . . | 20 21 22 23" );
    check( &TOOL::AddColumnAfter, { { 0, 2 } }, "M[3x2] - - . 03 | - - - . 13 | 20 21 22 . 23" );

    // Through the merged cell
    check( &TOOL::AddColumnBefore, { { 2, 1 } }, "M[4x2] - - - 03 | - - - - 13 | 20 . 21 22 23" );
    check( &TOOL::AddRowBelow, { { 0, 3 } }, "M[3x3] - - 03 | - - - . | - - - 13 | 20 21 22 23" );
    check( &TOOL::DeleteColumns, { { 2, 0 }, { 2, 2 } }, "M[1x2] 03 | - 13 | 21 23" );
    check( &TOOL::DeleteRows, { { 0, 3 } }, "M[3x1] - - 13 | 20 21 22 23" );
}


BOOST_FIXTURE_TEST_CASE( AddedRowKeepsColumnFormat, MERGED_CELLS_TOOL )
{
    m_table->GetCell( 2, 0 )->SetBold( true );

    Run( &SCH_EDIT_TABLE_TOOL::AddRowAbove, { { 2, 0 } } );
    Run( &SCH_EDIT_TABLE_TOOL::AddRowBelow, { { 3, 0 } } );

    for( int row = 2; row < 5; ++row )
    {
        BOOST_CHECK( m_table->GetCell( row, 0 )->IsBold() );
        BOOST_CHECK( !m_table->GetCell( row, 3 )->IsBold() );
    }
}


BOOST_AUTO_TEST_SUITE_END()
