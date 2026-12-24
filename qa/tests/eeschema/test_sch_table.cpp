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

#include <qa_utils/table_editor.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <sch_table.h>
#include <sch_tablecell.h>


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


// Regression tests for https://gitlab.com/kicad/code/kicad/-/issues/24277
//
// Rows and columns added or deleted at merged cells left spans that did not match the table.
struct MERGED_CELLS_FIXTURE
{
    using EDITOR = KI_TEST::TABLE_EDITOR<SCH_TABLE, SCH_TABLECELL>;

    MERGED_CELLS_FIXTURE() :
            wide( std::unique_ptr<SCH_TABLE>( createTable( 4, 8, 5000, 7000 ) ) ),
            high( std::unique_ptr<SCH_TABLE>( createTable( 2, 8, 5000, 7000 ) ) ),
            block( std::unique_ptr<SCH_TABLE>( createTable( 4, 16, 5000, 7000 ) ) )
    {
        wide.Run( &EDITOR::doMergeCells, 0, 1, 0, 2 );
        high.Run( &EDITOR::doMergeCells, 1, 0, 2, 0 );
        block.Run( &EDITOR::doMergeCells, 0, 0, 2, 2 );
    }

    EDITOR wide;  ///< Four columns, two rows, with the two middle cells of the first row merged
    EDITOR high;  ///< The same, with rows for columns
    EDITOR block; ///< Four by four, the first three by three merged
};


BOOST_FIXTURE_TEST_CASE( AddColumnAtMergedCells, MERGED_CELLS_FIXTURE )
{
    BOOST_REQUIRE_EQUAL( wide.Layout(), "00 01+02[2x1] - 03 | 10 11 12 13" );

    // Beside the merged cell, starting from a cell below it
    wide.Run( &EDITOR::doAddColumnAfter, 1, 2 );
    BOOST_CHECK_EQUAL( wide.Layout(), "00 01+02[2x1] - . 03 | 10 11 12 . 13" );

    wide.Run( &EDITOR::doAddColumnBefore, 1, 1 );
    BOOST_CHECK_EQUAL( wide.Layout(), "00 . 01+02[2x1] - . 03 | 10 . 11 12 . 13" );

    // Beside the merged cell, starting from itself
    wide.Run( &EDITOR::doAddColumnAfter, 0, 2 );
    BOOST_CHECK_EQUAL( wide.Layout(), "00 . 01+02[2x1] - . . 03 | 10 . 11 12 . . 13" );

    wide.Run( &EDITOR::doAddColumnBefore, 0, 2 );
    BOOST_CHECK_EQUAL( wide.Layout(), "00 . . 01+02[2x1] - . . 03 | 10 . . 11 12 . . 13" );

    // Through the merged cell
    wide.Run( &EDITOR::doAddColumnAfter, 1, 3 );
    BOOST_CHECK_EQUAL( wide.Layout(), "00 . . 01+02[3x1] - - . . 03 | 10 . . 11 . 12 . . 13" );

    // The added columns have the widths of those they were added from
    const SCH_TABLECELL* merged = wide.Table().GetCell( 0, 3 );

    BOOST_CHECK_EQUAL( merged->GetPosition(), VECTOR2I( 5000 + 1000 + 2 * 2000, 7000 ) );
    BOOST_CHECK_EQUAL( merged->GetEnd(), merged->GetPosition() + VECTOR2I( 2000 + 2000 + 3000, 100 ) );
}


BOOST_FIXTURE_TEST_CASE( AddRowAtMergedCells, MERGED_CELLS_FIXTURE )
{
    BOOST_REQUIRE_EQUAL( high.Layout(), "00 01 | 10+20[1x2] 11 | - 21 | 30 31" );

    high.Run( &EDITOR::doAddRowBelow, 2, 1 );
    BOOST_CHECK_EQUAL( high.Layout(), "00 01 | 10+20[1x2] 11 | - 21 | . . | 30 31" );

    high.Run( &EDITOR::doAddRowAbove, 1, 1 );
    BOOST_CHECK_EQUAL( high.Layout(), "00 01 | . . | 10+20[1x2] 11 | - 21 | . . | 30 31" );

    high.Run( &EDITOR::doAddRowBelow, 2, 0 );
    BOOST_CHECK_EQUAL( high.Layout(), "00 01 | . . | 10+20[1x2] 11 | - 21 | . . | . . | 30 31" );

    high.Run( &EDITOR::doAddRowAbove, 3, 1 );
    BOOST_CHECK_EQUAL( high.Layout(), "00 01 | . . | 10+20[1x3] 11 | - . | - 21 | . . | . . | 30 31" );

    const SCH_TABLECELL* merged = high.Table().GetCell( 2, 0 );

    BOOST_CHECK_EQUAL( merged->GetPosition(), VECTOR2I( 5000, 7000 + 100 + 200 ) );
    BOOST_CHECK_EQUAL( merged->GetEnd(), merged->GetPosition() + VECTOR2I( 1000, 200 + 300 + 300 ) );
}


