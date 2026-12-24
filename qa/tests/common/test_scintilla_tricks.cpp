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

#define BOOST_TEST_NO_MAIN
#include <boost/test/unit_test.hpp>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <scintilla_tricks.h>

#include <wx/frame.h>
#include <wx/stc/stc.h>


namespace
{
boost::test_tools::assertion_result canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


struct SCINTILLA_TRICKS_FIXTURE
{
    SCINTILLA_TRICKS_FIXTURE() :
            m_frame( new wxFrame( nullptr, wxID_ANY, wxS( "Test" ) ) ),
            m_editor( new wxStyledTextCtrl( m_frame, wxID_ANY ) ),
            m_tricks( m_editor, wxS( "{}" ), false )
    {
        m_frame->Show();
    }

    ~SCINTILLA_TRICKS_FIXTURE() { m_frame->Destroy(); }

    /// Open the completion list at the '|' in aText, which is not part of the text
    void ShowList( const wxString& aText )
    {
        m_editor->SetText( aText.BeforeFirst( '|' ) + aText.AfterFirst( '|' ) );
        m_editor->GotoPos( aText.Find( '|' ) );

        m_tricks.DoTextVarAutocomplete(
                []( const wxString& aRef, wxArrayString* aTokens )
                {
                    aTokens->Add( wxS( "COMMENT1" ) );
                    aTokens->Add( wxS( "ERC_ERROR <message_text>" ) );
                    aTokens->Add( wxS( "NET_NAME(<pin_number>)" ) );
                } );

        BOOST_REQUIRE( m_editor->AutoCompActive() );
    }

    void PressEnter()
    {
        wxKeyEvent event( wxEVT_CHAR_HOOK );
        event.SetEventObject( m_editor );
        event.m_keyCode = WXK_RETURN;
        m_editor->ProcessWindowEvent( event );
    }

    wxFrame*          m_frame;
    wxStyledTextCtrl* m_editor;
    SCINTILLA_TRICKS  m_tricks;
};
} // namespace


BOOST_FIXTURE_TEST_SUITE( ScintillaTricks, SCINTILLA_TRICKS_FIXTURE,
                          *boost::unit_test::precondition( canRunDisplayTests ) )


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25647
// Autocompleted text variables were left without their closing brace.
BOOST_AUTO_TEST_CASE( AutocompleteClosesTextVar )
{
    ShowList( wxS( "${COMM| tail" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${COMMENT1} tail" ) );
    BOOST_CHECK_EQUAL( m_editor->GetCurrentPos(), 11 );

    // The placeholder of the message is selected, so that typing replaces it
    ShowList( wxS( "${ERC_ER|" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${ERC_ERROR <message_text>}" ) );
    BOOST_CHECK_EQUAL( m_editor->GetSelectedText(), wxS( "<message_text>" ) );

    // Same with the other ways to accept, which Scintilla handles by itself
    ShowList( wxS( "${ERC_ER|" ) );
    m_editor->CmdKeyExecute( wxSTC_CMD_TAB );
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${ERC_ERROR <message_text>}" ) );
    BOOST_CHECK_EQUAL( m_editor->GetSelectedText(), wxS( "<message_text>" ) );

    // Cross-reference
    ShowList( wxS( "${U1:COMM|" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${U1:COMMENT1}" ) );

    // Braces around or after the variable are not its own
    ShowList( wxS( "${COMM| and ${VALUE}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${COMMENT1} and ${VALUE}" ) );

    ShowList( wxS( "~{${COMM|}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "~{${COMMENT1}}" ) );
}


BOOST_AUTO_TEST_CASE( AutocompleteKeepsClosedTextVar )
{
    ShowList( wxS( "${COMM|}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${COMMENT1}" ) );

    ShowList( wxS( "~{${COMM|}} ${VALUE" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "~{${COMMENT1}} ${VALUE" ) );

    // The content goes on after the completed word
    ShowList( wxS( "${ERC_ER| check me}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${ERC_ERROR <message_text> check me}" ) );
    BOOST_CHECK_EQUAL( m_editor->GetSelectedText(), wxS( "<message_text>" ) );

    ShowList( wxS( "${ERC_ER| check ${VALUE}\nand more}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${ERC_ERROR <message_text> check ${VALUE}\nand more}" ) );

    ShowList( wxS( "${U1:NET_NA|(3)}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${U1:NET_NAME(<pin_number>)(3)}" ) );
}


BOOST_AUTO_TEST_CASE( AutocompleteLeavesOtherTokensOpen )
{
    m_editor->SetText( wxS( "COMM" ) );
    m_editor->GotoPos( 4 );

    wxArrayString tokens;
    tokens.Add( wxS( "COMMENT1" ) );
    m_tricks.DoAutocomplete( wxS( "COMM" ), tokens );
    BOOST_REQUIRE( m_editor->AutoCompActive() );

    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "COMMENT1" ) );
}


BOOST_AUTO_TEST_SUITE_END()
