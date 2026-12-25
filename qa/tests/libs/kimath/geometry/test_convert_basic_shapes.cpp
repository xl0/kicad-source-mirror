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

#include <convert_basic_shapes_to_polygon.h>
#include <geometry/shape_poly_set.h>

BOOST_AUTO_TEST_SUITE( ConvertBasicShapes )


/**
 * With a corner radius of a few nanometers, rounding can leave an arc segment without an
 * intersection with the side of the trapezoid. The rest of the outline must not be lost,
 * and must not retrace or cross itself.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25809
 */
BOOST_AUTO_TEST_CASE( TrapezoidTinyCornerRadius )
{
    struct CASE
    {
        VECTOR2I m_size;
        int      m_deltaX;
        int      m_deltaY;
        int      m_inflate;
        int      m_maxError;
    };

    const std::vector<CASE> cases = {
        { { 17, 31 }, 15, 5, 1, 3 }, // This and the next one are concave
        { { 101, 103 }, 51, 33, 1, 3 },
        { { 1000000, 1000000 }, 150000, 0, 2, 5000 },
        { { 1000000, 1000000 }, 200000, 0, 2, 500 },
        { { 532908, 821538 }, 155017, 110829, 2, 500 },
    };

    for( const CASE& c : cases )
    {
        BOOST_TEST_CONTEXT( c.m_size << " delta " << c.m_deltaX << ", " << c.m_deltaY )
        {
            SHAPE_POLY_SET exact;
            SHAPE_POLY_SET inflated;

            TransformTrapezoidToPolygon( exact, { 0, 0 }, c.m_size, ANGLE_0, c.m_deltaX, c.m_deltaY,
                                         0, c.m_maxError, ERROR_OUTSIDE );
            TransformTrapezoidToPolygon( inflated, { 0, 0 }, c.m_size, ANGLE_0, c.m_deltaX, c.m_deltaY,
                                         c.m_inflate, c.m_maxError, ERROR_OUTSIDE );

            BOOST_REQUIRE_EQUAL( inflated.OutlineCount(), 1 );
            BOOST_CHECK_GE( inflated.COutline( 0 ).PointCount(), 4 );
            BOOST_CHECK_GT( inflated.Area(), exact.Area() );
            BOOST_CHECK( !inflated.IsSelfIntersecting() );

            // Not more than the sides moved out and pointed corners: the notch is not filled
            BOOST_CHECK_LT( inflated.Area(),
                            exact.Area() + 2.0 * c.m_inflate * exact.COutline( 0 ).Length() );

            // Inside, but rounding may move the sides by 1 nm
            for( const VECTOR2I& corner : exact.COutline( 0 ).CPoints() )
                BOOST_CHECK( inflated.Collide( corner, 2 ) );
        }
    }
}


/**
 * With both deltas set, two sides can be nearly collinear. Rounding must not put the corner between
 * them at the end of the coordinate range.
 *
 * Found with https://gitlab.com/kicad/code/kicad/-/issues/25809
 */
BOOST_AUTO_TEST_CASE( TrapezoidNearlyCollinearSides )
{
    struct CASE
    {
        VECTOR2I m_size;
        int      m_deltaX;
        int      m_deltaY;
    };

    const std::vector<CASE> cases = {
        { { 510000, 660000 }, 270997, 45559 },
        { { 510000, 660000 }, 270997, 45640 }, // Slightly concave
        { { 510000, 660000 }, -270997, 45559 },
    };

    const int maxError = 5000;

    for( const CASE& c : cases )
    {
        for( int inflate : { 100, 10000, 200000 } )
        {
            for( ERROR_LOC errorLoc : { ERROR_INSIDE, ERROR_OUTSIDE } )
            {
                BOOST_TEST_CONTEXT( "delta " << c.m_deltaX << ", " << c.m_deltaY << " inflate "
                                             << inflate << " error loc " << errorLoc )
                {
                    SHAPE_POLY_SET exact;
                    SHAPE_POLY_SET inflated;

                    TransformTrapezoidToPolygon( exact, { 0, 0 }, c.m_size, ANGLE_0, c.m_deltaX,
                                                 c.m_deltaY, 0, maxError, errorLoc );
                    TransformTrapezoidToPolygon( inflated, { 0, 0 }, c.m_size, ANGLE_0, c.m_deltaX,
                                                 c.m_deltaY, inflate, maxError, errorLoc );

                    BOOST_REQUIRE_EQUAL( inflated.OutlineCount(), 1 );

                    // Nothing sticks out
                    for( const VECTOR2I& pt : inflated.COutline( 0 ).CPoints() )
                        BOOST_CHECK( exact.Collide( pt, inflate + 2 * maxError ) );

                    // Each side has moved out by the whole distance
                    const SHAPE_LINE_CHAIN& sides = exact.COutline( 0 );

                    for( int ii = 0; ii < sides.SegmentCount(); ii++ )
                    {
                        const SEG side = sides.CSegment( ii );
                        VECTOR2I  offset = ( side.B - side.A ).Perpendicular().Resize( -inflate );

                        BOOST_CHECK( inflated.Collide( side.Center() + offset, 3 ) );
                    }
                }
            }
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
