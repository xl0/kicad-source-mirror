/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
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

/**
 * @file
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/17977
 *
 * A pin dragged away from a wire at a right angle to it kept a stub, instead of a wire straight out of the pin.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <lib_symbol.h>
#include <sch_bus_entry.h>
#include <sch_item_alignment.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_pin.h>
#include <sch_symbol.h>


static const int      GRID = schIUScale.MilsToIU( 50 );
static const VECTOR2I CENTER( 40 * GRID, 40 * GRID );


struct DRAG_BEND_FIXTURE
{
    SCH_LINE* addWire( const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        SCH_LINE* line = new SCH_LINE( aStart, LAYER_WIRE );
        line->SetEndPoint( aEnd );
        m_screen.Append( line );
        return line;
    }

    /// A symbol with pins 3 grid units left and right of aPos, unless rotated
    SCH_SYMBOL* addSymbol( const VECTOR2I& aPos, int aOrientation = SYM_ORIENT_0 )
    {
        LIB_SYMBOL libSymbol( wxS( "R" ) );

        for( int x : { -3 * GRID, 3 * GRID } )
        {
            SCH_PIN* pin = new SCH_PIN( &libSymbol );
            pin->SetPosition( VECTOR2I( x, 0 ) );
            pin->SetOrientation( x < 0 ? PIN_ORIENTATION::PIN_RIGHT : PIN_ORIENTATION::PIN_LEFT );
            pin->SetNumber( x < 0 ? wxS( "1" ) : wxS( "2" ) );
            libSymbol.AddDrawItem( pin );
        }

        SCH_SYMBOL* symbol = new SCH_SYMBOL( libSymbol, libSymbol.GetLibId(), nullptr, 1, 0, aPos );
        symbol->SetOrientation( aOrientation );
        m_screen.Append( symbol );
        return symbol;
    }

    /// Bend a wire from aOldPin, 12 grid units long, like the drag does, with a stub of one grid unit at the pin
    void bendWire( const VECTOR2I& aOldPin, const VECTOR2I& aNewPin, const VECTOR2I& aAlong )
    {
        m_joint = aNewPin + aAlong * GRID;
        m_corner = aOldPin + aAlong * GRID;
        m_bend = { addWire( aNewPin, m_joint ), addWire( m_joint, m_corner ),
                   addWire( m_corner, aOldPin + aAlong * 12 * GRID ) };
        m_bend.m_line->SetFlags( STARTPOINT );
    }

    void checkCorners( const VECTOR2I& aJoint, const VECTOR2I& aCorner )
    {
        BOOST_CHECK_EQUAL( m_bend.m_line->GetEndPoint(), aJoint );
        BOOST_CHECK_EQUAL( m_bend.m_bend->GetStartPoint(), aJoint );
        BOOST_CHECK_EQUAL( m_bend.m_bend->GetEndPoint(), aCorner );
        BOOST_CHECK_EQUAL( m_bend.m_rest->GetStartPoint(), aCorner );
    }

    void checkStraight( const VECTOR2I& aCorner )
    {
        m_bend.StraightenAtPin( &m_screen );
        checkCorners( m_bend.m_line->GetStartPoint(), aCorner );
        m_bend.Restore();
        checkCorners( m_joint, m_corner );
    }

    void checkStub()
    {
        m_bend.StraightenAtPin( &m_screen );
        checkCorners( m_joint, m_corner );
    }

    SCH_SCREEN    m_screen;
    SCH_DRAG_BEND m_bend;
    VECTOR2I      m_joint;
    VECTOR2I      m_corner;
};


BOOST_AUTO_TEST_SUITE( Issue17977DragBendAtPin )


BOOST_AUTO_TEST_CASE( SymbolPins )
{
    for( int orientation : { SYM_ORIENT_0, SYM_ORIENT_90, SYM_ORIENT_180, SYM_ORIENT_270 } )
    {
        BOOST_TEST_CONTEXT( "orientation " << orientation )
        {
            DRAG_BEND_FIXTURE f;
            const VECTOR2I    pin = f.addSymbol( CENTER, orientation )->GetPins( nullptr )[0]->GetPosition();
            const VECTOR2I    outwards = ( pin - CENTER ) / 3;
            const VECTOR2I    along( abs( outwards.y ) / GRID, abs( outwards.x ) / GRID );

            f.bendWire( pin + outwards * 5, pin, along );
            f.checkStraight( pin + outwards * 5 );

            // Here the wire would go through the symbol
            f.bendWire( pin - outwards * 2, pin, along );
            f.checkStub();
        }
    }
}


BOOST_AUTO_TEST_CASE( SheetPins )
{
    const std::vector<std::pair<SHEET_SIDE, VECTOR2I>> sides = { { SHEET_SIDE::LEFT, { -1, 0 } },
                                                                 { SHEET_SIDE::RIGHT, { 1, 0 } },
                                                                 { SHEET_SIDE::TOP, { 0, -1 } },
                                                                 { SHEET_SIDE::BOTTOM, { 0, 1 } } };

    for( const auto& [side, outwards] : sides )
    {
        BOOST_TEST_CONTEXT( "side " << static_cast<int>( side ) )
        {
            DRAG_BEND_FIXTURE f;
            const VECTOR2I    size( 20 * GRID, 20 * GRID );
            SCH_SHEET*        sheet = new SCH_SHEET( nullptr, CENTER, size );
            SCH_SHEET_PIN*    sheetPin = new SCH_SHEET_PIN( sheet, CENTER + size / 2, wxS( "P" ) );

            sheetPin->SetSide( side );
            sheet->AddPin( sheetPin );
            f.m_screen.Append( sheet );

            const VECTOR2I pin = sheetPin->GetPosition();
            const VECTOR2I oldPin = pin + outwards * 5 * GRID;

            f.bendWire( oldPin, pin, VECTOR2I( abs( outwards.y ), abs( outwards.x ) ) );
            f.checkStraight( oldPin );
        }
    }
}


BOOST_FIXTURE_TEST_CASE( KeepsClearOfOtherPins, DRAG_BEND_FIXTURE )
{
    const VECTOR2I pin = CENTER + VECTOR2I( 3 * GRID, 0 );

    addSymbol( CENTER );
    addSymbol( CENTER + VECTOR2I( 10 * GRID, 0 ) );
    bendWire( pin + VECTOR2I( 20 * GRID, 0 ), pin, VECTOR2I( 0, 1 ) );
    checkStub();
}


/// The corner must not connect to a diagonal wire of another net
BOOST_FIXTURE_TEST_CASE( KeepsCornerOffOtherWire, DRAG_BEND_FIXTURE )
{
    const VECTOR2I pin = CENTER + VECTOR2I( 3 * GRID, 0 );
    const VECTOR2I oldPin = pin + VECTOR2I( 5 * GRID, 0 );

    addSymbol( CENTER );
    addWire( oldPin - VECTOR2I( 2 * GRID, 2 * GRID ), oldPin + VECTOR2I( 2 * GRID, 2 * GRID ) );
    bendWire( oldPin, pin, VECTOR2I( 0, 1 ) );
    checkStub();
}


/// The bend follows the pin along the wire, but a label must not come off
BOOST_FIXTURE_TEST_CASE( KeepsLabel, DRAG_BEND_FIXTURE )
{
    const VECTOR2I pin = CENTER + VECTOR2I( 3 * GRID, 0 );
    const VECTOR2I oldPin = pin + VECTOR2I( 5 * GRID, 0 );
    SCH_SYMBOL*    symbol = addSymbol( CENTER );

    m_screen.Append( new SCH_LABEL( oldPin + VECTOR2I( 0, 4 * GRID ), wxS( "L" ) ) );
    bendWire( oldPin, pin, VECTOR2I( 0, 1 ) );

    for( int y : { 2, 6 } )
    {
        const VECTOR2I offset( 0, y * GRID );

        symbol->SetPosition( CENTER + offset );
        m_bend.m_line->SetStartPoint( pin + offset );

        if( y < 4 )
            checkStraight( oldPin + offset );
        else
            checkStub();
    }
}


/// The straight wire gets clear of a pin on the stub, but a label selected with the symbol has to stay on the wire
BOOST_FIXTURE_TEST_CASE( PinOrLabelOnStub, DRAG_BEND_FIXTURE )
{
    const VECTOR2I pin = CENTER + VECTOR2I( 3 * GRID, 0 );

    addSymbol( CENTER );
    bendWire( pin + VECTOR2I( 5 * GRID, 0 ), pin, VECTOR2I( 0, 1 ) );
    addSymbol( m_joint + VECTOR2I( 3 * GRID, 0 ) );
    checkStraight( pin + VECTOR2I( 5 * GRID, 0 ) );

    m_screen.Append( new SCH_LABEL( m_joint, wxS( "L" ) ) );
    checkStub();
}


/// If the symbol is turned during the drag, a straight wire would short its pins
BOOST_FIXTURE_TEST_CASE( TurnedSymbol, DRAG_BEND_FIXTURE )
{
    const VECTOR2I toPin( 3 * GRID, 0 );
    SCH_SYMBOL*    symbol = addSymbol( CENTER );

    bendWire( CENTER + toPin * 2, CENTER + toPin, VECTOR2I( 0, 1 ) );
    m_bend.StraightenAtPin( &m_screen );

    symbol->SetOrientation( SYM_ORIENT_180 );
    m_bend.m_line->SetStartPoint( CENTER - toPin );
    m_bend.Restore();
    checkStub();
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/19621
 *
 * The wire goes straight out of the pin that stays in place, too, instead of having the bend near the dragged end.
 */
