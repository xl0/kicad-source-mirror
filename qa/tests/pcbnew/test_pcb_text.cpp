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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <board.h>
#include <font/font.h>
#include <pcb_text.h>

#include <chrono>


// Regression tests for https://gitlab.com/kicad/code/kicad/-/issues/26362

BOOST_AUTO_TEST_SUITE( PcbText )


BOOST_AUTO_TEST_CASE( HullMatchesRenderedExtents )
{
    const int maxError = pcbIUScale.mmToIU( 0.005 );

    BOARD    board;
    PCB_TEXT text( &board );

    text.SetText( wxT( "Wgj_~{RST}\nabc" ) );
    text.SetTextSize( VECTOR2I( pcbIUScale.mmToIU( 1.27 ), pcbIUScale.mmToIU( 1.27 ) ) );
    text.SetTextAngle( EDA_ANGLE( 30.0, DEGREES_T ) );

    // The glyphs of an outline font have no pen width, but its overbars do.
    for( const wxString& fontName : { wxString(), wxString( wxT( "DejaVu Sans" ) ) } )
    {
        for( bool knockout : { false, true } )
        {
            for( ERROR_LOC errorLoc : { ERROR_INSIDE, ERROR_OUTSIDE } )
            {
                BOOST_TEST_CONTEXT( "font '" << fontName << "' knockout " << knockout << " outside "
                                             << ( errorLoc == ERROR_OUTSIDE ) )
                {
                    SHAPE_POLY_SET rendered;
                    SHAPE_POLY_SET hull;

                    text.SetFont( KIFONT::FONT::GetFont( fontName ) );
                    text.SetIsKnockout( knockout );
                    text.TransformTextToPolySet( rendered, 0, maxError, errorLoc );
                    text.TransformShapeToPolygon( hull, F_Cu, 0, maxError, errorLoc );

                    rendered.Rotate( -text.GetDrawRotation(), text.GetDrawPos() );
                    hull.Rotate( -text.GetDrawRotation(), text.GetDrawPos() );

                    BOX2I expected = rendered.BBox();
                    BOX2I actual = hull.BBox();

                    BOOST_CHECK_LE( std::abs( actual.GetLeft() - expected.GetLeft() ), maxError );
                    BOOST_CHECK_LE( std::abs( actual.GetRight() - expected.GetRight() ), maxError );
                    BOOST_CHECK_LE( std::abs( actual.GetTop() - expected.GetTop() ), maxError );
                    BOOST_CHECK_LE( std::abs( actual.GetBottom() - expected.GetBottom() ), maxError );
                }
            }
        }
    }
}


// The router needs the hull of every copper text when a drag starts, and the selection tool the coverage
// area of every text under a click.  The text is also too high for an int, like the one in the issue.
BOOST_AUTO_TEST_CASE( LongTextIsFast )
{
    BOARD    board;
    PCB_TEXT text( &board );
    wxString longText;

    for( int ii = 0; ii < 200; ++ii )
        longText += wxT( "(xy -50.798100 13.452400)\n" );

    text.SetText( longText );
    text.SetTextSize( VECTOR2I( pcbIUScale.mmToIU( 8 ), pcbIUScale.mmToIU( 8 ) ) );

    SHAPE_POLY_SET rendered;
    SHAPE_POLY_SET hull;

    auto start = std::chrono::steady_clock::now();
    text.TransformTextToPolySet( rendered, 0, ARC_LOW_DEF, ERROR_INSIDE );

    auto middle = std::chrono::steady_clock::now();
    text.TransformShapeToPolygon( hull, F_Cu, 0, ARC_LOW_DEF, ERROR_INSIDE );
    double area = text.GetCoverageArea( 0 );

    auto end = std::chrono::steady_clock::now();

    BOX2I extents = rendered.BBox();

    BOOST_REQUIRE_GT( extents.GetHeight(), std::numeric_limits<int>::max() );
    BOOST_CHECK_CLOSE( hull.Area(), (double) extents.GetWidth() * extents.GetHeight(), 0.1 );
    BOOST_CHECK_GE( area, rendered.Area() );
    BOOST_CHECK_LT( ( end - middle ) * 3, middle - start );
}


BOOST_AUTO_TEST_SUITE_END()
