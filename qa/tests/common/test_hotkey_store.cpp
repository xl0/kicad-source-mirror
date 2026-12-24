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

/**
 * Keys of national keyboards which are not in ASCII could not be used as hotkeys.
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26302
 */
BOOST_AUTO_TEST_CASE( Latin1Keys )
{
    struct KEYPRESS
    {
        int         m_KeyCode; // As in wxKeyEvent: WXK_NONE for wxEVT_CHAR in UTF-8 locales
        int         m_UniChar;
        bool        m_Shift;
        bool        m_Ctrl;
        int         m_Hotkey;
        const char* m_Name;
    };

    const KEYPRESS keypresses[] = {
        { 0xBD, 0xBD, false, false, 0xBD, "\u00BD" },                      // one half, wxEVT_CHAR_HOOK
        { WXK_NONE, 0xBD, false, false, 0xBD, "\u00BD" },                  // one half, wxEVT_CHAR
        { WXK_NONE, 0xA7, true, false, 0xA7, "\u00A7" },                   // section sign is Shift + one half
        { WXK_NONE, 0xB2, false, false, 0xB2, "\u00B2" },                  // superscript two
        { WXK_NONE, 0xE6, false, false, 0xC6, "\u00C6" },                  // ae
        { WXK_NONE, 0xC6, true, false, 0xC6 | MD_SHIFT, "Shift+\u00C6" },
        { 0xE6, 0xE6, false, true, 0xC6 | MD_CTRL, "Ctrl+\u00C6" },
        { WXK_NONE, 0xF7, false, false, 0xF7, "\u00F7" },                  // division sign is no letter
        { 'r', 'r', false, false, 'R', "R" },
        { WXK_F1, WXK_NONE, true, false, WXK_F1 | MD_SHIFT, "Shift+F1" },
    };

    for( const KEYPRESS& keypress : keypresses )
    {
        BOOST_TEST_CONTEXT( keypress.m_Name )
        {
            wxKeyEvent event( wxEVT_CHAR );
            event.m_keyCode = keypress.m_KeyCode;
            event.m_uniChar = keypress.m_UniChar;
            event.SetShiftDown( keypress.m_Shift );
            event.SetControlDown( keypress.m_Ctrl );

            BOOST_CHECK_EQUAL( WIDGET_HOTKEY_LIST::MapKeypressToKeycode( event ), keypress.m_Hotkey );

            bool     found = false;
            wxString name = KeyNameFromKeyCode( keypress.m_Hotkey, &found );

            BOOST_CHECK( found );
            BOOST_CHECK_EQUAL( name, wxString::FromUTF8( keypress.m_Name ) );
            BOOST_CHECK_EQUAL( KeyCodeFromKeyName( name ), keypress.m_Hotkey );
        }
    }
}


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

