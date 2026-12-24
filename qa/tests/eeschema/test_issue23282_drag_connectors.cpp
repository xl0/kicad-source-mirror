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
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23282
 *
 * The wires that a drag adds to keep items connected have to be horizontal and vertical in orthogonal line mode.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <connectivity/conn_text.h>
#include <lib_symbol.h>
#include <project.h>
#include <sch_item_alignment.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_shape.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <settings/settings_manager.h>


struct DRAG_CONNECTOR_FIXTURE
{
    static constexpr int GRID = 12700;

    DRAG_CONNECTOR_FIXTURE()
    {
        m_manager.LoadProject( "" );
        m_schematic = std::make_unique<SCHEMATIC>( &m_manager.Prj() );
        Clear();
    }

    void Clear()
    {
        m_connectors.clear();
        m_schematic->Reset();
        m_path = m_schematic->BuildSheetListSortedByPageNumbers()[0];
        m_screen = m_path.LastScreen();
    }

    static VECTOR2I Pt( int aX, int aY ) { return VECTOR2I( aX * GRID, aY * GRID ); }

    SCH_LINE* AddWire( const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        SCH_LINE* line = new SCH_LINE( aStart, LAYER_WIRE );
        line->SetEndPoint( aEnd );
        m_screen->Append( line );
        return line;
    }

    /// Add a symbol with pins that point away from its body.  Everything is relative to \a aPos
    SCH_SYMBOL* AddSymbol( const VECTOR2I& aPos, const std::vector<std::pair<VECTOR2I, PIN_ORIENTATION>>& aPins,
                           const BOX2I& aBody )
    {
        LIB_SYMBOL libSymbol( wxT( "U" ) );

        for( const auto& [pos, orientation] : aPins )
        {
            SCH_PIN* pin = new SCH_PIN( &libSymbol );
            pin->SetNumber( wxString::Format( wxT( "%d" ), libSymbol.GetPinCount() + 1 ) );
            pin->SetPosition( pos );
            pin->SetOrientation( orientation );
            pin->SetLength( GRID );
            pin->SetType( ELECTRICAL_PINTYPE::PT_PASSIVE );
            libSymbol.AddDrawItem( pin );
        }

        SCH_SHAPE* body = new SCH_SHAPE( SHAPE_T::RECTANGLE, LAYER_DEVICE );
        body->SetPosition( aBody.GetOrigin() );
        body->SetEnd( aBody.GetEnd() );
        libSymbol.AddDrawItem( body );

        SCH_SYMBOL* symbol = new SCH_SYMBOL( libSymbol, libSymbol.GetLibId(), &m_path, 1, 1, aPos );
        m_screen->Append( symbol );
        return symbol;
    }

    /// Add a symbol with an upper pin at \a aPos and a lower one six grid steps below
    SCH_SYMBOL* AddTwoPinSymbol( const VECTOR2I& aPos )
    {
        return AddSymbol( aPos, { { Pt( 0, 0 ), PIN_ORIENTATION::PIN_DOWN }, { Pt( 0, 6 ), PIN_ORIENTATION::PIN_UP } },
                          BOX2I( Pt( -1, 1 ), Pt( 2, 4 ) ) );
    }

    /// Add a symbol with three pins on the left, two grid steps apart, with the middle one at \a aPos
    SCH_SYMBOL* AddThreePinSymbol( const VECTOR2I& aPos )
    {
        return AddSymbol( aPos,
                          { { Pt( 0, -2 ), PIN_ORIENTATION::PIN_RIGHT },
                            { Pt( 0, 0 ), PIN_ORIENTATION::PIN_RIGHT },
                            { Pt( 0, 2 ), PIN_ORIENTATION::PIN_RIGHT } },
                          BOX2I( Pt( 1, -3 ), Pt( 4, 6 ) ) );
    }

