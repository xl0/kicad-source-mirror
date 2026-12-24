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
#include <board_design_settings.h>
#include <font/font.h>
#include <pcb_text.h>

#include <chrono>


struct PCB_TEXT_FIXTURE
{
    PCB_TEXT_FIXTURE() :
            m_text( &m_board )
    {
        m_text.SetLayer( F_Cu );
        m_text.SetTextSize( VECTOR2I( pcbIUScale.mmToIU( 1.27 ), pcbIUScale.mmToIU( 1.27 ) ) );
        m_text.SetTextPos( VECTOR2I( pcbIUScale.mmToIU( 50 ), pcbIUScale.mmToIU( 30 ) ) );
    }

    BOARD    m_board;
    PCB_TEXT m_text;
};


BOOST_FIXTURE_TEST_SUITE( PcbText, PCB_TEXT_FIXTURE )


// The shape of a text is the box around its rendered strokes
BOOST_AUTO_TEST_CASE( ShapeMatchesRenderedExtents )
{
    const int maxError = m_board.GetDesignSettings().m_MaxError;
    const int clearance = pcbIUScale.mmToIU( 0.2 );

    m_text.SetText( wxT( "Wgj_~{RST}\n(xy -50.8 1)" ) );

    // Outline font glyphs have no pen width, but the overbar is a stroke with one
    KIFONT::FONT* outlineFont = KIFONT::FONT::GetFont( wxT( "DejaVu Sans" ) );

    BOOST_REQUIRE( outlineFont->IsOutline() );

    for( KIFONT::FONT* font : { static_cast<KIFONT::FONT*>( nullptr ), outlineFont } )
    {
        m_text.SetFont( font );

        for( bool knockout : { false, true } )
        {
            for( bool mirrored : { false, true } )
            {
                for( double degrees : { 0.0, 30.0, 90.0 } )
                {
                    for( ERROR_LOC errorLoc : { ERROR_INSIDE, ERROR_OUTSIDE } )
                    {
                        m_text.SetIsKnockout( knockout );
                        m_text.SetMirrored( mirrored );
                        m_text.SetTextAngle( EDA_ANGLE( degrees, DEGREES_T ) );

                        BOOST_TEST_CONTEXT( "font " << ( font ? font->GetName() : wxString( "stroke" ) ) << " knockout "
                                                     << knockout << " mirrored " << mirrored << " angle " << degrees
                                                     << " outside " << ( errorLoc == ERROR_OUTSIDE ) )
                        {
                            SHAPE_POLY_SET rendered;
                            SHAPE_POLY_SET shape;

                            m_text.TransformTextToPolySet( rendered, 0, maxError, errorLoc );
                            m_text.TransformShapeToPolygon( shape, F_Cu, clearance, maxError, errorLoc );

                            BOOST_REQUIRE_EQUAL( shape.OutlineCount(), 1 );
                            BOOST_REQUIRE_EQUAL( shape.Outline( 0 ).PointCount(), 4 );

                            rendered.Rotate( -m_text.GetDrawRotation(), m_text.GetDrawPos() );
                            shape.Rotate( -m_text.GetDrawRotation(), m_text.GetDrawPos() );

                            BOX2I expected = rendered.BBox( clearance );
                            BOX2I actual = shape.BBox();

                            BOOST_CHECK_LE( std::abs( actual.GetLeft() - expected.GetLeft() ), maxError );
                            BOOST_CHECK_LE( std::abs( actual.GetRight() - expected.GetRight() ), maxError );
                            BOOST_CHECK_LE( std::abs( actual.GetTop() - expected.GetTop() ), maxError );
                            BOOST_CHECK_LE( std::abs( actual.GetBottom() - expected.GetBottom() ), maxError );
                        }
                    }
                }
            }
        }
    }
}


// The text in issue 26362 is so long that its extents do not fit in an int
BOOST_AUTO_TEST_CASE( ShapeOfHugeText )
{
    const int maxError = m_board.GetDesignSettings().m_MaxError;

    m_text.SetTextPos( VECTOR2I( 0, pcbIUScale.mmToIU( -1400 ) ) );
    m_text.SetVertJustify( GR_TEXT_V_ALIGN_TOP );
    m_text.SetTextSize( VECTOR2I( pcbIUScale.mmToIU( 200 ), pcbIUScale.mmToIU( 200 ) ) );
    m_text.SetText( wxT( "A\nA\nA\nA\nA\nA\nA\nA\nA" ) );

    SHAPE_POLY_SET rendered;
    SHAPE_POLY_SET shape;

    m_text.TransformTextToPolySet( rendered, 0, maxError, ERROR_INSIDE );
    m_text.TransformShapeToPolygon( shape, F_Cu, 0, maxError, ERROR_INSIDE );

    BOX2I expected = rendered.BBox();

    BOOST_REQUIRE_GT( expected.GetHeight(), std::numeric_limits<int>::max() );
    BOOST_CHECK_LE( std::abs( shape.COutline( 0 ).CPoint( 0 ).y - expected.GetTop() ), maxError );
    BOOST_CHECK_LE( std::abs( shape.COutline( 0 ).CPoint( 2 ).y - expected.GetBottom() ), maxError );
    BOOST_CHECK_CLOSE( m_text.GetCoverageArea( 0 ), rendered.Area(), 1.0 );
}


