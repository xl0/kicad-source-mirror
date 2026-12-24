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
 * If a pin with a wire at a right angle to it is dragged away from the wire, the wire has to go straight out of the
 * pin to where the pin was, rather than keep a stub at the pin. This must neither take a label off the wire nor connect
 * the wire to another one.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <lib_symbol.h>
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


/// A screen with a wire that was bent by dragging its start from oldPin, in the way it is done for all wires
struct DRAG_BEND_FIXTURE
{
    SCH_LINE* addWire( const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        SCH_LINE* line = new SCH_LINE( aStart, LAYER_WIRE );
        line->SetEndPoint( aEnd );
        m_screen.Append( line );
        return line;
    }

    /// A symbol like a resistor with pins 3 grid units left and right of aPos, unless rotated
    SCH_SYMBOL* addSymbol( const VECTOR2I& aPos, int aOrientation, bool aSelected )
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

        if( aSelected )
            symbol->SetSelected();

        m_screen.Append( symbol );
        return symbol;
    }

    /// @param aAlong Unit vector along the wire, from the pin to the fixed end, which is 12 grid units away
    void bendWire( const VECTOR2I& aOldPin, const VECTOR2I& aNewPin, const VECTOR2I& aAlong )
    {
        const VECTOR2I corner = aOldPin + aAlong * GRID;
        const VECTOR2I joint = aAlong.x ? VECTOR2I( corner.x, aNewPin.y ) : VECTOR2I( aNewPin.x, corner.y );

        m_bend = { addWire( aNewPin, joint ), addWire( joint, corner ), addWire( corner, aOldPin + aAlong * 12 * GRID ),
                   joint, corner };
        m_bend.m_line->SetFlags( STARTPOINT );
    }

    SCH_LABEL* addLabel( const VECTOR2I& aPos )
    {
        SCH_LABEL* label = new SCH_LABEL( aPos, wxS( "L" ) );
        label->SetFlags( SELECTED_BY_DRAG );
        m_screen.Append( label );
        return label;
    }

    /// Place the bend, compare the corners from the pin to the fixed end, and make it ready for the next step again
    void check( const VECTOR2I& aJoint, const VECTOR2I& aCorner )
    {
        const VECTOR2I pin = m_bend.m_line->GetStartPoint();
        const VECTOR2I fixedEnd = m_bend.m_rest->GetEndPoint();

        const VECTOR2I joint = m_bend.m_line->GetEndPoint();
        const VECTOR2I corner = m_bend.m_rest->GetStartPoint();

        std::vector<SCH_DRAG_BEND> bends = { m_bend };
        PlaceDragBends( &m_screen, bends );

        BOOST_CHECK_EQUAL( m_bend.m_line->GetStartPoint(), pin );
        BOOST_CHECK_EQUAL( m_bend.m_line->GetEndPoint(), aJoint );
        BOOST_CHECK_EQUAL( m_bend.m_bend->GetStartPoint(), aJoint );
        BOOST_CHECK_EQUAL( m_bend.m_bend->GetEndPoint(), aCorner );
        BOOST_CHECK_EQUAL( m_bend.m_rest->GetStartPoint(), aCorner );
        BOOST_CHECK_EQUAL( m_bend.m_rest->GetEndPoint(), fixedEnd );

        RestoreDragBends( bends );

        BOOST_CHECK_EQUAL( m_bend.m_line->GetStartPoint(), pin );
        BOOST_CHECK_EQUAL( m_bend.m_line->GetEndPoint(), joint );
        BOOST_CHECK_EQUAL( m_bend.m_bend->GetStartPoint(), joint );
        BOOST_CHECK_EQUAL( m_bend.m_bend->GetEndPoint(), corner );
        BOOST_CHECK_EQUAL( m_bend.m_rest->GetStartPoint(), corner );
    }

    SCH_SCREEN    m_screen;
    SCH_DRAG_BEND m_bend;
};


BOOST_AUTO_TEST_SUITE( Issue17977DragBendAtPin )


