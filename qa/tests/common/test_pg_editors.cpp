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

#include <base_units.h>
#include <eda_draw_frame.h>
#include <kiway.h>
#include <page_info.h>
#include <properties/pg_editors.h>
#include <properties/pg_properties.h>
#include <title_block.h>

#include <wx/modalhook.h>
#include <wx/propgrid/propgrid.h>


namespace
{
boost::test_tools::assertion_result canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


void reportAssert( const wxString& aFile, int aLine, const wxString& aFunc, const wxString& aCond,
                   const wxString& aMsg )
{
    BOOST_ERROR( wxString::Format( wxS( "%s(%d): assert \"%s\" failed in %s()" ), aFile, aLine, aCond, aFunc ) );
}


/// Stands in for the footprint chooser: picks a footprint, or cancels when that is empty
class TEST_CHOOSER : public KIWAY_PLAYER
{
public:
    TEST_CHOOSER( KIWAY* aKiway, const wxString& aPick ) :
            KIWAY_PLAYER( aKiway, nullptr, FRAME_FOOTPRINT_CHOOSER, wxS( "Chooser" ), wxDefaultPosition,
                          wxDefaultSize, wxDEFAULT_FRAME_STYLE, wxS( "TestChooser" ), unityScale ),
            m_pick( aPick )
    {
    }

    bool ShowModal( wxString* aResult, wxWindow* ) override
    {
        if( m_pick.IsEmpty() )
            return false;

        *aResult = m_pick;
        return true;
    }

    wxWindow* GetToolCanvas() const override { return nullptr; }

private:
    wxString m_pick;
};


class TEST_CHOOSER_KIWAY : public KIWAY
{
public:
    TEST_CHOOSER_KIWAY() :
            KIWAY( KFCTL_STANDALONE )
    {
    }

    KIWAY_PLAYER* Player( FRAME_T, bool, wxTopLevelWindow* ) override { return new TEST_CHOOSER( this, m_pick ); }

    wxString m_pick;
};


class TEST_DRAW_FRAME : public EDA_DRAW_FRAME
{
public:
    TEST_DRAW_FRAME( KIWAY* aKiway ) :
            EDA_DRAW_FRAME( aKiway, nullptr, FRAME_T_COUNT, wxS( "Test" ), wxDefaultPosition, wxDefaultSize,
                            wxDEFAULT_FRAME_STYLE | wxFRAME_NO_TASKBAR, wxS( "TestDrawFrame" ), unityScale )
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

private:
    PAGE_INFO   m_page;
    VECTOR2I    m_origin;
    TITLE_BLOCK m_titleBlock;
};


/// Answers the file dialog without showing it
class FILE_DIALOG_HOOK : public wxModalDialogHook
{
public:
    FILE_DIALOG_HOOK( int aAnswer ) :
            m_answer( aAnswer )
    {
        Register();
    }

protected:
    int Enter( wxDialog* ) override { return m_answer; }

private:
    int m_answer;
};


struct PG_EDITORS_FIXTURE
{
    PG_EDITORS_FIXTURE() :
            m_frame( new TEST_DRAW_FRAME( &m_kiway ) ),
            m_fpidEditor( m_frame, []() { return std::string(); } ),
            m_urlEditor( m_frame )
    {
        m_grid = new wxPropertyGrid( m_frame, wxID_ANY, wxDefaultPosition, wxSize( 400, 200 ) );
        m_grid->Bind( wxEVT_PG_CHANGED,
                      [this]( wxPropertyGridEvent& aEvent )
                      {
                          m_commits.push_back( aEvent.GetPropertyValue().GetString() );
                      } );
    }

    ~PG_EDITORS_FIXTURE() { delete m_frame; }

    /// Open aEditor on a property with aValue and press the button next to the text
    void PressButton( const wxPGEditor* aEditor, const wxString& aValue )
    {
        m_property = new PGPROPERTY_STRING();
        m_property->SetName( wxS( "Test" ) );
        m_property->SetEditor( aEditor );
        m_property->SetValue( aValue );
        m_grid->Append( m_property );
        BOOST_REQUIRE( m_grid->SelectProperty( m_property, true ) );

        wxPGMultiButton* buttons = dynamic_cast<wxPGMultiButton*>( m_grid->GetEditorControlSecondary() );
        BOOST_REQUIRE( buttons );

        wxCommandEvent event( wxEVT_BUTTON, buttons->GetButtonId( 0 ) );
        event.SetEventObject( buttons->GetButton( 0 ) );

        // The default handler throws, which would leave the grid in the middle of its event
        wxAssertHandler_t handler = wxSetAssertHandler( &reportAssert );
        buttons->GetButton( 0 )->ProcessWindowEvent( event );
        wxSetAssertHandler( handler );
    }

    /// The property, its edit control and the change events must agree
    void Check( const wxString& aValue, size_t aCommits )
    {
        BOOST_CHECK_EQUAL( m_property->GetValue().GetString(), aValue );
        BOOST_CHECK_EQUAL( m_grid->GetEditorTextCtrl()->GetValue(), aValue );
        BOOST_CHECK_EQUAL( m_commits.size(), aCommits );

        for( const wxString& value : m_commits )
            BOOST_CHECK_EQUAL( value, aValue );
    }

    TEST_CHOOSER_KIWAY    m_kiway;
    TEST_DRAW_FRAME*      m_frame;
    PG_FPID_EDITOR        m_fpidEditor;
    PG_URL_EDITOR         m_urlEditor;
    wxPropertyGrid*       m_grid;
    wxPGProperty*         m_property = nullptr;
    std::vector<wxString> m_commits;
};
} // namespace


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26086
BOOST_FIXTURE_TEST_SUITE( PgEditors, PG_EDITORS_FIXTURE, *boost::unit_test::precondition( canRunDisplayTests ) )


BOOST_AUTO_TEST_CASE( FootprintChosen )
{
    m_kiway.m_pick = wxS( "Lib:New" );
    PressButton( &m_fpidEditor, wxS( "Lib:Old" ) );
    Check( wxS( "Lib:New" ), 1 );
}


BOOST_AUTO_TEST_CASE( FootprintChooserCancelled )
{
    PressButton( &m_fpidEditor, wxS( "Lib:Old" ) );
    Check( wxS( "Lib:Old" ), 0 );
}


BOOST_AUTO_TEST_CASE( DatasheetFileChosen )
{
    FILE_DIALOG_HOOK hook( wxID_OK );
    PressButton( &m_urlEditor, wxEmptyString );

    // The dialog was not shown, so its path is empty
    Check( wxS( "file://" ), 1 );
}


BOOST_AUTO_TEST_CASE( DatasheetFileCancelled )
{
    FILE_DIALOG_HOOK hook( wxID_CANCEL );
    PressButton( &m_urlEditor, wxEmptyString );
    Check( wxEmptyString, 0 );
}


BOOST_AUTO_TEST_SUITE_END()
