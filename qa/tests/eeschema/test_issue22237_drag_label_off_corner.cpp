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
#include <sch_junction.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_pin.h>
#include <sch_symbol.h>


struct DRAG_OFF_CORNER_FIXTURE
{
    template <typename T>
    T* Add( T* aItem )
    {
        m_screen.Append( aItem );
        return aItem;
    }

    SCH_LINE* AddLine( const VECTOR2I& aStart, const VECTOR2I& aEnd, int aLayer )
    {
        SCH_LINE* line = new SCH_LINE( aStart, aLayer );
        line->SetEndPoint( aEnd );
        return Add( line );
    }

    bool Stays( const SCH_LINE* aLine, const SCH_ITEM* aDragged )
    {
        return LineEndStaysInDrag( &m_screen, aLine, m_corner, aDragged );
    }

    SCH_SCREEN     m_screen;
    const VECTOR2I m_corner{ 0, 0 };
    const VECTOR2I m_left{ -254000, 0 };
    const VECTOR2I m_below{ 0, 254000 };
};


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/22237
 *
 * Dragging a label off a corner of a wire or bus dragged the corner along.
 */
BOOST_FIXTURE_TEST_SUITE( Issue22237DragLabelOffCorner, DRAG_OFF_CORNER_FIXTURE )


BOOST_AUTO_TEST_CASE( Corner )
{
    for( int layer : { LAYER_WIRE, LAYER_BUS } )
    {
        BOOST_TEST_CONTEXT( "layer " << layer )
        {
            m_screen.Clear();

            SCH_LINE*  first = AddLine( m_left, m_corner, layer );
            SCH_LABEL* label = Add( new SCH_LABEL( m_corner, wxT( "A" ) ) );

            // A free end follows the label
            BOOST_CHECK( !Stays( first, label ) );

            // Crossing the corner without ending there is no connection
            AddLine( m_corner - m_below, m_below, layer );
            BOOST_CHECK( !Stays( first, label ) );

            // Nor is a line of the other kind
            AddLine( m_corner, m_below, layer == LAYER_WIRE ? LAYER_BUS : LAYER_WIRE );
            BOOST_CHECK( !Stays( first, label ) );

            SCH_LINE* second = AddLine( m_corner, m_below, layer );
            BOOST_CHECK( Stays( first, label ) );
            BOOST_CHECK( Stays( second, label ) );

            // The same goes for bus entries on a bus, which they split.  A wire corner at an entry follows it.
            SCH_BUS_WIRE_ENTRY* entry = Add( new SCH_BUS_WIRE_ENTRY( m_corner ) );
            BOOST_CHECK_EQUAL( Stays( first, entry ), layer == LAYER_BUS );
            BOOST_CHECK_EQUAL( Stays( second, entry ), layer == LAYER_BUS );
            BOOST_CHECK( Stays( first, label ) );

            // The wire added for another label dragged off this corner doesn't count
            SCH_LINE* added = AddLine( m_corner, m_corner, layer );
            added->SetFlags( IS_NEW | SELECTED_BY_DRAG | STARTPOINT );
            BOOST_CHECK( Stays( first, label ) );

            // Dragging a line at the corner takes the other one and the label along
            second->SetFlags( SELECTED );
            BOOST_CHECK( !Stays( first, label ) );
            BOOST_CHECK( !Stays( second, label ) );
            second->ClearFlags( SELECTED );

            // Only labels and bus entries can be connected in the middle of a line
            SCH_JUNCTION* junction = Add( new SCH_JUNCTION( m_corner ) );
            BOOST_CHECK( !Stays( first, junction ) );

            // A junction at the corner makes no difference
            BOOST_CHECK( Stays( first, label ) );
            BOOST_CHECK_EQUAL( Stays( first, entry ), layer == LAYER_BUS );
            BOOST_CHECK_EQUAL( Stays( second, entry ), layer == LAYER_BUS );
        }
    }
}


BOOST_AUTO_TEST_CASE( BusEntry )
{
    SCH_LINE*           wire = AddLine( m_left, m_corner, LAYER_WIRE );
    SCH_LABEL*          label = Add( new SCH_LABEL( m_corner, wxT( "A" ) ) );
    SCH_BUS_WIRE_ENTRY* entry = Add( new SCH_BUS_WIRE_ENTRY( m_corner ) );

    BOOST_CHECK( Stays( wire, label ) );

    // The wire is stretched when the entry is dragged
    BOOST_CHECK( !Stays( wire, entry ) );
}


BOOST_AUTO_TEST_CASE( Pins )
{
    SCH_LINE*  wire = AddLine( m_left, m_corner, LAYER_WIRE );
    SCH_LABEL* label = Add( new SCH_LABEL( m_corner, wxT( "A" ) ) );

    SCH_SHEET*     sheet = new SCH_SHEET( nullptr, m_corner, VECTOR2I( 254000, 254000 ) );
    SCH_SHEET_PIN* sheetPin = new SCH_SHEET_PIN( sheet, m_corner, wxT( "P" ) );

    sheet->AddPin( sheetPin );
    Add( sheet );
    BOOST_REQUIRE( sheetPin->GetPosition() == m_corner );
    BOOST_CHECK( Stays( wire, label ) );

    sheet->SetFlags( SELECTED );
    BOOST_CHECK( !Stays( wire, label ) );

    m_screen.Remove( sheet );
    delete sheet;
    BOOST_CHECK( !Stays( wire, label ) );

    LIB_SYMBOL libSymbol( wxT( "S" ) );
    SCH_PIN*   libPin = new SCH_PIN( &libSymbol );

    libPin->SetNumber( wxT( "1" ) );
    libSymbol.AddDrawItem( libPin );

    SCH_SYMBOL* symbol = Add( new SCH_SYMBOL( libSymbol, libSymbol.GetLibId(), nullptr, 1, 0, m_corner ) );
    BOOST_CHECK( Stays( wire, label ) );

    symbol->SetFlags( SELECTED );
    BOOST_CHECK( !Stays( wire, label ) );
}


BOOST_AUTO_TEST_SUITE_END()
