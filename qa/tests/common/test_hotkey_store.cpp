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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <boost/test/unit_test.hpp>

#include <hotkey_store.h>
#include <hotkeys_basic.h>
#include <tool/tool_action.h>
#include <tool/tool_event.h>
#include <tool/tool_dispatcher.h>
#include <tool/tool_manager.h>
#include <widgets/widget_hotkey_list.h>

BOOST_AUTO_TEST_SUITE( HotkeyStore )

BOOST_AUTO_TEST_CASE( PersistenceAndDefaults )
{
    TOOL_ACTION action1( TOOL_ACTION_ARGS().Name( "common.test1" ).FriendlyName( "Test1" )
                         .Scope( AS_GLOBAL ).DefaultHotkey( 'A' ) );
    TOOL_ACTION action2( TOOL_ACTION_ARGS().Name( "common.test2" ).FriendlyName( "Test2" )
                         .Scope( AS_GLOBAL ).DefaultHotkey( 'B' ) );

    HOTKEY_STORE store;
    store.Init( { &action1, &action2 }, false );

    auto& sections = store.GetSections();
    BOOST_REQUIRE( !sections.empty() );

    HOTKEY& hk = sections[0].m_HotKeys[0];
    hk.m_EditKeycode = 'C';
    store.SaveAllHotkeys();
    BOOST_CHECK_EQUAL( action1.GetHotKey(), 'C' );

    store.ResetAllHotkeysToDefault();
    BOOST_CHECK_EQUAL( sections[0].m_HotKeys[0].m_EditKeycode, action1.GetDefaultHotKey() );
}

BOOST_AUTO_TEST_CASE( DuplicateRegistration )
{
    TOOL_ACTION action1( TOOL_ACTION_ARGS().Name( "common.test1" ).FriendlyName( "Test1" )
                         .Scope( AS_GLOBAL ).DefaultHotkey( 'A' ) );
    TOOL_ACTION action2( TOOL_ACTION_ARGS().Name( "common.test2" ).FriendlyName( "Test2" )
                         .Scope( AS_GLOBAL ).DefaultHotkey( 'B' ) );

    HOTKEY_STORE store;
    store.Init( { &action1, &action2 }, false );

    HOTKEY* conflict = nullptr;
    bool has = store.CheckKeyConflicts( &action1, action2.GetHotKey(), &conflict );
    BOOST_CHECK( has );
    BOOST_CHECK( conflict != nullptr );

    has = store.CheckKeyConflicts( &action1, 'Z', &conflict );
    BOOST_CHECK( !has );
}

BOOST_AUTO_TEST_CASE( KeycodeSerialization )
{
    int code = MD_CTRL + 'M';
    wxString name = KeyNameFromKeyCode( code );
    int round = KeyCodeFromKeyName( name );
    BOOST_CHECK_EQUAL( code, round );
}

#ifdef __WXGTK__
/**
 * With Ctrl and Shift, keys with two characters must give the shifted one, both when a hotkey is
 * assigned and when it is used, although wxEVT_CHAR_HOOK can report the unshifted one.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/15181
 */
BOOST_AUTO_TEST_CASE( ShiftedPunctuation )
{
    struct KEYPRESS
    {
        int         m_KeyCode;
        int         m_RawCode; // GDK key value
        int         m_Modifiers;
        const char* m_Name;    // of the hotkey as assigned
        int         m_Pressed; // key code when used; RunHotKey() ignores Shift except for letters
    };

    const KEYPRESS keypresses[] = {
        { ',', '<', wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+<", '<' },
        { '<', '<', wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+<", '<' },
        { ',', ',', wxMOD_CONTROL, "Ctrl+,", ',' },
        { '9', '(', wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+(", '(' },
        { '7', '/', wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+/", '/' }, // German layout
        { '7', '7', wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+7", '7' }, // French layout
        { '9', '(', wxMOD_ALT | wxMOD_SHIFT, "Alt+(", '(' },
        { '9', '9', wxMOD_CONTROL, "Ctrl+9", '9' },
        { 'P', 'P', wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+Shift+P", 'P' },
        { WXK_F3, 0xFFC0, wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+Shift+F3", WXK_F3 },
        { WXK_SPACE, ' ', wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+Shift+Space", WXK_SPACE },
        { ',', 0, wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+,", ',' }, // no raw key code
    };

    TOOL_MANAGER    mgr;
    TOOL_DISPATCHER dispatcher( &mgr );

    for( const KEYPRESS& keypress : keypresses )
    {
        BOOST_TEST_CONTEXT( keypress.m_Name << " from key code " << keypress.m_KeyCode )
        {
            wxKeyEvent event( wxEVT_CHAR_HOOK );
            event.m_keyCode = keypress.m_KeyCode;
            event.m_rawCode = keypress.m_RawCode;
            event.SetControlDown( keypress.m_Modifiers & wxMOD_CONTROL );
            event.SetShiftDown( keypress.m_Modifiers & wxMOD_SHIFT );
            event.SetAltDown( keypress.m_Modifiers & wxMOD_ALT );

            BOOST_CHECK_EQUAL( KeyNameFromKeyCode( WIDGET_HOTKEY_LIST::MapKeypressToKeycode( event ) ),
                               wxString( keypress.m_Name ) );

            bool                      special = false;
            std::optional<TOOL_EVENT> toolEvent = dispatcher.GetToolEvent( &event, &special );

            BOOST_REQUIRE( toolEvent );
            BOOST_CHECK_EQUAL( toolEvent->KeyCode(), keypress.m_Pressed );
        }
    }
}
#endif

BOOST_AUTO_TEST_SUITE_END()