    /// Drag items off everything else and lay out the wires, as SCH_MOVE_TOOL does it
    void Drag( const std::vector<SCH_ITEM*>& aItems, const VECTOR2I& aDelta )
    {
        m_schematic->RebuildConnectivity();

        // The nets are still valid after the changes below
        SCH_CONNECTIVITY::RENDER_SCOPE renderScope;

        std::vector<std::pair<SCH_ITEM*, VECTOR2I>> anchors;

        for( SCH_ITEM* item : aItems )
            item->SetFlags( SELECTED | STARTPOINT | ENDPOINT );

        for( SCH_ITEM* item : aItems )
        {
            for( const VECTOR2I& pt : item->GetConnectionPoints() )
            {
                for( SCH_ITEM* other : m_screen->Items().Overlapping( pt ) )
                {
                    if( item->Type() != SCH_LABEL_T && !other->IsSelected() && other->IsConnected( pt ) )
                    {
                        anchors.emplace_back( item, pt );
                        break;
                    }
                }
            }
        }

        for( const auto& [item, pt] : anchors )
        {
            SCH_LINE*       line = dynamic_cast<SCH_LINE*>( item );
            const SCH_ITEM* source = line;

            if( !line )
                source = static_cast<SCH_SYMBOL*>( item )->GetPin( pt );

            m_connectors.push_back( { { AddWire( pt + aDelta, pt ), AddWire( pt, pt ), AddWire( pt, pt ) },
                                      line,
                                      source->GetConnectionName( &m_path ) } );
            m_connectors.back().m_wires[0]->SetFlags( SELECTED | STARTPOINT );
        }

        // Not updated in the screen's RTree until the end of the drag
        for( SCH_ITEM* item : aItems )
            item->Move( aDelta );

        if( !m_connectors.empty() )
            RouteDragConnectors( m_screen, m_path, m_connectors, VECTOR2I( GRID, GRID ) );
    }

    /// The points of a connector from the dragged item to the anchor
    static std::vector<VECTOR2I> Points( const SCH_DRAG_CONNECTOR& aConnector )
    {
        std::vector<VECTOR2I> pts = { aConnector.m_wires[0]->GetStartPoint() };

        for( const SCH_LINE* wire : aConnector.m_wires )
        {
            BOOST_CHECK_EQUAL( wire->GetStartPoint(), pts.back() );

            if( !wire->IsNull() )
                pts.push_back( wire->GetEndPoint() );
        }

        return pts;
    }

    static void CheckPoints( const SCH_DRAG_CONNECTOR& aConnector, const std::vector<VECTOR2I>& aExpected )
    {
        const std::vector<VECTOR2I> pts = Points( aConnector );
        BOOST_CHECK_EQUAL_COLLECTIONS( pts.begin(), pts.end(), aExpected.begin(), aExpected.end() );
    }

    /// Drop the wires of two connectors and check that they do not touch, except for crossings
    void CheckDroppedApart()
    {
        BOOST_REQUIRE_EQUAL( m_connectors.size(), 2 );
        JoinDragConnectors( m_screen, m_connectors );

        auto lines =
                []( const SCH_DRAG_CONNECTOR& c )
                {
                    return std::vector<SCH_LINE*>{ c.m_draggedLine, c.m_wires[0], c.m_wires[1], c.m_wires[2] };
                };

        for( const SCH_LINE* a : lines( m_connectors[0] ) )
        {
            for( const SCH_LINE* b : lines( m_connectors[1] ) )
            {
                BOOST_CHECK( !a->HitTest( b->GetStartPoint() ) && !a->HitTest( b->GetEndPoint() ) );
                BOOST_CHECK( !b->HitTest( a->GetStartPoint() ) && !b->HitTest( a->GetEndPoint() ) );
            }
        }
    }

    SETTINGS_MANAGER                m_manager;
    std::unique_ptr<SCHEMATIC>      m_schematic;
    SCH_SHEET_PATH                  m_path;
    SCH_SCREEN*                     m_screen;
    std::vector<SCH_DRAG_CONNECTOR> m_connectors;
};


BOOST_FIXTURE_TEST_SUITE( Issue23282DragConnectors, DRAG_CONNECTOR_FIXTURE )


BOOST_AUTO_TEST_CASE( WireBetweenWires )
{
    // Less and more than the length of the wire
    for( const VECTOR2I& delta : { Pt( -6, 5 ), Pt( 6, -20 ) } )
    {
        Clear();

        SCH_LINE* wire = AddWire( Pt( 20, 20 ), Pt( 20, 35 ) );

        for( int y : { 20, 35 } )
        {
            AddWire( Pt( 10, y ), Pt( 20, y ) );
            AddWire( Pt( 20, y ), Pt( 30, y ) );
            m_screen->Append( new SCH_LABEL( Pt( 30, y ), wxT( "A" ) ) );
        }

        Drag( { wire }, delta );
        BOOST_REQUIRE_EQUAL( m_connectors.size(), 2 );

        JoinDragConnectors( m_screen, m_connectors );

        for( const SCH_DRAG_CONNECTOR& connector : m_connectors )
            BOOST_CHECK_EQUAL( Points( connector ).size(), 2 );

        // No loops or stubs: the wire has moved sideways only
        BOOST_CHECK_EQUAL( wire->GetStartPoint(), Pt( 20 + delta.x / GRID, 20 ) );
        BOOST_CHECK_EQUAL( wire->GetEndPoint(), Pt( 20 + delta.x / GRID, 35 ) );
    }
}


