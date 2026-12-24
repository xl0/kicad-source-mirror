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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <sch_bus_entry.h>
#include <sch_item_alignment.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_pin.h>


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/22237
 *
 * Dragging a label off a corner of a wire or bus dragged the corner along.
 */
BOOST_AUTO_TEST_CASE( Issue22237DragLabelOffCorner )
{
    const VECTOR2I corner( 0, 0 );

    for( int layer : { LAYER_WIRE, LAYER_BUS } )
    {
        BOOST_TEST_CONTEXT( "layer " << layer )
        {
            SCH_SCREEN          screen;
            SCH_LINE*           first = new SCH_LINE( corner, layer );
            SCH_LINE*           second = new SCH_LINE( corner, layer );
            SCH_LABEL*          label = new SCH_LABEL( corner, wxT( "A" ) );
            SCH_BUS_WIRE_ENTRY* entry = new SCH_BUS_WIRE_ENTRY( corner );
            SCH_SHEET*          sheet = new SCH_SHEET( nullptr, corner, VECTOR2I( 254000, 254000 ) );

            first->SetEndPoint( VECTOR2I( -254000, 0 ) );
            second->SetEndPoint( VECTOR2I( 0, 254000 ) );
            sheet->AddPin( new SCH_SHEET_PIN( sheet, corner, wxT( "P" ) ) );

            auto stays =
                    [&]( SCH_ITEM* aDragged )
                    {
                        return LineEndStaysInDrag( &screen, first, corner, aDragged );
                    };

            screen.Append( first );
            screen.Append( label );
            BOOST_CHECK( !stays( label ) ); // A free end follows

            for( SCH_ITEM* holder : std::initializer_list<SCH_ITEM*>{ sheet, entry, second } )
            {
                screen.Append( holder );
                BOOST_CHECK( stays( label ) );

                // Something that is dragged too doesn't hold the line
                holder->SetFlags( SELECTED );
                BOOST_CHECK( !stays( label ) );
                holder->ClearFlags( SELECTED );
                screen.Remove( holder );
            }

            // The new half of a line split for another label holds the corner, a wire added for a label doesn't
            screen.Append( second );
            second->SetFlags( IS_NEW );
            BOOST_CHECK( stays( label ) );
            second->SetFlags( SELECTED_BY_DRAG );
            BOOST_CHECK( !stays( label ) );
            second->ClearFlags( IS_NEW | SELECTED_BY_DRAG );
            screen.Remove( second );

            // A corner at a bus entry follows the entry on wires, but not on buses
            screen.Append( second );
            screen.Append( entry );
            BOOST_CHECK_EQUAL( stays( entry ), layer == LAYER_BUS );
            BOOST_CHECK( stays( label ) );

            delete sheet;
        }
    }
}
