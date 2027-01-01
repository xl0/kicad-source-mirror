/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <boost/test/unit_test.hpp>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <tool/tool_dispatcher.h>
#include <tool/tool_manager.h>
#include <tool/tool_interactive.h>
#include <tool/action_menu.h>
#include <tool/tools_holder.h>
#include <gal/gal_display_options.h>
#include <gal/graphics_abstraction_layer.h>
#include <view/view.h>
#include <view/view_controls.h>

#include <fmt/format.h>
#include <wx/display.h>
#include <wx/evtloop.h>

#ifdef __WXGTK__
#include <gdk/gdk.h>
#endif

/**
 * Tests for TOOL_DISPATCHER::ShouldDropAutoRepeat, the pure decision that discards backlogged
 * OS key auto-repeat events delivered after a hotkey was released (issue 24540).
 */

BOOST_AUTO_TEST_SUITE( ToolDispatcherAutoRepeat )

// A single key press whose key has already been released (a quick tap) must always run.
BOOST_AUTO_TEST_CASE( LeadingEdgeAlwaysRuns )
{
    int        lastKey = 0;
    wxLongLong lastTime = 0;

    bool drop = TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', /*now*/ 1000, /*keyIsDown*/ false,
                                                       lastKey, lastTime );

    BOOST_CHECK( !drop );
    BOOST_CHECK_EQUAL( lastKey, 'R' );
    BOOST_CHECK( lastTime == 1000 );
}

// Repeats that arrive within the burst window while the key is still held keep running.
BOOST_AUTO_TEST_CASE( HeldKeyRepeatsRun )
{
    int        lastKey = 0;
    wxLongLong lastTime = 0;

    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1000, true, lastKey, lastTime ) );
    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1030, true, lastKey, lastTime ) );
    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1060, true, lastKey, lastTime ) );
}

// The defect: repeats from the same burst that arrive after release must be dropped.
BOOST_AUTO_TEST_CASE( StaleRepeatAfterReleaseDropped )
{
    int        lastKey = 0;
    wxLongLong lastTime = 0;

    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1000, true, lastKey, lastTime ) );

    // Backlogged events still in the queue after the key came up.
    BOOST_CHECK( TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1030, false, lastKey, lastTime ) );
    BOOST_CHECK( TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1060, false, lastKey, lastTime ) );
}

// A second deliberate tap after a human-scale gap is a new burst and must run again.
BOOST_AUTO_TEST_CASE( SecondDeliberateTapRuns )
{
    int        lastKey = 0;
    wxLongLong lastTime = 0;

    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1000, false, lastKey, lastTime ) );

    // Well beyond the auto-repeat window, so this is treated as a fresh press, not stale backlog.
    wxLongLong later = 1000 + TOOL_DISPATCHER::AutoRepeatWindowMs + 1;
    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', later, false, lastKey, lastTime ) );
}

// Switching to a different key starts a new burst whose leading edge runs.
BOOST_AUTO_TEST_CASE( DifferentKeyIsNewBurst )
{
    int        lastKey = 0;
    wxLongLong lastTime = 0;

    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'R', 1000, true, lastKey, lastTime ) );

    // A different hotkey arriving immediately is not part of the R burst.
    BOOST_CHECK( !TOOL_DISPATCHER::ShouldDropAutoRepeat( 'F', 1010, false, lastKey, lastTime ) );
}

BOOST_AUTO_TEST_SUITE_END()


namespace
{
// TOOL_EVENT's constructor reads ACTIONS::cancelInteractive, a static in another translation
// unit, so the event has to be initialized on first use rather than at file scope
const TOOL_EVENT& armMenuEvent()
{
    static const TOOL_EVENT evt( TC_COMMAND, TA_ACTION, std::string( "test.armContextMenu" ) );

    return evt;
}


/// The state of the keys and the system's metrics are only known with a display, and wxInitialize() opens none.
/// Closed again at the end, as other tests check for it.
class TEST_DISPLAY
{
#ifdef __WXGTK__
public:
    TEST_DISPLAY() :
            m_display( KI_TEST::CanDoDisplayTests() ? nullptr : gdk_display_open( nullptr ), &gdk_display_close )
    {
    }

private:
    std::unique_ptr<GdkDisplay, decltype( &gdk_display_close )> m_display;
#endif
};


class YIELDING_EVENT_LOOP : public wxEventLoop
{
public:
    bool IsYielding() const override { return true; }
};


class CONTEXT_MENU_TEST_TOOL : public TOOL_INTERACTIVE
{
public:
    CONTEXT_MENU_TEST_TOOL() :
            TOOL_INTERACTIVE( "test.contextMenuTool" ),
            m_menuRan( false ),
            m_menu( true )
    {
    }

