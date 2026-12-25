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
#include <sch_commit.h>
#include <sch_textbox.h>
#include <preview_items/angle_item.h>
#include <tool/point_editor_behavior.h>
#include <tool/tool_manager.h>
#include <tools/sch_point_editor.h>


struct SCH_TEXTBOX_FIXTURE
{
    SCH_TEXTBOX m_textbox;

    SCH_TEXTBOX_FIXTURE() :
            m_textbox( LAYER_NOTES, 0, FILL_T::NO_FILL, wxT( "Hello World" ) )
    {
        m_textbox.SetTextSize( VECTOR2I( schIUScale.MilsToIU( 50 ), schIUScale.MilsToIU( 50 ) ) );
        m_textbox.SetStart( VECTOR2I( 0, 0 ) );
        m_textbox.SetEnd( VECTOR2I( schIUScale.MilsToIU( 2000 ), schIUScale.MilsToIU( 500 ) ) );
    }
};


/// Drags the handles of the point editor without a frame.
struct SCH_POINT_EDITOR_TEST_FIXTURE
{
    TOOL_MANAGER     m_manager;
    SCH_POINT_EDITOR m_editor;

    void DragHandle( SCH_ITEM& aItem, const VECTOR2I& aFrom, const VECTOR2I& aTo )
    {
        m_editor.makePointsAndBehavior( &aItem );

        EDIT_POINTS& points = *m_editor.m_editPoints;
        EDIT_POINT*  handle = nullptr;

        for( unsigned i = 0; i < points.PointsSize() && !handle; ++i )
        {
            if( points.Point( i ).GetPosition() == aFrom )
                handle = &points.Point( i );
        }

        BOOST_REQUIRE( handle );

        SCH_COMMIT             commit( &m_manager );
        std::vector<EDA_ITEM*> updatedItems;

        handle->SetPosition( aTo );
        m_editor.m_editBehavior->UpdateItem( *handle, points, commit, updatedItems );
    }
};


BOOST_FIXTURE_TEST_SUITE( SchTextbox, SCH_TEXTBOX_FIXTURE )


/**
 * Verify that GetMinSize() returns height-only constraint for non-empty text.
 */
BOOST_AUTO_TEST_CASE( GetMinSizeReturnsHeightOnly )
{
    VECTOR2I minSize = m_textbox.GetMinSize();

    BOOST_CHECK_EQUAL( minSize.x, 0 );
    BOOST_CHECK_GT( minSize.y, 0 );
}


/**
 * Verify that GetMinSize() height grows when more text is added.
 */
BOOST_AUTO_TEST_CASE( GetMinSizeGrowsWithMoreText )
{
    VECTOR2I minSizeShort = m_textbox.GetMinSize();

    m_textbox.SetText( wxT( "Hello World\nSecond Line\nThird Line" ) );
    m_textbox.ClearBoundingBoxCache();
    m_textbox.ClearRenderCache();
    VECTOR2I minSizeLong = m_textbox.GetMinSize();

    BOOST_CHECK_GT( minSizeLong.y, minSizeShort.y );
}


/**
 * Verify that GetMinSize() height grows when vertical margins are increased.
 */
BOOST_AUTO_TEST_CASE( GetMinSizeIncludesMargins )
{
    m_textbox.SetText( wxT( "A" ) );
    m_textbox.SetMarginLeft( 0 );
    m_textbox.SetMarginRight( 0 );
    m_textbox.SetMarginTop( 0 );
    m_textbox.SetMarginBottom( 0 );
    m_textbox.ClearBoundingBoxCache();
    m_textbox.ClearRenderCache();

    VECTOR2I minSizeNoMargin = m_textbox.GetMinSize();

    int margin = schIUScale.MilsToIU( 100 );
    m_textbox.SetMarginTop( margin );
    m_textbox.SetMarginBottom( margin );
    m_textbox.ClearBoundingBoxCache();
    m_textbox.ClearRenderCache();

    VECTOR2I minSizeWithMargin = m_textbox.GetMinSize();

    BOOST_CHECK_EQUAL( minSizeNoMargin.x, 0 );
    BOOST_CHECK_EQUAL( minSizeWithMargin.x, 0 );
    BOOST_CHECK_GT( minSizeWithMargin.y, minSizeNoMargin.y );
}


/**
 * Verify that GetMinSize() returns zero for both axes with empty text.
 */
BOOST_AUTO_TEST_CASE( GetMinSizeEmptyText )
{
    m_textbox.SetText( wxT( "" ) );
    m_textbox.ClearBoundingBoxCache();
    m_textbox.ClearRenderCache();

    VECTOR2I minSize = m_textbox.GetMinSize();

    BOOST_CHECK_EQUAL( minSize.x, 0 );
    BOOST_CHECK_EQUAL( minSize.y, 0 );
}


/**
 * Verify that GetMinSize() swaps the constrained axis for vertical text.
 */
