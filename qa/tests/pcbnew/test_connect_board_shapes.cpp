/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2026 The KiCad Developers, see AUTHORS.txt for contributors.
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
#include <boost/test/unit_test.hpp>

#include <base_units.h>
#include <pcb_shape.h>
#include <fix_board_shape.h>

// Coordinates are in nanometres.  The weld cap is 0.01 mm (10000 nm).
// The chaining value is large so the ends always get paired and only the gap size decides.
static const int CHAINING = 3000000; // 3 mm, the Heal Shapes default

BOOST_AUTO_TEST_SUITE( ConnectBoardShapesTests )


// A hairline gap between two near-straight facets should weld the closest ends together.
BOOST_AUTO_TEST_CASE( HairlineCollinearGapWelds )
{
    PCB_SHAPE a( nullptr, SHAPE_T::SEGMENT );
    a.SetStart( VECTOR2I( 0, 0 ) );
    a.SetEnd( VECTOR2I( 1000000, 10000 ) );

    PCB_SHAPE b( nullptr, SHAPE_T::SEGMENT );
    b.SetStart( VECTOR2I( 1000100, 10100 ) ); // 141 nm diagonal gap from a.end
    b.SetEnd( VECTOR2I( 2000100, 20100 ) );   // same direction as a -> angle ~0

    std::vector<PCB_SHAPE*> shapes{ &a, &b };
    ConnectBoardShapes( shapes, CHAINING );

    BOOST_CHECK( a.GetEnd() == b.GetStart() );
    BOOST_CHECK_EQUAL( a.GetEnd().x, 1000050 );
    BOOST_CHECK_EQUAL( a.GetEnd().y, 10050 );
}


// A big gap is a real feature (a slot or neck), not rounding noise, so leave it alone.
BOOST_AUTO_TEST_CASE( LargeCollinearGapSurvives )
{
    PCB_SHAPE a( nullptr, SHAPE_T::SEGMENT );
    a.SetStart( VECTOR2I( 0, 0 ) );
    a.SetEnd( VECTOR2I( 1000000, 10000 ) );

    PCB_SHAPE b( nullptr, SHAPE_T::SEGMENT );
    b.SetStart( VECTOR2I( 2000000, 20000 ) ); // ~1 mm gap, well over the 0.01 mm cap
    b.SetEnd( VECTOR2I( 3000000, 30000 ) );

    std::vector<PCB_SHAPE*> shapes{ &a, &b };
    ConnectBoardShapes( shapes, CHAINING );

    BOOST_CHECK_EQUAL( a.GetEnd().x, 1000000 );
    BOOST_CHECK_EQUAL( a.GetEnd().y, 10000 );
    BOOST_CHECK_EQUAL( b.GetStart().x, 2000000 );
    BOOST_CHECK_EQUAL( b.GetStart().y, 20000 );
}


// A real corner should still extend the segments to their sharp crossing, not the midpoint.
BOOST_AUTO_TEST_CASE( RealCornerExtendsToIntersection )
{
    PCB_SHAPE a( nullptr, SHAPE_T::SEGMENT );
    a.SetStart( VECTOR2I( 0, 0 ) );
    a.SetEnd( VECTOR2I( 999000, 0 ) ); // horizontal, short of the corner

    PCB_SHAPE b( nullptr, SHAPE_T::SEGMENT );
    b.SetStart( VECTOR2I( 1000000, 1000 ) ); // vertical, short of the corner
    b.SetEnd( VECTOR2I( 1000000, 1000000 ) );

    std::vector<PCB_SHAPE*> shapes{ &a, &b };
    ConnectBoardShapes( shapes, CHAINING );

    // The two lines cross at (1000000, 0), not at the midpoint.
    BOOST_CHECK( a.GetEnd() == b.GetStart() );
    BOOST_CHECK_EQUAL( a.GetEnd().x, 1000000 );
    BOOST_CHECK_EQUAL( a.GetEnd().y, 0 );
}