    void Reset( RESET_REASON aReason ) override {}

    int ArmMenu( const TOOL_EVENT& aEvent )
    {
        Activate();
        SetContextMenu( &m_menu, CMENU_NOW );
        Wait( TOOL_EVENT( TC_COMMAND, TA_CHOICE_MENU_CLOSED ) );
        m_menuRan = true;

        return 0;
    }

    bool m_menuRan;

private:
    void setTransitions() override { Go( &CONTEXT_MENU_TEST_TOOL::ArmMenu, armMenuEvent() ); }

    ACTION_MENU m_menu;
};


class KEY_RECORDER_TOOL : public TOOL_INTERACTIVE
{
public:
    KEY_RECORDER_TOOL() :
            TOOL_INTERACTIVE( "test.keyRecorder" )
    {
    }

    void Reset( RESET_REASON aReason ) override {}

    int RecordKey( const TOOL_EVENT& aEvent )
    {
        m_keys.push_back( aEvent.KeyCode() );

        return 0;
    }

    std::vector<int> m_keys;

private:
    void setTransitions() override
    {
        Go( &KEY_RECORDER_TOOL::RecordKey, TOOL_EVENT( TC_KEYBOARD, TA_KEY_PRESSED ) );
    }
};
} // namespace


BOOST_AUTO_TEST_SUITE( ToolDispatcherKeys )

/**
 * Quick presses of different non-ASCII hotkeys must not be taken for auto-repeats of one key: their
 * wxEVT_CHAR events all have the key code WXK_NONE in UTF-8 locales.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26302
 */
BOOST_AUTO_TEST_CASE( QuickLatin1KeysAllRun )
{
    TEST_DISPLAY display;

    if( !KI_TEST::CanDoDisplayTests() )
    {
        BOOST_TEST_MESSAGE( "Skipping test - no display available" );
        return;
    }

    TOOL_MANAGER       mgr;
    KEY_RECORDER_TOOL* tool = new KEY_RECORDER_TOOL();

    mgr.SetEnvironment( nullptr, nullptr, nullptr, nullptr, nullptr );
    mgr.RegisterTool( tool );
    mgr.ResetTools( TOOL_BASE::RUN );

    TOOL_DISPATCHER dispatcher( &mgr );

    const std::vector<int> keys = { 0xA7, 0xD8 }; // section sign, O with stroke

    for( int key : keys )
    {
        wxKeyEvent event( wxEVT_CHAR );
        event.m_keyCode = WXK_NONE;
        event.m_uniChar = key;
        event.SetShiftDown( true );

        dispatcher.DispatchWxEvent( event );
    }

    BOOST_CHECK( tool->m_keys == keys );
}

BOOST_AUTO_TEST_SUITE_END()


namespace
{
class STILL_VIEW_CONTROLS : public KIGFX::VIEW_CONTROLS
{
public:
    using VIEW_CONTROLS::VIEW_CONTROLS;

    void     PinCursorInsideNonAutoscrollArea( bool ) override {}
    VECTOR2D GetMousePosition( bool aWorld ) const override { return aWorld ? m_cursor : m_view->ToScreen( m_cursor ); }
    VECTOR2D GetRawCursorPosition( bool ) const override { return m_cursor; }
    VECTOR2D GetCursorPosition( bool ) const override { return VECTOR2D(); }
    void     SetCursorPosition( const VECTOR2D&, bool, bool, long ) override {}
    void     SetCrossHairCursorPosition( const VECTOR2D&, bool ) override {}
    void     WarpMouseCursor( const VECTOR2D&, bool, bool ) override {}
    void     CenterOnCursor() override {}
    bool     HasMovedSince( long ) const override { return m_moved; }

