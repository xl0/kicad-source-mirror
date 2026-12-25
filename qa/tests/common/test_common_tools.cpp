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

#include <base_units.h>
#include <eda_draw_frame.h>
#include <eda_units.h>
#include <gal/gal_display_options.h>
#include <gal/graphics_abstraction_layer.h>
#include <kiway.h>
#include <page_info.h>
#include <title_block.h>
#include <tool/actions.h>
#include <tool/common_tools.h>
#include <tool/selection.h>
#include <tool/tool_manager.h>
#include <view/view.h>
#include <view/view_controls.h>


BOOST_AUTO_TEST_SUITE( CommonTools )


/**
 * Arrow keys must step moved items from where they are, not from the mouse pointer, which is only at the
 * nearest pixel, or elsewhere after panning.
 *
 * https://gitlab.com/kicad/code/kicad/-/issues/24054
 */
BOOST_AUTO_TEST_CASE( ArrowKeyOriginDuringMove )
{
    const VECTOR2D mouse( 100196330.9, 102196942.5 );
    const VECTOR2D keyboard( 100200000, 102600000 );
    const VECTOR2I reference( 100100000, 102600000 );

    KIGFX::VC_SETTINGS settings;
    settings.Reset();

    SELECTION selection;

    // Nothing is being moved: free cursor movement
    BOOST_CHECK_EQUAL( COMMON_TOOLS::GetArrowKeyOrigin( settings, selection, mouse ), mouse );

    // First arrow key of a move
    selection.SetReferencePoint( reference );
    BOOST_CHECK_EQUAL( COMMON_TOOLS::GetArrowKeyOrigin( settings, selection, mouse ), VECTOR2D( reference ) );

    // Following arrow keys
    settings.m_lastKeyboardCursorPositionValid = true;
    settings.m_lastKeyboardCursorPosition = keyboard;
    BOOST_CHECK_EQUAL( COMMON_TOOLS::GetArrowKeyOrigin( settings, selection, mouse ), keyboard );
}


BOOST_AUTO_TEST_SUITE_END()


namespace
{
boost::test_tools::assertion_result canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


class CLICK_TEST_FRAME : public EDA_DRAW_FRAME
{
public:
    CLICK_TEST_FRAME( KIWAY* aKiway ) :
            EDA_DRAW_FRAME( aKiway, nullptr, FRAME_T_COUNT, wxS( "Test" ), wxDefaultPosition, wxDefaultSize,
                            wxDEFAULT_FRAME_STYLE | wxFRAME_NO_TASKBAR, wxS( "ClickTestFrame" ), unityScale )
    {
    }

    void               SetPageSettings( const PAGE_INFO& ) override {}
    const PAGE_INFO&   GetPageSettings() const override { return m_page; }
    const VECTOR2I     GetPageSizeIU() const override { return VECTOR2I(); }
    const VECTOR2I&    GetGridOrigin() const override { return m_origin; }
    void               SetGridOrigin( const VECTOR2I& ) override {}
    const TITLE_BLOCK& GetTitleBlock() const override { return m_titleBlock; }
    void               SetTitleBlock( const TITLE_BLOCK& ) override {}
    wxWindow*          GetToolCanvas() const override { return nullptr; }
    void               UpdateStatusBar() override {} // Needs a canvas

private:
    PAGE_INFO   m_page;
    VECTOR2I    m_origin;
    TITLE_BLOCK m_titleBlock;
};


/// View controls with the mouse at a fixed position
class FIXED_MOUSE_CONTROLS : public KIGFX::VIEW_CONTROLS
{
public:
    FIXED_MOUSE_CONTROLS( KIGFX::VIEW* aView, const VECTOR2D& aMouse ) :
            VIEW_CONTROLS( aView ),
            m_mouse( aMouse )
    {
    }

    void     PinCursorInsideNonAutoscrollArea( bool ) override {}
    VECTOR2D GetMousePosition( bool ) const override { return m_mouse; }
    VECTOR2D GetRawCursorPosition( bool ) const override { return m_mouse; }
    VECTOR2D GetCursorPosition( bool ) const override { return m_mouse; }
    void     SetCursorPosition( const VECTOR2D&, bool, bool, long ) override {}
    void     SetCrossHairCursorPosition( const VECTOR2D&, bool ) override {}
    void     WarpMouseCursor( const VECTOR2D&, bool, bool ) override {}
    void     CenterOnCursor() override {}

private:
    VECTOR2D m_mouse;
};


class MOUSE_RECORDER_TOOL : public TOOL_INTERACTIVE
{
public:
    MOUSE_RECORDER_TOOL() :
            TOOL_INTERACTIVE( "test.mouseRecorder" )
    {
    }

    void Reset( RESET_REASON aReason ) override {}

    int Record( const TOOL_EVENT& aEvent )
    {
        m_events.push_back( aEvent );

        return 0;
    }

    std::vector<TOOL_EVENT> m_events;

private:
    void setTransitions() override { Go( &MOUSE_RECORDER_TOOL::Record, TOOL_EVENT( TC_MOUSE, TA_ANY ) ); }
};
} // namespace


BOOST_AUTO_TEST_SUITE( CommonToolsWindow, *boost::unit_test::precondition( canRunDisplayTests ) )


/**
 * The selection tools ignore a click without a button press before it, so the Click hotkey selected nothing.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24094
 */
BOOST_AUTO_TEST_CASE( ClickHotkeyPressesButtonFirst )
{
    const VECTOR2D mouse( 1000, 2000 );

    KIWAY                      kiway( KFCTL_STANDALONE );
    CLICK_TEST_FRAME*          frame = new CLICK_TEST_FRAME( &kiway );
    KIGFX::GAL_DISPLAY_OPTIONS options;
    KIGFX::GAL                 gal( options );
    KIGFX::VIEW                view;
    FIXED_MOUSE_CONTROLS       controls( &view, mouse );

    view.SetGAL( &gal );

    {
        TOOL_MANAGER         mgr;
        MOUSE_RECORDER_TOOL* recorder = new MOUSE_RECORDER_TOOL();

        mgr.SetEnvironment( nullptr, &view, &controls, nullptr, frame );
        mgr.RegisterTool( new COMMON_TOOLS() );
        mgr.RegisterTool( recorder );

        // Enough for the tool to know its frame, and does not need the settings of an application
        mgr.ResetTools( TOOL_BASE::SHUTDOWN );

        mgr.RunAction( ACTIONS::cursorClick );

        BOOST_REQUIRE_EQUAL( recorder->m_events.size(), 2 );
        BOOST_CHECK( recorder->m_events[0].IsMouseDown( BUT_LEFT ) );
        BOOST_CHECK( recorder->m_events[1].IsClick( BUT_LEFT ) );

        for( const TOOL_EVENT& event : recorder->m_events )
            BOOST_CHECK_EQUAL( event.Position(), mouse );
    }

    delete frame;
}


BOOST_AUTO_TEST_SUITE_END()
