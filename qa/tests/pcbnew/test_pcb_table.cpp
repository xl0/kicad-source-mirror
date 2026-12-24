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
#include <board.h>
#include <pcb_table.h>
#include <pcb_tablecell.h>
#include <tool/tool_manager.h>
#include <tools/pcb_edit_table_tool.h>


BOOST_AUTO_TEST_SUITE( PcbTable )


BOOST_AUTO_TEST_CASE( CellAddrCarriesPastZ )
{
    // Issue 25799: column 26 was named "A" again.

    BOARD     board;
    PCB_TABLE table( &board );

    table.SetColCount( 703 );

    for( int ii = 0; ii < 1406; ++ii )
        table.AddCell( new PCB_TABLECELL( &table ) );

    BOOST_CHECK_EQUAL( table.GetCell( 0, 0 )->GetAddr(), "A1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 25 )->GetAddr(), "Z1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 26 )->GetAddr(), "AA1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 27 )->GetAddr(), "AB1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 51 )->GetAddr(), "AZ1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 52 )->GetAddr(), "BA1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 701 )->GetAddr(), "ZZ1" );
    BOOST_CHECK_EQUAL( table.GetCell( 0, 702 )->GetAddr(), "AAA1" );
    BOOST_CHECK_EQUAL( table.GetCell( 1, 26 )->GetAddr(), "AA2" );
}


/// Runs the table tool without a frame.
class TABLE_TOOL_FIXTURE : public PCB_EDIT_TABLE_TOOL
{
public:
    TOOL_MANAGER m_manager;
    SELECTION    m_selected;

private:
    TOOL_MANAGER*    getToolMgr() override { return &m_manager; }
    const SELECTION& getTableCellSelection() override { return m_selected; }
    void             clearSelection() override { m_selected.Clear(); }
};


BOOST_FIXTURE_TEST_CASE( EditColumnsOfMergedCell, TABLE_TOOL_FIXTURE )
{
    // Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24277
    //
    // The table is laid out from the centre of its first cell, and moved when that one changed its size.

    BOARD     board;
    PCB_TABLE table( &board );

    m_manager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
    table.SetColCount( 2 );
    table.SetRowHeight( 0, 100 );
    table.SetRowHeight( 1, 100 );

    for( int ii = 0; ii < 4; ++ii )
        table.AddCell( new PCB_TABLECELL( &table ) );

    table.SetColWidth( 0, 1000 );
    table.SetColWidth( 1, 2000 );
    table.GetCell( 0, 0 )->SetColSpan( 2 );
    table.GetCell( 0, 0 )->SetText( wxT( "merged" ) );
    table.GetCell( 0, 1 )->SetColSpan( 0 );
    table.GetCell( 0, 1 )->SetRowSpan( 0 );
    table.GetCell( 0, 0 )->SetEnd( VECTOR2I( 3000, 100 ) );
    table.Normalize();

    const VECTOR2I pos = table.GetPosition();

    auto checkMerged =
            [&]( int aColCount, int aWidth )
            {
                PCB_TABLECELL* merged = table.GetCell( 0, 0 );

                BOOST_CHECK_EQUAL( table.GetColCount(), aColCount );
                BOOST_CHECK_EQUAL( merged->GetText(), "merged" );
                BOOST_CHECK_EQUAL( merged->GetColSpan(), aColCount );
                BOOST_CHECK_EQUAL( merged->GetPosition(), pos );
                BOOST_CHECK_EQUAL( merged->GetEnd(), pos + VECTOR2I( aWidth, 100 ) );
            };

    m_selected.Add( table.GetCell( 1, 0 ) );
    AddColumnAfter( TOOL_EVENT() );
    checkMerged( 3, 1000 + 1000 + 2000 );

    table.GetCell( 1, 0 )->SetSelected();
    DeleteColumns( TOOL_EVENT() );
    checkMerged( 2, 1000 + 2000 );
}


BOOST_AUTO_TEST_SUITE_END()