struct FIXED_PIN_FIXTURE : public DRAG_BEND_FIXTURE
{
    FIXED_PIN_FIXTURE()
    {
        addSymbol( CENTER, SYM_ORIENT_90 );
        m_pin = CENTER + VECTOR2I( 0, 3 * GRID );
    }

    /// Drag the end of a horizontal wire, 12 grid units left of the pin, by aDelta
    void drag( const VECTOR2I& aDelta )
    {
        const VECTOR2I oldEnd = m_pin - VECTOR2I( 12 * GRID, 0 );

        bendWire( oldEnd, oldEnd + VECTOR2I( 0, aDelta.y ), VECTOR2I( 1, 0 ) );
        m_bend.m_line->SetStartPoint( oldEnd + aDelta );
    }

    void checkStraightAtFixedPin()
    {
        m_bend.StraightenAtPin( &m_screen );
        checkCorners( VECTOR2I( m_pin.x, m_joint.y ), m_pin );
        m_bend.Restore();
        checkCorners( m_joint, m_corner );
    }

    VECTOR2I m_pin;
};


BOOST_FIXTURE_TEST_CASE( FixedPin, FIXED_PIN_FIXTURE )
{
    // Up to the bend, to below the pin and beyond it
    for( int x : { 0, 1, 12, 15 } )
    {
        BOOST_TEST_CONTEXT( "dragged by " << x )
        {
            drag( VECTOR2I( x * GRID, 5 * GRID ) );
            checkStraightAtFixedPin();
            m_screen.Remove( m_bend.m_line );
            m_screen.Remove( m_bend.m_bend );
            m_screen.Remove( m_bend.m_rest );
        }
    }

    // Here the wire would go through the symbol
    drag( VECTOR2I( 0, -2 * GRID ) );
    checkStub();
}


