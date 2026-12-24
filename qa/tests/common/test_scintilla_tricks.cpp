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
 * WITHOUT ANY WARRANTY, without even the implied warranty of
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
#include <wx/app.h>
#include <wx/frame.h>
#include <wx/panel.h>


namespace
{
bool canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}
} // namespace


BOOST_AUTO_TEST_SUITE( ScintillaTricks, *boost::unit_test::precondition( canRunDisplayTests ) )


BOOST_AUTO_TEST_CASE( WrappedParagraphFollowsTheCaret )
{
    wxFrame* frame = new wxFrame( nullptr, wxID_ANY, wxS( "Scintilla" ), wxDefaultPosition, wxSize( 320, 240 ) );
    wxStyledTextCtrl* text =
            new wxStyledTextCtrl( new wxPanel( frame ), wxID_ANY, wxDefaultPosition, wxSize( 180, 48 ) );

    new SCINTILLA_TRICKS( text, wxEmptyString, false );
    text->SetWrapMode( wxSTC_WRAP_WORD );
    frame->Show( true );

    auto type = [&]( const wxString& aText )
    {
        text->AddText( aText );
        text->EnsureCaretVisible();
        wxTheApp->ProcessPendingEvents();
        text->Refresh();
        text->Update();
        wxTheApp->ProcessIdle();
        wxTheApp->ProcessPendingEvents();
    };

    type( wxS( "The spacing between the tracks of this bus is measured from the centre of each "
               "track, and the first track is placed on the cursor." ) );

    BOOST_REQUIRE_EQUAL( text->GetLineCount(), 1 );
    BOOST_REQUIRE_GT( text->WrapCount( 0 ) * text->TextHeight( 0 ), text->GetClientSize().y );

    type( wxS( " Reword it." ) );

    BOOST_CHECK_LT( text->PointFromPosition( text->GetCurrentPos() ).y, text->GetClientSize().y );

    frame->Destroy();
}


BOOST_AUTO_TEST_CASE( AutocompleteClosesTextVariables )
{
    wxFrame*          frame = new wxFrame( nullptr, wxID_ANY, wxS( "Scintilla" ) );
    wxStyledTextCtrl* text = new wxStyledTextCtrl( new wxPanel( frame ), wxID_ANY );
    SCINTILLA_TRICKS* tricks = new SCINTILLA_TRICKS( text, wxS( "{}" ), false );

    frame->Show( true );

    auto complete = [&]( const wxString& aBefore, const wxString& aAfter )
    {
        wxArrayString tokens;
        tokens.Add( wxS( "ERC_ERROR <message_text>" ) );

        text->SetText( aBefore + wxS( "ERC" ) + aAfter );
        text->GotoPos( aBefore.length() + 3 );
        tricks->DoAutocomplete( wxS( "ERC" ), tokens );
        text->AutoCompComplete();

        BOOST_CHECK_EQUAL( text->GetSelectedText(), "<message_text>" );
        return text->GetText();
    };

    BOOST_CHECK_EQUAL( complete( "${", "" ), "${ERC_ERROR <message_text>}" );
    BOOST_CHECK_EQUAL( complete( "${R1:", "" ), "${R1:ERC_ERROR <message_text>}" );
    BOOST_CHECK_EQUAL( complete( "${", "}" ), "${ERC_ERROR <message_text>}" );
    BOOST_CHECK_EQUAL( complete( "", "" ), "ERC_ERROR <message_text>" );

    frame->Destroy();
}


BOOST_AUTO_TEST_SUITE_END()


namespace
{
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


BOOST_FIXTURE_TEST_SUITE( ScintillaTricksAutocomplete, SCINTILLA_TRICKS_FIXTURE,
                          *boost::unit_test::precondition( canRunDisplayTests ) )


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25647
// Autocompleted text variables were left without their closing brace.
BOOST_AUTO_TEST_CASE( AutocompleteClosesTextVar )
{
    ShowList( wxS( "${COMM| tail" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${COMMENT1} tail" ) );
    BOOST_CHECK_EQUAL( m_editor->GetCurrentPos(), 11 );

    // Scintilla handles Tab by itself.  The placeholder of the message is selected, so that typing replaces it.
    ShowList( wxS( "${ERC_ER|" ) );
    m_editor->CmdKeyExecute( wxSTC_CMD_TAB );
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${ERC_ERROR <message_text>}" ) );
    BOOST_CHECK_EQUAL( m_editor->GetSelectedText(), wxS( "<message_text>" ) );

    // Cross-reference
    ShowList( wxS( "${U1:COMM|" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${U1:COMMENT1}" ) );

    // The closing brace is that of the overbar
    ShowList( wxS( "~{${COMM|}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "~{${COMMENT1}}" ) );
}


BOOST_AUTO_TEST_CASE( AutocompleteKeepsClosedTextVar )
{
    ShowList( wxS( "${COMM|}" ) );
    PressEnter();
    BOOST_CHECK_EQUAL( m_editor->GetText(), wxS( "${COMMENT1}" ) );

    // The content goes on after the completed word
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