// https://gitlab.com/kicad/code/kicad/-/issues/26362
// The router asks for the shape of every copper text when a drag starts.  Only the extents are needed,
// so this must not cost as much as building the merged polygons of all the strokes.
BOOST_AUTO_TEST_CASE( ShapeOfLongTextIsCheap )
{
    const int maxError = m_board.GetDesignSettings().m_MaxError;
    wxString  longText;

    for( int ii = 0; ii < 200; ++ii )
        longText += wxT( "          (xy -50.798100 13.452400)\n" );

    m_text.SetText( longText );

    SHAPE_POLY_SET rendered;
    SHAPE_POLY_SET shape;

    auto start = std::chrono::steady_clock::now();
    m_text.TransformTextToPolySet( rendered, 0, maxError, ERROR_OUTSIDE );

    auto middle = std::chrono::steady_clock::now();
    m_text.TransformShapeToPolygon( shape, F_Cu, 0, maxError, ERROR_OUTSIDE );

    auto end = std::chrono::steady_clock::now();

    std::chrono::duration<double, std::milli> renderedTime = middle - start;
    std::chrono::duration<double, std::milli> shapeTime = end - middle;

    BOOST_TEST_MESSAGE( "polygons " << renderedTime.count() << " ms, shape " << shapeTime.count() << " ms" );
    BOOST_CHECK_LT( shapeTime.count() * 3, renderedTime.count() );
}


// The selection tool compares coverage areas to prefer small items over the large ones around them
BOOST_AUTO_TEST_CASE( CoverageAreaMatchesPolygons )
{
    m_text.SetText( wxT( "Wgj_~{RST}\n(xy -50.8 1)" ) );

    for( bool knockout : { false, true } )
    {
        for( double degrees : { 0.0, 30.0 } )
        {
            for( int margin : { 0, pcbIUScale.mmToIU( 0.05 ), pcbIUScale.mmToIU( 0.5 ) } )
            {
                m_text.SetIsKnockout( knockout );
                m_text.SetTextAngle( EDA_ANGLE( degrees, DEGREES_T ) );

                BOOST_TEST_CONTEXT( "knockout " << knockout << " angle " << degrees << " margin " << margin )
                {
                    SHAPE_POLY_SET rendered;
                    m_text.TransformTextToPolySet( rendered, margin, ARC_LOW_DEF, ERROR_INSIDE );

                    BOOST_CHECK_CLOSE( m_text.GetCoverageArea( margin ), rendered.Area(), 1.0 );
                }
            }
        }
    }
}


// https://gitlab.com/kicad/code/kicad/-/issues/26362
// The selection tool asks for the coverage area of every text under a click.
BOOST_AUTO_TEST_CASE( CoverageAreaOfLongTextIsCheap )
{
    wxString longText;

    for( int ii = 0; ii < 200; ++ii )
        longText += wxT( "          (xy -50.798100 13.452400)\n" );

    m_text.SetText( longText );

    for( bool knockout : { false, true } )
    {
        for( int margin : { 0, pcbIUScale.mmToIU( 0.05 ), pcbIUScale.mmToIU( 0.5 ) } )
        {
            m_text.SetIsKnockout( knockout );

            BOOST_TEST_CONTEXT( "knockout " << knockout << " margin " << margin )
            {
                SHAPE_POLY_SET rendered;

                auto start = std::chrono::steady_clock::now();
                m_text.TransformTextToPolySet( rendered, margin, ARC_LOW_DEF, ERROR_INSIDE );

                auto   middle = std::chrono::steady_clock::now();
                double area = m_text.GetCoverageArea( margin );

                auto end = std::chrono::steady_clock::now();

                std::chrono::duration<double, std::milli> renderedTime = middle - start;
                std::chrono::duration<double, std::milli> areaTime = end - middle;

                BOOST_TEST_MESSAGE( "knockout " << knockout << " margin " << margin << ": polygons "
                                                << renderedTime.count() << " ms, area " << areaTime.count()
                                                << " ms, ratio " << area / rendered.Area() );
                BOOST_CHECK_CLOSE( area, rendered.Area(), 10.0 );
                BOOST_CHECK_LT( areaTime.count() * 3, renderedTime.count() );
            }
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