BOOST_AUTO_TEST_CASE( LabelStaysOnDraggedWire )
{
    // At the end of the wire, on the part beyond the bend, and on the part that is kept
    for( int y : { 35, 33, 25 } )
    {
        Clear();
        AddTwoPinSymbol( Pt( 20, 35 ) );

        SCH_LINE*  wire = AddWire( Pt( 20, 20 ), Pt( 20, 35 ) );
        SCH_LABEL* label = new SCH_LABEL( Pt( 20, y ), wxT( "A" ) );
        m_screen->Append( label );

        Drag( { wire, label }, Pt( -6, 5 ) );
        BOOST_REQUIRE_EQUAL( m_connectors.size(), 1 );
        JoinDragConnectors( m_screen, m_connectors );

        // Any longer it would have a dangling end, which is removed together with the label's connection
        BOOST_CHECK_EQUAL( wire->GetStartPoint(), Pt( 14, 25 ) );
        BOOST_CHECK_EQUAL( wire->GetEndPoint(), Pt( 14, std::max( y + 5, 34 ) ) );
    }
}


BOOST_AUTO_TEST_CASE( SymbolOffPin )
{
    struct TEST
    {
        bool                  dragUpper;
        VECTOR2I              delta;
        SEG                   otherWire;
        std::vector<VECTOR2I> points;
    };

    const SEG none( Pt( 0, 0 ), Pt( 1, 0 ) );
    const SEG inTheWay( Pt( 18, 24 ), Pt( 20, 24 ) );

    // The lower pin of one symbol is on the upper pin of the other one, at 20, 20
    for( const TEST& test : {
                 // Out of the pin, or around the other corner
                 TEST{ false, Pt( 5, 8 ), none, { Pt( 25, 28 ), Pt( 20, 28 ), Pt( 20, 20 ) } },
                 TEST{ false, Pt( 5, 8 ), inTheWay, { Pt( 25, 28 ), Pt( 25, 20 ), Pt( 20, 20 ) } },

                 // Both corners lead over the other pins and through the bodies
                 TEST{ false, Pt( 4, -13 ), none, { Pt( 24, 7 ), Pt( 21, 7 ), Pt( 21, 20 ), Pt( 20, 20 ) } },
                 TEST{ true, Pt( 8, 13 ), none, { Pt( 28, 33 ), Pt( 21, 33 ), Pt( 21, 20 ), Pt( 20, 20 ) } },

                 // Nowhere to go
                 TEST{ false, Pt( 1, -3 ), none, { Pt( 21, 17 ), Pt( 20, 20 ) } } } )
    {
        BOOST_TEST_CONTEXT( "dragUpper " << test.dragUpper << " delta " << test.delta )
        {
            Clear();

            SCH_SYMBOL* upper = AddTwoPinSymbol( Pt( 20, 14 ) );
            SCH_SYMBOL* lower = AddTwoPinSymbol( Pt( 20, 20 ) );
            AddWire( test.otherWire.A, test.otherWire.B );

            // Bodies of other symbols make no difference
            AddSymbol( Pt( 0, 0 ), {}, BOX2I( Pt( 2, 2 ), Pt( 50, 50 ) ) );

            Drag( { test.dragUpper ? upper : lower }, test.delta );
            BOOST_REQUIRE_EQUAL( m_connectors.size(), 1 );
            CheckPoints( m_connectors[0], test.points );
        }
    }
}