BOOST_AUTO_TEST_CASE( SymbolPins )
{
    for( int orientation : { SYM_ORIENT_0, SYM_ORIENT_90, SYM_ORIENT_180, SYM_ORIENT_270, SYM_MIRROR_Y } )
    {
        for( int pinIndex : { 0, 1 } )
        {
            for( int distance : { -5, 5 } )
            {
                BOOST_TEST_CONTEXT( "orientation " << orientation << " pin " << pinIndex << " distance " << distance )
                {
                    DRAG_BEND_FIXTURE f;
                    SCH_SYMBOL*       symbol = f.addSymbol( CENTER, orientation, true );
                    const VECTOR2I    pin = symbol->GetPins( nullptr )[pinIndex]->GetPosition();
                    const VECTOR2I    outwards = ( pin - CENTER ) / ( 3 * GRID );
                    const VECTOR2I    along( abs( outwards.y ), abs( outwards.x ) );
                    const VECTOR2I    oldPin = pin + outwards * distance * GRID;

                    f.bendWire( oldPin, pin, along );

                    if( distance > 0 )
                        f.check( pin, oldPin );
                    else    // The wire would go through the symbol
                        f.check( pin + along * GRID, oldPin + along * GRID );
                }
            }
        }
    }
}


BOOST_AUTO_TEST_CASE( SheetPins )
{
    const VECTOR2I size( 20 * GRID, 20 * GRID );

    const std::vector<std::pair<SHEET_SIDE, VECTOR2I>> sides = { { SHEET_SIDE::LEFT, { -1, 0 } },
                                                                 { SHEET_SIDE::RIGHT, { 1, 0 } },
                                                                 { SHEET_SIDE::TOP, { 0, -1 } },
                                                                 { SHEET_SIDE::BOTTOM, { 0, 1 } } };

    for( const auto& [side, outwards] : sides )
    {
        for( int distance : { -5, 5 } )
        {
            BOOST_TEST_CONTEXT( "side " << static_cast<int>( side ) << " distance " << distance )
            {
                DRAG_BEND_FIXTURE f;
                SCH_SHEET*        sheet = new SCH_SHEET( nullptr, CENTER, size );
                SCH_SHEET_PIN*    sheetPin = new SCH_SHEET_PIN( sheet, CENTER + size / 2, wxS( "P" ) );

                sheetPin->SetSide( side );
                sheet->AddPin( sheetPin );
                sheet->SetSelected();
                f.m_screen.Append( sheet );

                const VECTOR2I pin = sheetPin->GetPosition();
                const VECTOR2I along( abs( outwards.y ), abs( outwards.x ) );
                const VECTOR2I oldPin = pin + outwards * distance * GRID;

                f.bendWire( oldPin, pin, along );

                if( distance > 0 )
                    f.check( pin, oldPin );
                else
                    f.check( pin + along * GRID, oldPin + along * GRID );
            }
        }
    }
}


/// The bend stays in line with the pin if that is moved along the wire as well, and back
BOOST_FIXTURE_TEST_CASE( FollowsPin, DRAG_BEND_FIXTURE )
{
    SCH_SYMBOL*    symbol = addSymbol( CENTER, SYM_ORIENT_0, true );
    const VECTOR2I pin = CENTER + VECTOR2I( 3 * GRID, 0 );
    const VECTOR2I oldPin = pin + VECTOR2I( 5 * GRID, 0 );

    bendWire( oldPin, pin, VECTOR2I( 0, 1 ) );

    // 12: in line with the fixed end
    for( int y : { 3, -4, 12, 0 } )
    {
        const VECTOR2I offset( 0, y * GRID );

        symbol->SetPosition( CENTER + offset );
        m_bend.m_line->SetStartPoint( pin + offset );
        check( pin + offset, oldPin + offset );
    }
}


