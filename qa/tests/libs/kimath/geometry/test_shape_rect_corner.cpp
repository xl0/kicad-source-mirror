/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 The KiCad Developers, see AUTHORS.txt for contributors.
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

#include <geometry/shape_circle.h>
#include <geometry/shape_rect.h>

BOOST_AUTO_TEST_CASE( ShapeRectCornerRadius )
{
    SHAPE_RECT rect( VECTOR2I( 0, 0 ), VECTOR2I( 10, 10 ) );
    rect.SetRadius( 2 );
    BOOST_CHECK_EQUAL( rect.GetRadius(), 2 );
}


/**
 * A circle whose center is inside a solid rectangle overlaps it, however far away the outline is.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25805
 */
BOOST_AUTO_TEST_CASE( CollideCircleInsideSolidRectangle )
{
    const SHAPE_RECT rect( VECTOR2I( -1000000, -1000000 ), 2000000, 2000000 );

    struct CASE
    {
        VECTOR2I center;
        int      actual;
    };

    const CASE cases[] = { { { 0, 0 }, 0 },             // far from every side
                           { { 850000, -300000 }, 0 },  // near one side, not touching it
                           { { 950000, 0 }, 0 },        // crossing a side from inside
                           { { 1000000, 0 }, 0 },       // centered on a side
                           { { 1050000, 0 }, 0 },       // crossing a side from outside
                           { { 1300000, 0 }, 200000 } };

    for( const CASE& c : cases )
    {
        BOOST_TEST_CONTEXT( "circle at " << c.center.x << ", " << c.center.y )
        {
            const SHAPE_CIRCLE circle( c.center, 100000 );
            int                actual = -1;

            BOOST_CHECK( rect.Collide( &circle, 300000, &actual ) );
            BOOST_CHECK_EQUAL( actual, c.actual );

            actual = -1;
            BOOST_CHECK( circle.SHAPE::Collide( &rect, 300000, &actual ) );
            BOOST_CHECK_EQUAL( actual, c.actual );
        }
    }
}