    bool     m_moved = false;
    VECTOR2D m_cursor;
};


class TEST_HOLDER : public TOOLS_HOLDER
{
public:
    wxWindow* GetToolCanvas() const override { return nullptr; }

    void SetTool( const std::string& aName ) { m_toolStack = { aName }; }
};


class MOUSE_EVENTS_TOOL : public TOOL_INTERACTIVE
{
public:
    MOUSE_EVENTS_TOOL( KIGFX::VIEW& aView ) :
            TOOL_INTERACTIVE( "test.mouseEvents" ),
            m_view( aView )
    {
    }

    void Reset( RESET_REASON aReason ) override {}

    int Record( const TOOL_EVENT& aEvent )
    {
        std::string what = aEvent.IsMouseDown() ? "down" : aEvent.IsMouseUp() ? "up" : aEvent.IsClick() ? "click"
                           : aEvent.IsDrag() ? "drag" : "motion";
        m_events += fmt::format( "{} {} ", what, KiROUND( m_view.ToScreen( aEvent.Position() ).x ) );

        return 0;
    }

    std::string m_events;

private:
    void setTransitions() override { Go( &MOUSE_EVENTS_TOOL::Record, TOOL_EVENT( TC_MOUSE, TA_ANY ) ); }

    KIGFX::VIEW& m_view;
};


boost::test_tools::assertion_result hasDisplay( boost::unit_test::test_unit_id )
{
    TEST_DISPLAY display;

    return KI_TEST::CanDoDisplayTests();
}


/// Among the events: a key has ended the tool
const wxEventType TOOL_ENDS = wxEVT_NULL;


/// What the tools are told of mouse events that wait until the button has long been up
std::string eventsAtOnce( const std::vector<std::tuple<wxEventType, int, bool>>& aEvents, bool aPointerWarped = false )
{
    KIGFX::GAL_DISPLAY_OPTIONS options;
    KIGFX::GAL                 gal( options );
    KIGFX::VIEW                view;
    STILL_VIEW_CONTROLS        controls( &view );
    TEST_HOLDER                holder;
    TOOL_MANAGER               mgr;
    MOUSE_EVENTS_TOOL*         tool = new MOUSE_EVENTS_TOOL( view );

    controls.m_moved = aPointerWarped;
    view.SetGAL( &gal );
    holder.SetTool( "test.move" );
    mgr.SetEnvironment( nullptr, &view, &controls, nullptr, &holder );
    mgr.RegisterTool( tool );
    mgr.ResetTools( TOOL_BASE::RUN );

    TOOL_DISPATCHER dispatcher( &mgr );

    for( const auto& [type, x, leftDown] : aEvents )
    {
        if( type == TOOL_ENDS )
        {
            holder.SetTool( "test.select" );
            continue;
        }

        if( type == wxEVT_CHAR_HOOK )
        {
            wxKeyEvent escape( type );
            escape.m_keyCode = WXK_ESCAPE;
            dispatcher.DispatchWxEvent( escape );
            continue;
        }

        wxMouseEvent event( type );
        event.SetPosition( wxPoint( x, 100 ) );
        event.SetLeftDown( leftDown );
        controls.m_cursor = view.ToWorld( VECTOR2D( x, 100 ) );
        dispatcher.DispatchWxEvent( event );
    }

    return tool->m_events;
}
} // namespace


BOOST_FIXTURE_TEST_SUITE( ToolDispatcherDrags, TEST_DISPLAY,
                          *boost::unit_test::precondition( hasDisplay ) )

/**
 * By the time KiCad gets to a drag, the button may be up again: that says nothing about its beginning.
 */
BOOST_AUTO_TEST_CASE( DragHandledAfterRelease )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_MOTION, 102, true },
                                       { wxEVT_MOTION, 150, true },
                                       { wxEVT_LEFT_UP, 200, false } } ),
                       "down 100 motion 102 drag 150 drag 200 up 200 " );
}

/**
 * The windowing system merges moves that wait, in the end into none.
 */