BOOST_FIXTURE_TEST_CASE( FixedPinKeepsBusEntry, FIXED_PIN_FIXTURE )
{
    drag( VECTOR2I( 0, 5 * GRID ) );
    m_screen.Append( new SCH_BUS_WIRE_ENTRY( m_pin - VECTOR2I( 4 * GRID, 0 ) ) );
    checkStub();
}


BOOST_FIXTURE_TEST_CASE( FixedPinKeepsClearOfSheet, FIXED_PIN_FIXTURE )
{
    SCH_SHEET* sheet = new SCH_SHEET( nullptr, m_pin + VECTOR2I( -8 * GRID, 2 * GRID ),
                                      VECTOR2I( 4 * GRID, 6 * GRID ) );
    m_screen.Append( sheet );
    drag( VECTOR2I( 0, 5 * GRID ) );
    checkStub();
}


/// The dragged sheet is below the pin that stays in place, the RTree has it at its old place
BOOST_FIXTURE_TEST_CASE( FixedPinKeepsClearOfDraggedSheet, FIXED_PIN_FIXTURE )
{
    SCH_SHEET* sheet = new SCH_SHEET( nullptr, m_pin + VECTOR2I( 20 * GRID, 0 ), VECTOR2I( 8 * GRID, 6 * GRID ) );
    m_screen.Append( sheet );
    sheet->SetFlags( IS_MOVING );
    sheet->Move( VECTOR2I( -24 * GRID, 2 * GRID ) );
    drag( VECTOR2I( 12 * GRID, 10 * GRID ) );
    checkStub();
}


BOOST_AUTO_TEST_SUITE_END()