/// The wire must not go over connection points of something else
BOOST_AUTO_TEST_CASE( KeepsClear )
{
    const VECTOR2I pin = CENTER + VECTOR2I( 3 * GRID, 0 );
    const VECTOR2I oldPin = pin + VECTOR2I( 20 * GRID, 0 );
    const VECTOR2I step( 0, GRID );

    for( bool selected : { true, false } )
    {
        DRAG_BEND_FIXTURE f;
        f.addSymbol( CENTER, SYM_ORIENT_0, true );
        SCH_SYMBOL* other = f.addSymbol( CENTER + VECTOR2I( 10 * GRID, 0 ), SYM_ORIENT_0, selected );
        f.bendWire( oldPin, pin, VECTOR2I( 0, 1 ) );
        f.check( pin + step, oldPin + step );

        // It is straight again once the way is free
        other->Move( VECTOR2I( 0, -10 * GRID ) );
        f.check( pin, oldPin );
    }

    // A wire that would be hit by the corner
    DRAG_BEND_FIXTURE f;
    f.addSymbol( CENTER, SYM_ORIENT_0, true );
    f.addWire( oldPin - VECTOR2I( GRID, 0 ), oldPin + VECTOR2I( GRID, 0 ) );
    f.bendWire( oldPin, pin, VECTOR2I( 0, 1 ) );
    f.check( pin + step, oldPin + step );
}


/// A bend that has to stay where it is can be in the way of one that was in order until then
BOOST_FIXTURE_TEST_CASE( SeveralBends, DRAG_BEND_FIXTURE )
{
    const VECTOR2I along( 0, 1 );
    const VECTOR2I step( 0, GRID );
    const VECTOR2I drag( 20 * GRID, 0 );
    const VECTOR2I pin1 = CENTER + VECTOR2I( 3 * GRID, 0 );
    const VECTOR2I pin2 = pin1 + step - VECTOR2I( GRID, 0 );

    addSymbol( CENTER, SYM_ORIENT_0, true );
    addSymbol( pin2 - VECTOR2I( 3 * GRID, 0 ), SYM_ORIENT_0, true );
    bendWire( pin2 + drag + VECTOR2I( 5 * GRID, 0 ), pin2, along );

    const SCH_DRAG_BEND second = m_bend;
    bendWire( pin1 + drag, pin1, along );

    std::vector<SCH_DRAG_BEND> bends = { second, m_bend };

    PlaceDragBends( &m_screen, bends );
    BOOST_CHECK( second.m_line->IsNull() );
    BOOST_CHECK( m_bend.m_line->IsNull() );
    RestoreDragBends( bends );

    // In the way of the first one only
    addSymbol( CENTER + VECTOR2I( 10 * GRID, 0 ), SYM_ORIENT_0, false );
    PlaceDragBends( &m_screen, bends );

    BOOST_CHECK_EQUAL( m_bend.m_rest->GetStartPoint(), m_bend.m_corner );
    BOOST_CHECK_EQUAL( second.m_rest->GetStartPoint(), second.m_corner );
}


/// A label must stay on the wire if the pin goes past it, also if the pin is then moved to the side
BOOST_AUTO_TEST_CASE( KeepsLabels )
{
    const VECTOR2I pin = CENTER + VECTOR2I( 3 * GRID, 0 );
    const VECTOR2I oldPin = pin + VECTOR2I( 5 * GRID, 0 );
    const VECTOR2I step( 0, GRID );

    for( int labelY : { 1, 3 } )
    {
        BOOST_TEST_CONTEXT( "label " << labelY )
        {
            DRAG_BEND_FIXTURE f;
            SCH_SYMBOL*       symbol = f.addSymbol( CENTER, SYM_ORIENT_0, true );
            SCH_LABEL*        label = f.addLabel( oldPin + step * labelY );

            f.bendWire( oldPin, pin, VECTOR2I( 0, 1 ) );

            auto movePin =
                    [&]( int aX, int aY )
                    {
                        const VECTOR2I offset( aX * GRID, aY * GRID );

                        symbol->SetPosition( CENTER + offset );
                        f.m_bend.m_line->SetStartPoint( pin + offset );
                        f.m_bend.m_line->SetEndPoint( pin + step + VECTOR2I( offset.x, 0 ) );
                        f.m_bend.m_bend->SetStartPoint( f.m_bend.m_line->GetEndPoint() );
                        return offset;
                    };

            for( int y : { 0, -4, labelY } )
            {
                const VECTOR2I offset = movePin( 0, y );
                f.check( pin + offset, oldPin + offset );
            }

            for( int x : { 0, 3 } )
            {
                const VECTOR2I offset = movePin( x, 6 );
                f.check( pin + step + VECTOR2I( offset.x, 0 ), oldPin + step );
            }

            f.check( pin + movePin( 3, 0 ), oldPin );

            BOOST_CHECK_EQUAL( label->GetPosition(), oldPin + step * labelY );
        }
    }

    // A label where the wire would cross another one could connect the two
    DRAG_BEND_FIXTURE f;
    const VECTOR2I    crossing = pin + VECTOR2I( 2 * GRID, 0 );

    f.addSymbol( CENTER, SYM_ORIENT_0, true );
    f.addWire( crossing - step * 5, crossing + step * 5 );
    f.addLabel( crossing );
    f.bendWire( oldPin, pin, VECTOR2I( 0, 1 ) );
    f.check( pin + step, oldPin + step );
}


