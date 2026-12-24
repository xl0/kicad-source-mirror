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
#include <board.h>
#include <pcb_table.h>
#include <pcb_tablecell.h>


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


BOOST_AUTO_TEST_CASE( AddAndDeleteAtMergedCells )
{
    // Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24277
    //
    // Rows and columns added or deleted at merged cells left spans that did not match
    // the table. The board's table is laid out from the centre of its first cell, so it could also move.

    using EDITOR = KI_TEST::TABLE_EDITOR<PCB_TABLE, PCB_TABLECELL>;

    const VECTOR2I pos( 5000, 7000 );

    for( const EDA_ANGLE& angle : { ANGLE_0, ANGLE_90 } )
    {
        BOOST_TEST_CONTEXT( "Angle " << angle.AsDegrees() )
        {
            BOARD                      board;
            std::unique_ptr<PCB_TABLE> table = std::make_unique<PCB_TABLE>( &board );

            table->SetColCount( 3 );

            for( int ii = 0; ii < 9; ++ii )
                table->AddCell( new PCB_TABLECELL( table.get() ) );

            for( int ii = 0; ii < 3; ++ii )
            {
                table->SetColWidth( ii, 1000 );
                table->SetRowHeight( ii, 100 );
            }

            table->GetCell( 0, 0 )->SetEnd( VECTOR2I( 1000, 100 ) );
            table->Normalize();
            table->Rotate( VECTOR2I( 0, 0 ), angle );
            table->SetPosition( pos );

            EDITOR editor( std::move( table ) );

            editor.Run( &EDITOR::doMergeCells, 0, 0, 1, 1 );
            editor.Table().Normalize();
            editor.Table().SetPosition( pos );
            BOOST_REQUIRE_EQUAL( editor.Layout(), "00+01+10+11[2x2] - 02 | - - 12 | 20 21 22" );

            editor.Run( &EDITOR::doAddColumnAfter, 2, 0 );
            BOOST_CHECK_EQUAL( editor.Layout(), "00+01+10+11[3x2] - - 02 | - - - 12 | 20 . 21 22" );
            BOOST_CHECK_EQUAL( editor.Table().GetPosition(), pos );

            editor.Run( &EDITOR::doAddRowAbove, 0, 0 );
            BOOST_CHECK_EQUAL( editor.Layout(), ". . . . | 00+01+10+11[3x2] - - 02 | - - - 12 | 20 . 21 22" );
            BOOST_CHECK_EQUAL( editor.Table().GetPosition(), pos );

            editor.Run( &EDITOR::doDeleteRows, 0, 0 );
            editor.Run( &EDITOR::doDeleteColumns, 2, 0 );
            BOOST_CHECK_EQUAL( editor.Layout(), "00+01+10+11[2x2] - 02 | - - 12 | . 21 22" );
            BOOST_CHECK_EQUAL( editor.Table().GetPosition(), pos );

            editor.Run( &EDITOR::doDeleteRows, 0, 2 );
            BOOST_CHECK_EQUAL( editor.Layout(), "00+01+10+11[2x1] - 12 | . 21 22" );
            BOOST_CHECK_EQUAL( editor.Table().GetPosition(), pos );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