BOOST_AUTO_TEST_CASE( DragWithoutMotion )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true }, { wxEVT_LEFT_UP, 200, false } } ),
                       "down 100 drag 200 drag 200 up 200 " );
}

/**
 * The release adds nothing to what the tools have followed.
 */
BOOST_AUTO_TEST_CASE( DragFollowed )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_MOTION, 150, true },
                                       { wxEVT_MOTION, 200, true },
                                       { wxEVT_LEFT_UP, 200, false } } ),
                       "down 100 drag 150 drag 200 up 200 " );
}

/**
 * The next tool does not begin anew with what was dragged.
 */
BOOST_AUTO_TEST_CASE( DragEndedByKey )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_MOTION, 150, true },
                                       { TOOL_ENDS, 0, true },
                                       { wxEVT_LEFT_UP, 200, false } } ),
                       "down 100 drag 150 up 200 " );
}

/**
 * Zooming warps the pointer: that is no way that a hand has made.
 */
BOOST_AUTO_TEST_CASE( ClickAcrossWarp )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true }, { wxEVT_LEFT_UP, 200, false } }, true ),
                       "down 100 click 100 " );
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_MOTION, 200, true },
                                       { wxEVT_LEFT_UP, 200, false } },
                                     true ),
                       "down 100 motion 200 click 100 " );
}

/**
 * What Escape has cancelled does not begin again with a move or the release.
 */
BOOST_AUTO_TEST_CASE( CancelledDrag )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_MOTION, 150, true },
                                       { wxEVT_CHAR_HOOK, 0, true },
                                       { wxEVT_MOTION, 170, true },
                                       { wxEVT_LEFT_UP, 200, false } } ),
                       "down 100 drag 150 motion 170 up 200 " );
}

BOOST_AUTO_TEST_CASE( ClickThatWobbles )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true }, { wxEVT_LEFT_UP, 102, false } } ),
                       "down 100 motion 100 click 100 " );
}

/**
 * Of the moves that wait only the first may come. Tools do at a click what they have prepared at the last motion, so
 * they have to hear of the place before it, if they have not.
 */
BOOST_AUTO_TEST_CASE( ClickAfterMergedMoves )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_MOTION, 90, false },
                                       { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_LEFT_UP, 100, false } } ),
                       "motion 90 down 100 motion 100 click 100 " );
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_MOTION, 100, false },
                                       { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_LEFT_UP, 100, false } } ),
                       "motion 100 down 100 click 100 " );
}

/**
 * A move without the button tells that its release was missed, during a drag or not.
 */
BOOST_AUTO_TEST_CASE( MissedRelease )
{
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true }, { wxEVT_MOTION, 200, false } } ),
                       "down 100 motion 100 click 100 " );
    BOOST_CHECK_EQUAL( eventsAtOnce( { { wxEVT_LEFT_DOWN, 100, true },
                                       { wxEVT_MOTION, 150, true },
                                       { wxEVT_MOTION, 200, false } } ),
                       "down 100 drag 150 up 200 " );
}

BOOST_AUTO_TEST_SUITE_END()


BOOST_AUTO_TEST_SUITE( ToolManagerContextMenu )

BOOST_AUTO_TEST_CASE( RightClickOpensMenuWhileEventLoopYields )
{
    if( !KI_TEST::CanDoDisplayTests() )
    {
        BOOST_TEST_MESSAGE( "Skipping test - no display available" );
        return;
    }

    TOOL_MANAGER            mgr;
    CONTEXT_MENU_TEST_TOOL* tool = new CONTEXT_MENU_TEST_TOOL();

    mgr.SetEnvironment( nullptr, nullptr, nullptr, nullptr, nullptr );
    mgr.RegisterTool( tool );
    mgr.ResetTools( TOOL_BASE::RUN );

    YIELDING_EVENT_LOOP  loop;
    wxEventLoopActivator activate( &loop );

    mgr.ProcessEvent( armMenuEvent() );
    BOOST_CHECK( !tool->m_menuRan );

    mgr.ProcessEvent( TOOL_EVENT( TC_MOUSE, TA_MOUSE_CLICK, BUT_RIGHT ) );
    BOOST_CHECK( tool->m_menuRan );
}

BOOST_AUTO_TEST_SUITE_END()