/// If the symbol is turned, the wires of its pins must not be laid out onto each other
BOOST_FIXTURE_TEST_CASE( TurnedSymbol, DRAG_BEND_FIXTURE )
{
    const VECTOR2I toPin2( 3 * GRID, 0 );
    const VECTOR2I drag( -5 * GRID, 2 * GRID );
    const VECTOR2I oldPin1 = CENTER - toPin2;
    const VECTOR2I oldPin2 = CENTER + toPin2;
    SCH_SYMBOL*    symbol = addSymbol( CENTER + drag, SYM_ORIENT_0, true );

    // Pin 1 has a wire in line with it, pin 2 one at a right angle
    bendWire( oldPin1, oldPin1 + drag, VECTOR2I( -1, 0 ) );
    const SCH_DRAG_BEND first = m_bend;
    bendWire( oldPin2, oldPin2 + drag, VECTOR2I( 0, 1 ) );

    std::vector<SCH_DRAG_BEND> bends = { first, m_bend };
    PlaceDragBends( &m_screen, bends );

    // Turning moves the dragged ends of the wires with the pins, but no other end
    symbol->SetOrientation( SYM_ORIENT_180 );
    first.m_line->SetStartPoint( oldPin2 + drag );
    m_bend.m_line->SetStartPoint( oldPin1 + drag );

    auto check =
            [&]()
            {
                RestoreDragBends( bends );

                std::vector<VECTOR2I> before;

                for( const SCH_DRAG_BEND& bend : bends )
                {
                    before.push_back( bend.m_line->GetEndPoint() );
                    before.push_back( bend.m_rest->GetStartPoint() );
                }

                PlaceDragBends( &m_screen, bends );

                for( size_t ii = 0; ii < bends.size(); ++ii )
                {
                    BOOST_CHECK_EQUAL( bends[ii].m_line->GetEndPoint(), before[2 * ii] );
                    BOOST_CHECK_EQUAL( bends[ii].m_bend->GetStartPoint(), before[2 * ii] );
                    BOOST_CHECK_EQUAL( bends[ii].m_bend->GetEndPoint(), before[2 * ii + 1] );
                    BOOST_CHECK_EQUAL( bends[ii].m_rest->GetStartPoint(), before[2 * ii + 1] );
                }

                // No end of a part of one wire may be on a part of the other
                for( const SCH_LINE* a : { first.m_line, first.m_bend, first.m_rest } )
                {
                    for( const SCH_LINE* b : { m_bend.m_line, m_bend.m_bend, m_bend.m_rest } )
                    {
                        const SEG segA( a->GetStartPoint(), a->GetEndPoint() );
                        const SEG segB( b->GetStartPoint(), b->GetEndPoint() );

                        BOOST_CHECK( !segA.Contains( segB.A ) && !segA.Contains( segB.B ) );
                        BOOST_CHECK( !segB.Contains( segA.A ) && !segB.Contains( segA.B ) );
                    }
                }
            };

    BOOST_TEST_CONTEXT( "turned" )
    {
        check();
    }

    BOOST_TEST_CONTEXT( "turned and moved to the left" )
    {
        const VECTOR2I left( -GRID, 0 );

        RestoreDragBends( bends );
        symbol->Move( left );
        first.m_line->MoveStart( left );
        m_bend.m_line->MoveStart( left );
        m_bend.m_line->MoveEnd( left );
        m_bend.m_bend->MoveStart( left );
        check();
    }
}


BOOST_AUTO_TEST_SUITE_END()