BOOST_AUTO_TEST_CASE( NeighboursStayApart )
{
    AddThreePinSymbol( Pt( 20, 20 ) )->SetOrientation( SYM_MIRROR_Y );
    Drag( { AddThreePinSymbol( Pt( 20, 20 ) ) }, Pt( 8, 5 ) );

    BOOST_REQUIRE_EQUAL( m_connectors.size(), 3 );
    CheckPoints( m_connectors[0], { Pt( 28, 27 ), Pt( 20, 27 ), Pt( 20, 22 ) } );
    CheckPoints( m_connectors[1], { Pt( 28, 25 ), Pt( 21, 25 ), Pt( 21, 20 ), Pt( 20, 20 ) } );
    CheckPoints( m_connectors[2], { Pt( 28, 23 ), Pt( 28, 18 ), Pt( 20, 18 ) } );

    // No room for all bends: a straight line of one would hit the bend of another
    Clear();
    AddThreePinSymbol( Pt( 20, 20 ) )->SetOrientation( SYM_MIRROR_Y );
    Drag( { AddThreePinSymbol( Pt( 20, 20 ) ) }, Pt( -2, 8 ) );

    for( const SCH_DRAG_CONNECTOR& connector : m_connectors )
        BOOST_CHECK_EQUAL( Points( connector ).size(), 2 );

    Clear();
    AddThreePinSymbol( Pt( 20, 20 ) )->SetOrientation( SYM_MIRROR_Y );
    Drag( { AddWire( Pt( 20, 18 ), Pt( 50, 18 ) ), AddWire( Pt( 20, 20 ), Pt( 50, 20 ) ),
            AddWire( Pt( 20, 22 ), Pt( 50, 22 ) ) }, Pt( 3, 2 ) );

    BOOST_REQUIRE_EQUAL( m_connectors.size(), 3 );
    CheckPoints( m_connectors[0], { Pt( 23, 24 ), Pt( 21, 24 ), Pt( 21, 22 ), Pt( 20, 22 ) } );
    CheckPoints( m_connectors[1], { Pt( 23, 22 ), Pt( 22, 22 ), Pt( 22, 20 ), Pt( 20, 20 ) } );
    CheckPoints( m_connectors[2], { Pt( 23, 20 ), Pt( 23, 18 ), Pt( 20, 18 ) } );
}


BOOST_AUTO_TEST_CASE( DroppedWiresStayApart )
{
    struct TEST
    {
        SEG      upper;
        SEG      lower;
        VECTOR2I delta;
    };

    // Two wires of one symbol, with bends or ends of one on the extension or the route of the other
    for( const TEST& test : { TEST{ { Pt( 20, 18 ), Pt( 20, 4 ) }, { Pt( 20, 20 ), Pt( 32, 20 ) }, Pt( -3, -5 ) },
                              TEST{ { Pt( 20, 18 ), Pt( 20, 12 ) }, { Pt( 20, 22 ), Pt( 14, 22 ) }, Pt( 6, 6 ) },
                              TEST{ { Pt( 20, 18 ), Pt( 20, 6 ) }, { Pt( 20, 22 ), Pt( 20, 26 ) }, Pt( 6, 6 ) },
                              TEST{ { Pt( 20, 20 ), Pt( 17, 20 ) }, { Pt( 20, 22 ), Pt( 31, 22 ) }, Pt( 4, 3 ) } } )
    {
        BOOST_TEST_CONTEXT( "delta " << test.delta << " lower wire to " << test.lower.B )
        {
            Clear();
            AddThreePinSymbol( Pt( 20, 20 ) )->SetOrientation( SYM_MIRROR_Y );

            Drag( { AddWire( test.upper.A, test.upper.B ), AddWire( test.lower.A, test.lower.B ) }, test.delta );
            CheckDroppedApart();
        }
    }
}


BOOST_AUTO_TEST_CASE( CrossingWiresStayApart )
{
    for( bool swap : { false, true } )
    {
        Clear();
        AddSymbol( Pt( 20, 20 ), { { Pt( 2, 0 ), PIN_ORIENTATION::PIN_UP } }, BOX2I( Pt( -3, -7 ), Pt( 6, 6 ) ) );
        AddThreePinSymbol( Pt( 20, 30 ) )->SetOrientation( SYM_MIRROR_Y );

        std::vector<SCH_ITEM*> wires = { AddWire( Pt( 22, 20 ), Pt( 22, 33 ) ), AddWire( Pt( 20, 32 ), Pt( 28, 32 ) ) };

        if( swap )
            std::swap( wires[0], wires[1] );

        Drag( wires, Pt( -1, 5 ) );
        CheckDroppedApart();
    }
}


BOOST_AUTO_TEST_CASE( WireDraggedPastItsPin )
{
    // The first bend would lead over the pin of another symbol, on the far side of the anchor
    AddSymbol( Pt( 20, 20 ), { { Pt( 0, 0 ), PIN_ORIENTATION::PIN_UP } }, BOX2I( Pt( -1, -4 ), Pt( 2, 3 ) ) );
    AddSymbol( Pt( 27, 21 ), { { Pt( 0, 0 ), PIN_ORIENTATION::PIN_UP } }, BOX2I( Pt( -1, -4 ), Pt( 2, 3 ) ) );

    Drag( { AddWire( Pt( 20, 20 ), Pt( 20, 25 ) ) }, Pt( 8, -5 ) );
    BOOST_REQUIRE_EQUAL( m_connectors.size(), 1 );
    CheckPoints( m_connectors[0], { Pt( 28, 15 ), Pt( 28, 22 ), Pt( 20, 22 ), Pt( 20, 20 ) } );
}


BOOST_AUTO_TEST_SUITE_END()
