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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <base_units.h>
#include <eda_draw_frame.h>
#include <kiway.h>
#include <page_info.h>
#include <properties/pg_editors.h>
#include <properties/pg_properties.h>
#include <title_block.h>

#include <wx/propgrid/propgrid.h>
#include <wx/testing.h>


namespace
{
boost::test_tools::assertion_result canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


/// Parent of the property grid, and stands in for the footprint chooser: picks a footprint, or cancels without one
class TEST_FRAME : public EDA_DRAW_FRAME
{
public:
    TEST_FRAME( KIWAY* aKiway, const wxString& aPick = wxEmptyString ) :
            EDA_DRAW_FRAME( aKiway, nullptr, FRAME_FOOTPRINT_CHOOSER, wxS( "Test" ), wxDefaultPosition,
                            wxDefaultSize, wxDEFAULT_FRAME_STYLE, wxS( "TestFrame" ), unityScale ),
            m_pick( aPick )
    {
    }

    bool ShowModal( wxString* aResult, wxWindow* ) override
    {
        *aResult = m_pick;
        return !m_pick.IsEmpty();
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
    wxString    m_pick;
    PAGE_INFO   m_page;
    VECTOR2I    m_origin;
    TITLE_BLOCK m_titleBlock;
};


class TEST_KIWAY : public KIWAY
{
public:
    TEST_KIWAY() :
            KIWAY( KFCTL_STANDALONE )
    {
    }

    KIWAY_PLAYER* Player( FRAME_T, bool, wxTopLevelWindow* ) override { return new TEST_FRAME( this, m_pick ); }

    wxString m_pick;
};


struct PG_EDITORS_FIXTURE
{
    PG_EDITORS_FIXTURE() :
            m_frame( new TEST_FRAME( &m_kiway ) ),
            m_fpidEditor( m_frame, []() { return std::string(); } ),
            m_urlEditor( m_frame ),
            m_grid( new wxPropertyGrid( m_frame ) )
    {
        m_grid->Bind( wxEVT_PG_CHANGED,
                      [this]( wxPropertyGridEvent& )
                      {
                          m_commits++;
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

        // A handler which throws would leave the grid in the middle of its event
        wxAssertHandler_t handler = wxSetAssertHandler( nullptr );
        buttons->GetButton( 0 )->ProcessWindowEvent( event );
        wxSetAssertHandler( handler );
    }

    TEST_KIWAY      m_kiway;
    TEST_FRAME*     m_frame;
    PG_FPID_EDITOR  m_fpidEditor;
    PG_URL_EDITOR   m_urlEditor;
    wxPropertyGrid* m_grid;
    wxPGProperty*   m_property = nullptr;
    int             m_commits = 0;
};
} // namespace


// Regression tests for https://gitlab.com/kicad/code/kicad/-/issues/26086
BOOST_FIXTURE_TEST_SUITE( PgEditors, PG_EDITORS_FIXTURE, *boost::unit_test::precondition( canRunDisplayTests ) )


BOOST_AUTO_TEST_CASE( FootprintChosen )
{
    m_kiway.m_pick = wxS( "Lib:New" );
    PressButton( &m_fpidEditor, wxS( "Lib:Old" ) );

    BOOST_CHECK_EQUAL( m_property->GetValue().GetString(), wxS( "Lib:New" ) );
    BOOST_CHECK_EQUAL( m_grid->GetEditorTextCtrl()->GetValue(), wxS( "Lib:New" ) );
    BOOST_CHECK_EQUAL( m_commits, 1 );
}


BOOST_AUTO_TEST_CASE( FootprintChooserCancelled )
{
    PressButton( &m_fpidEditor, wxS( "Lib:Old" ) );

    BOOST_CHECK_EQUAL( m_property->GetValue().GetString(), wxS( "Lib:Old" ) );
    BOOST_CHECK_EQUAL( m_commits, 0 );
}


BOOST_AUTO_TEST_CASE( DatasheetFileChosen )
{
    wxTEST_DIALOG( PressButton( &m_urlEditor, wxEmptyString ), wxExpectModal<wxFileDialog>( wxS( "/a.pdf" ) ) );

    BOOST_CHECK( m_property->GetValue().GetString().StartsWith( wxS( "file://" ) ) );
    BOOST_CHECK_EQUAL( m_commits, 1 );
}


BOOST_AUTO_TEST_SUITE_END()