// Right at the cap: just under 0.01 mm welds, just over is left alone.
BOOST_AUTO_TEST_CASE( WeldCapBoundary )
{
    {
        PCB_SHAPE a( nullptr, SHAPE_T::SEGMENT );
        a.SetStart( VECTOR2I( 0, 0 ) );
        a.SetEnd( VECTOR2I( 1000000, 0 ) );

        PCB_SHAPE b( nullptr, SHAPE_T::SEGMENT );
        b.SetStart( VECTOR2I( 1009000, 0 ) ); // 9 um gap, under the 10 um cap
        b.SetEnd( VECTOR2I( 2009000, 0 ) );

        std::vector<PCB_SHAPE*> shapes{ &a, &b };
        ConnectBoardShapes( shapes, CHAINING );

        BOOST_CHECK( a.GetEnd() == b.GetStart() );
    }

    {
        PCB_SHAPE a( nullptr, SHAPE_T::SEGMENT );
        a.SetStart( VECTOR2I( 0, 0 ) );
        a.SetEnd( VECTOR2I( 1000000, 0 ) );

        PCB_SHAPE b( nullptr, SHAPE_T::SEGMENT );
        b.SetStart( VECTOR2I( 1011000, 0 ) ); // 11 um gap, over the 10 um cap
        b.SetEnd( VECTOR2I( 2011000, 0 ) );

        std::vector<PCB_SHAPE*> shapes{ &a, &b };
        ConnectBoardShapes( shapes, CHAINING );

        BOOST_CHECK_EQUAL( a.GetEnd().x, 1000000 );
        BOOST_CHECK_EQUAL( b.GetStart().x, 1011000 );
    }
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/19437
// An open zigzag whose last segment is shorter than the chaining distance: its free end is near a
// corner, but that corner is already joined and must not be pulled over to the free end.
BOOST_AUTO_TEST_CASE( FreeEndDoesNotBreakJoinedCorner )
{
    // The last corners of the zigzag in the report, at the 1 mm default of the import dialog
    const std::vector<VECTOR2I> points = { { 396306, 5236704 }, { 4630649, 5007961 }, { 528629, 5808853 },
                                           { 4762973, 5465614 }, { 5424589, 4779134 } };
    const size_t                count = points.size() - 1;

    // The walk starts from the shape with the lowest address, so try each segment there
    for( size_t first = 0; first < count; ++first )
    {
        std::vector<PCB_SHAPE>  segments( count, PCB_SHAPE( nullptr, SHAPE_T::SEGMENT ) );
        std::vector<PCB_SHAPE*> shapes;

        for( size_t i = 0; i < count; ++i )
        {
            segments[i].SetStart( points[( first + i ) % count] );
            segments[i].SetEnd( points[( first + i ) % count + 1] );
            shapes.push_back( &segments[i] );
        }

        ConnectBoardShapes( shapes, pcbIUScale.mmToIU( 1 ) );

        BOOST_TEST_CONTEXT( "Starting from segment " << first )
        {
            for( size_t i = 0; i < count; ++i )
            {
                BOOST_CHECK_EQUAL( segments[i].GetStart(), points[( first + i ) % count] );
                BOOST_CHECK_EQUAL( segments[i].GetEnd(), points[( first + i ) % count + 1] );
            }
        }
    }
}


// A gap is closed even if the segment behind it is shorter than the gap, so that the next segment
// is near the gap too.
BOOST_AUTO_TEST_CASE( GapBeforeShortSegmentCloses )
{
    std::vector<PCB_SHAPE> segments( 3, PCB_SHAPE( nullptr, SHAPE_T::SEGMENT ) );

    segments[0].SetStart( VECTOR2I( 0, 0 ) );
    segments[0].SetEnd( VECTOR2I( 1000000, 0 ) );
    segments[1].SetStart( VECTOR2I( 1300000, 300000 ) );
    segments[1].SetEnd( VECTOR2I( 1300000, 400000 ) );
    segments[2].SetStart( VECTOR2I( 1300000, 400000 ) );
    segments[2].SetEnd( VECTOR2I( 0, 1000000 ) );

    std::vector<PCB_SHAPE*> shapes{ &segments[0], &segments[1], &segments[2] };
    ConnectBoardShapes( shapes, pcbIUScale.mmToIU( 1 ) );

    BOOST_CHECK_EQUAL( segments[0].GetEnd(), VECTOR2I( 1300000, 0 ) );
    BOOST_CHECK_EQUAL( segments[1].GetStart(), VECTOR2I( 1300000, 0 ) );
    BOOST_CHECK_EQUAL( segments[1].GetEnd(), VECTOR2I( 1300000, 400000 ) );
    BOOST_CHECK_EQUAL( segments[2].GetStart(), VECTOR2I( 1300000, 400000 ) );
}


BOOST_AUTO_TEST_SUITE_END()