BOOST_AUTO_TEST_CASE( GetMinSizeVerticalText )
{
    m_textbox.SetText( wxT( "Test" ) );
    m_textbox.ClearBoundingBoxCache();
    m_textbox.ClearRenderCache();

    VECTOR2I minSizeH = m_textbox.GetMinSize();

    m_textbox.SetTextAngle( ANGLE_VERTICAL );
    m_textbox.ClearBoundingBoxCache();
    m_textbox.ClearRenderCache();

    VECTOR2I minSizeV = m_textbox.GetMinSize();

    BOOST_CHECK_EQUAL( minSizeH.x, 0 );
    BOOST_CHECK_GT( minSizeH.y, 0 );
    BOOST_CHECK_GT( minSizeV.x, 0 );
    BOOST_CHECK_EQUAL( minSizeV.y, 0 );
}


/**
 * Verify that width is always unconstrained regardless of text content.
 */
BOOST_AUTO_TEST_CASE( GetMinSizeAllowsWidthReduction )
{
    m_textbox.SetText( wxT( "This is a very long line of text that should exceed the box width" ) );
    m_textbox.ClearBoundingBoxCache();
    m_textbox.ClearRenderCache();

    VECTOR2I minSize = m_textbox.GetMinSize();

    BOOST_CHECK_EQUAL( minSize.x, 0 );
    BOOST_CHECK_GT( minSize.y, 0 );
}


/**
 * Dragging the center handle moves the text box and keeps its size.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26140
 */
BOOST_AUTO_TEST_CASE( DragCenterHandleMovesBox )
{
    const VECTOR2I start = m_textbox.GetStart();
    const VECTOR2I end = m_textbox.GetEnd();
    const VECTOR2I center = m_textbox.GetCenter();
    const VECTOR2I delta( schIUScale.MilsToIU( -300 ), schIUScale.MilsToIU( 700 ) );

    SCH_POINT_EDITOR_TEST_FIXTURE editor;
    editor.DragHandle( m_textbox, center, center + delta );

    BOOST_CHECK_EQUAL( m_textbox.GetStart(), start + delta );
    BOOST_CHECK_EQUAL( m_textbox.GetEnd(), end + delta );
}


/**
 * Verify that only the margin on the side the text is aligned to counts towards the minimum height, and that
 * the text still fits into a box of that height.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25568
 */
BOOST_AUTO_TEST_CASE( GetMinSizeIgnoresMarginOppositeAlignment )
{
    const int left = schIUScale.MilsToIU( 100 );
    const int top = schIUScale.MilsToIU( 200 );
    const int right = schIUScale.MilsToIU( 300 );
    const int bottom = schIUScale.MilsToIU( 400 );

    struct CASE
    {
        EDA_ANGLE         angle;
        GR_TEXT_V_ALIGN_T align;
        int               margin;
    };

    const std::vector<CASE> cases = { { ANGLE_HORIZONTAL, GR_TEXT_V_ALIGN_TOP, top },
                                      { ANGLE_HORIZONTAL, GR_TEXT_V_ALIGN_CENTER, 0 },
                                      { ANGLE_HORIZONTAL, GR_TEXT_V_ALIGN_BOTTOM, bottom },
                                      { ANGLE_VERTICAL, GR_TEXT_V_ALIGN_TOP, left },
                                      { ANGLE_VERTICAL, GR_TEXT_V_ALIGN_CENTER, 0 },
                                      { ANGLE_VERTICAL, GR_TEXT_V_ALIGN_BOTTOM, right } };

    m_textbox.SetMarginLeft( left );
    m_textbox.SetMarginTop( top );
    m_textbox.SetMarginRight( right );
    m_textbox.SetMarginBottom( bottom );
    m_textbox.SetEnd( VECTOR2I( schIUScale.MilsToIU( 2000 ), schIUScale.MilsToIU( 2000 ) ) );

    for( const CASE& c : cases )
    {
        BOOST_TEST_CONTEXT( "angle " << c.angle.AsDegrees() << ", alignment " << static_cast<int>( c.align ) )
        {
            m_textbox.SetTextAngle( c.angle );
            m_textbox.SetVertJustify( c.align );
            m_textbox.ClearBoundingBoxCache();

            int      textHeight = m_textbox.GetTextBox( nullptr ).GetHeight();
            VECTOR2I minSize = m_textbox.GetMinSize();

            if( c.angle.IsVertical() )
            {
                BOOST_CHECK_EQUAL( minSize.x, textHeight + c.margin );
                continue;
            }

            BOOST_CHECK_EQUAL( minSize.y, textHeight + c.margin );

            SCH_TEXTBOX smallest( m_textbox );
            smallest.SetEnd( VECTOR2I( m_textbox.GetEnd().x, minSize.y ) );
            smallest.ClearBoundingBoxCache();

            BOX2I textBox = smallest.GetTextBox( nullptr );

            BOOST_CHECK_GE( textBox.GetTop(), 0 );
            BOOST_CHECK_LE( textBox.GetBottom(), minSize.y );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