BOOST_FIXTURE_TEST_CASE( AddThroughMergedBlock, MERGED_CELLS_FIXTURE )
{
    const std::string text = "00+01+02+10+11+12+20+21+22";

    BOOST_REQUIRE_EQUAL( block.Layout(), text + "[3x3] - - 03 | - - - 13 | - - - 23 | 30 31 32 33" );

    block.Run( &EDITOR::doAddColumnAfter, 3, 0 );
    BOOST_CHECK_EQUAL( block.Layout(),
                       text + "[4x3] - - - 03 | - - - - 13 | - - - - 23 | 30 . 31 32 33" );

    block.Run( &EDITOR::doAddRowBelow, 0, 4 );
    BOOST_CHECK_EQUAL( block.Layout(), text + "[4x4] - - - 03 | - - - - . | - - - - 13 | - - - - 23"
                                               " | 30 . 31 32 33" );
}


BOOST_FIXTURE_TEST_CASE( AddRowKeepsColumnFormat, MERGED_CELLS_FIXTURE )
{
    wide.Table().GetCell( 1, 0 )->SetBold( true );

    wide.Run( &EDITOR::doAddRowAbove, 1, 0 );
    wide.Run( &EDITOR::doAddRowBelow, 2, 0 );

    for( int row = 1; row < 4; ++row )
    {
        BOOST_CHECK( wide.Table().GetCell( row, 0 )->IsBold() );
        BOOST_CHECK( !wide.Table().GetCell( row, 3 )->IsBold() );
    }
}


BOOST_FIXTURE_TEST_CASE( AddedCellsAreNotSelected, MERGED_CELLS_FIXTURE )
{
    // Cells added from a selected one passed for selected, and went with the next column or row deleted
    wide.Run( &EDITOR::doAddColumnAfter, 1, 3 );
    wide.Run( &EDITOR::doDeleteColumns, 1, 0 );
    BOOST_CHECK_EQUAL( wide.Layout(), "01+02[2x1] - 03 . | 11 12 13 ." );

    high.Run( &EDITOR::doAddRowBelow, 3, 1 );
    high.Run( &EDITOR::doDeleteRows, 0, 1 );
    BOOST_CHECK_EQUAL( high.Layout(), "10+20[1x2] 11 | - 21 | 30 31 | . ." );
}


BOOST_FIXTURE_TEST_CASE( DeleteThroughMergedCells, MERGED_CELLS_FIXTURE )
{
    // The first column and row of the merged cell go, its text stays
    const std::string text = "00+01+02+10+11+12+20+21+22";

    block.Run( &EDITOR::doDeleteColumns, 3, 0 );
    BOOST_CHECK_EQUAL( block.Layout(), text + "[2x3] - 03 | - - 13 | - - 23 | 31 32 33" );

    block.Run( &EDITOR::doDeleteRows, 0, 2 );
    BOOST_CHECK_EQUAL( block.Layout(), text + "[2x2] - 13 | - - 23 | 31 32 33" );

    const SCH_TABLECELL* merged = block.Table().GetCell( 0, 0 );

    BOOST_CHECK_EQUAL( merged->GetPosition(), VECTOR2I( 5000, 7000 ) );
    BOOST_CHECK_EQUAL( merged->GetEnd(), merged->GetPosition() + VECTOR2I( 2000 + 3000, 200 + 300 ) );

    block.Run( &EDITOR::doDeleteColumns, 2, 1 );
    BOOST_CHECK_EQUAL( block.Layout(), text + "[1x2] 13 | - 23 | 31 33" );

    block.Run( &EDITOR::doDeleteRows, 1, 1 );
    BOOST_CHECK_EQUAL( block.Layout(), text + " 13 | 31 33" );
}


BOOST_FIXTURE_TEST_CASE( DeleteSomeOfMergedColumns, MERGED_CELLS_FIXTURE )
{
    // Of the three merged columns only the middle one stays
    block.Table().GetCell( 3, 0 )->SetSelected();
    block.Run( &EDITOR::doDeleteColumns, 3, 2 );
    BOOST_CHECK_EQUAL( block.Layout(), "00+01+02+10+11+12+20+21+22[1x3] 03 | - 13 | - 23 | 31 33" );

    // Of four merged columns the second and the last one stay
    EDITOR row( std::unique_ptr<SCH_TABLE>( createTable( 4, 8, 5000, 7000 ) ) );

    row.Run( &EDITOR::doMergeCells, 0, 0, 0, 3 );
    row.Table().GetCell( 1, 0 )->SetSelected();
    row.Run( &EDITOR::doDeleteColumns, 1, 2 );
    BOOST_CHECK_EQUAL( row.Layout(), "00+01+02+03[2x1] - | 11 13" );
}


BOOST_FIXTURE_TEST_CASE( DeleteSelectedMergedCell, MERGED_CELLS_FIXTURE )
{
    // A selected merged cell stands for all the columns or rows it covers
    wide.Run( &EDITOR::doDeleteColumns, 0, 1 );
    BOOST_CHECK_EQUAL( wide.Layout(), "00 03 | 10 13" );

    high.Run( &EDITOR::doDeleteRows, 1, 0 );
    BOOST_CHECK_EQUAL( high.Layout(), "00 01 | 30 31" );
}


BOOST_AUTO_TEST_SUITE_END()
