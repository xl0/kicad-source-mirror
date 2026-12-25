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

/**
 * @file
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/16364
 *
 * The bends that a drag adds to wires must not connect them to other nets.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <project.h>
#include <sch_item_alignment.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_screen.h>
#include <schematic.h>
#include <settings/settings_manager.h>


struct DRAG_BENDS_FIXTURE
{
    static constexpr int GRID = 12700;

    DRAG_BENDS_FIXTURE()
    {
        m_manager.LoadProject( "" );
        m_schematic = std::make_unique<SCHEMATIC>( &m_manager.Prj() );
        m_schematic->Reset();
        m_path = m_schematic->BuildSheetListSortedByPageNumbers()[0];
        m_screen = m_path.LastScreen();
    }

    static VECTOR2I Pt( int aX, int aY ) { return VECTOR2I( aX, aY ) * GRID; }

    SCH_LINE* AddWire( const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        SCH_LINE* line = new SCH_LINE( aStart, LAYER_WIRE );
        line->SetEndPoint( aEnd );
        m_screen->Append( line );
        return line;
    }

    /// Add a wire with a label of its net at the start
    SCH_LINE* AddNet( const wxString& aName, const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        m_screen->Append( new SCH_LABEL( aStart, aName ) );
        return AddWire( aStart, aEnd );
    }

    /// Bend a horizontal wire at \a aBendX as if its end had been dragged to \a aEnd
    void Bend( SCH_LINE* aWire, int aBendX, const VECTOR2I& aEnd )
    {
        const VECTOR2I start = aWire->GetStartPoint();
        const VECTOR2I joint( aBendX * GRID, aEnd.y );
        const VECTOR2I corner( aBendX * GRID, start.y );

        aWire->SetStartPoint( joint );
        aWire->SetEndPoint( aEnd );
        m_wires.push_back( { aWire, AddWire( joint, corner ), AddWire( corner, start ) } );
    }

    /// Check that the wires are bent at these places
    void Check( const std::vector<int>& aBendX )
    {
        MoveBendsOffOtherNets( m_screen, m_path, m_wires, VECTOR2I( GRID, GRID ) );

        BOOST_REQUIRE_EQUAL( m_wires.size(), aBendX.size() );

        for( size_t ii = 0; ii < m_wires.size(); ++ii )
        {
            const auto& [line, bend, rest] = m_wires[ii];

            BOOST_CHECK_EQUAL( bend->GetStartPoint().x, aBendX[ii] * GRID );
            BOOST_CHECK_EQUAL( bend->GetEndPoint().x, aBendX[ii] * GRID );
            BOOST_CHECK_EQUAL( line->GetStartPoint(), bend->GetStartPoint() );
            BOOST_CHECK_EQUAL( rest->GetStartPoint(), bend->GetEndPoint() );
        }
    }

    SETTINGS_MANAGER           m_manager;
    std::unique_ptr<SCHEMATIC> m_schematic;
    SCH_SHEET_PATH             m_path;
    SCH_SCREEN*                m_screen;
    std::vector<SCH_BENT_WIRE> m_wires;
};


BOOST_FIXTURE_TEST_SUITE( Issue16364DragBends, DRAG_BENDS_FIXTURE )


BOOST_AUTO_TEST_CASE( MovesToNearestFreePlace )
{
    SCH_LINE* wire = AddNet( "A", Pt( 0, 0 ), Pt( 10, 0 ) );
    AddNet( "B", Pt( 9, -4 ), Pt( 9, 4 ) );
    AddNet( "C", Pt( 8, 2 ), Pt( 8, 6 ) );
    AddNet( "D", Pt( 10, 1 ), Pt( 11, 1 ) );
    m_schematic->RebuildConnectivity();

    Bend( wire, 9, Pt( 14, 3 ) );
    Check( { 7 } );
}


BOOST_AUTO_TEST_CASE( KeepsLabelOnWire )
{
    // As above, but to the left the bend would take the label off the wire
    SCH_LINE* wire = AddNet( "A", Pt( 0, 0 ), Pt( 10, 0 ) );
    m_screen->Append( new SCH_LABEL( Pt( 8, 0 ), "A" ) );
    AddNet( "B", Pt( 9, -4 ), Pt( 9, 4 ) );
    AddNet( "C", Pt( 8, 2 ), Pt( 8, 6 ) );
    AddNet( "D", Pt( 10, 1 ), Pt( 11, 1 ) );
    m_schematic->RebuildConnectivity();

    Bend( wire, 9, Pt( 14, 3 ) );
    Check( { 12 } );
}


BOOST_AUTO_TEST_CASE( TwoWiresDraggedTogether )
{
    // Both bends are at the same place and overlap
    SCH_LINE* wireA = AddNet( "A", Pt( 0, 0 ), Pt( 10, 0 ) );
    SCH_LINE* wireB = AddNet( "B", Pt( 0, 2 ), Pt( 11, 2 ) );
    m_schematic->RebuildConnectivity();

    Bend( wireA, 9, Pt( 10, 3 ) );
    Bend( wireB, 9, Pt( 11, 5 ) );
    Check( { 8, 9 } );
}


BOOST_AUTO_TEST_CASE( StaysWhereWireRemainsConnected )
{
    // The end was dropped on net B, so there is no use in getting off net C
    SCH_LINE* wire = AddNet( "A", Pt( 0, 0 ), Pt( 10, 0 ) );
    AddNet( "B", Pt( 0, 4 ), Pt( 14, 4 ) );
    AddNet( "C", Pt( 9, 2 ), Pt( 12, 2 ) );
    m_schematic->RebuildConnectivity();

    Bend( wire, 9, Pt( 10, 4 ) );
    Check( { 9 } );
}


BOOST_AUTO_TEST_SUITE_END()
