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

#include <base_units.h>
#include <eda_base_frame.h>
#include <gal/color4d.h>
#include <kiway.h>
#include <properties/pg_editors.h>
#include <properties/pg_properties.h>
#include <widgets/properties_panel.h>

#include <wx/clipbrd.h>
#include <wx/combobox.h>
#include <wx/dataobj.h>
#include <wx/propgrid/propgrid.h>
#include <wx/textctrl.h>


namespace
{
boost::test_tools::assertion_result canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


class TEST_FRAME : public EDA_BASE_FRAME
{
public:
    TEST_FRAME( KIWAY* aKiway ) :
            EDA_BASE_FRAME( nullptr, FRAME_T_COUNT, wxS( "Test" ), wxDefaultPosition, wxSize( 400, 300 ),
                            wxDEFAULT_FRAME_STYLE | wxFRAME_NO_TASKBAR, wxS( "TestFrame" ), aKiway, unityScale )
    {
    }

    wxWindow* GetToolCanvas() const override { return nullptr; }
};


class TEST_PANEL : public PROPERTIES_PANEL
{
public:
    TEST_PANEL( EDA_BASE_FRAME* aFrame ) :
            PROPERTIES_PANEL( aFrame, aFrame )
    {
    }

    void UpdateData() override {}

protected:
    wxPGProperty* createPGProperty( const PROPERTY_BASE* ) const override { return nullptr; }

    void onLabelEditBegin( wxPropertyGridEvent& ) override {}
};


/// A combo box whose text can be edited, like that of a track's width
class COMBO_EDITOR : public wxPGEditor
{
public:
    wxString GetName() const override { return wxS( "TestComboEditor" ); }

    wxPGWindowList CreateControls( wxPropertyGrid* aGrid, wxPGProperty* aProperty, const wxPoint& aPos,
                                   const wxSize& aSize ) const override
    {
        return new wxComboBox( aGrid->GetPanel(), wxID_ANY, aProperty->GetValueAsString(), aPos, aSize, 0, nullptr,
                               wxCB_DROPDOWN );
    }

    void UpdateControl( wxPGProperty*, wxWindow* ) const override {}

    bool OnEvent( wxPropertyGrid*, wxPGProperty*, wxWindow*, wxEvent& ) const override { return false; }
};


struct PROPERTIES_PANEL_FIXTURE
{
    PROPERTIES_PANEL_FIXTURE() :
            m_kiway( KFCTL_STANDALONE ),
            m_frame( new TEST_FRAME( &m_kiway ) ),
            m_panel( new TEST_PANEL( m_frame ) ),
            m_grid( m_panel->GetPropertyGrid() )
    {
        m_frame->Show();
    }

    ~PROPERTIES_PANEL_FIXTURE() { m_frame->Destroy(); }

    /// Open the editor of a new property, as a click on its value does
    void Edit( wxPGProperty* aProperty )
    {
        m_grid->Append( aProperty );
        m_grid->SelectProperty( aProperty, true );
        BOOST_REQUIRE( m_grid->IsEditorFocused() );
    }

    /// Press Ctrl+C in the focused window
    /// @return the new clipboard text; "passed on" if the panel left the key to that window
    wxString Copy()
    {
        wxWindow* focus = wxWindow::FindFocus();
        BOOST_REQUIRE( focus );

        wxKeyEvent event( wxEVT_CHAR_HOOK );
        event.SetEventObject( focus );
        event.m_keyCode = 'C';
        event.SetControlDown( true );

        if( !focus->ProcessWindowEvent( event ) )
            return wxS( "passed on" );

        wxTextDataObject data;
        BOOST_REQUIRE( wxTheClipboard->Open() );
        wxTheClipboard->GetData( data );
        wxTheClipboard->Close();
        return data.GetText();
    }

    KIWAY           m_kiway;
    TEST_FRAME*     m_frame;
    TEST_PANEL*     m_panel;
    wxPropertyGrid* m_grid;
};
} // namespace


BOOST_FIXTURE_TEST_SUITE( PropertiesPanel, PROPERTIES_PANEL_FIXTURE,
                          *boost::unit_test::precondition( canRunDisplayTests ) )


// Regression tests for Ctrl+C in the properties panel, seen while checking
// https://gitlab.com/kicad/code/kicad/-/issues/25835
// An open text editor copies its selected text; for the other editors, which cannot copy, the panel copies the value.
BOOST_AUTO_TEST_CASE( CopyFromChoice )
{
    wxPGChoices choices;
    choices.Add( wxS( "SMD" ), 0 );
    choices.Add( wxS( "Through hole" ), 1 );

    Edit( new wxEnumProperty( wxS( "Type" ), wxS( "Type" ), choices, 1 ) );
    BOOST_CHECK_EQUAL( Copy(), wxS( "Through hole" ) );
}


BOOST_AUTO_TEST_CASE( CopyFromCheckbox )
{
    wxPropertyGrid::RegisterEditorClass( new PG_CHECKBOX_EDITOR() );

    Edit( new PGPROPERTY_BOOL( wxS( "Locked" ), wxS( "Locked" ), true ) );
    BOOST_CHECK_EQUAL( Copy(), wxS( "True" ) );
}


BOOST_AUTO_TEST_CASE( CopyFromTextEditor )
{
    Edit( new wxStringProperty( wxS( "Reference" ), wxS( "Reference" ), wxS( "R1" ) ) );
    BOOST_CHECK_EQUAL( Copy(), wxS( "passed on" ) );
}


// The text of a read-only property can be selected too
BOOST_AUTO_TEST_CASE( CopyFromReadOnlyText )
{
    wxPGProperty* prop = new wxStringProperty( wxS( "Library Link" ), wxS( "Library Link" ), wxS( "Device:R" ) );
    prop->ChangeFlag( wxPGFlags::ReadOnly, true );

    Edit( prop );
    BOOST_REQUIRE( m_grid->GetEditorTextCtrl() );
    BOOST_REQUIRE( !m_grid->GetEditorTextCtrl()->IsEditable() );
    BOOST_CHECK_EQUAL( Copy(), wxS( "passed on" ) );
}


BOOST_AUTO_TEST_CASE( CopyFromEditableCombo )
{
    wxPGProperty* prop = new wxStringProperty( wxS( "Width" ), wxS( "Width" ), wxS( "0.5 mm" ) );
    prop->SetEditor( wxPropertyGrid::RegisterEditorClass( new COMBO_EDITOR(), wxS( "TestComboEditor" ) ) );

    Edit( prop );
    BOOST_CHECK_EQUAL( Copy(), wxS( "passed on" ) );
}


BOOST_AUTO_TEST_CASE( CopyFromLabelEditor )
{
    Edit( new wxStringProperty( wxS( "Field" ), wxS( "Field" ), wxS( "value" ) ) );
    m_grid->BeginLabelEdit( 0 );
    BOOST_REQUIRE( m_grid->GetLabelEditor() );
    m_grid->GetLabelEditor()->SetFocus();
    BOOST_CHECK_EQUAL( Copy(), wxS( "passed on" ) );
}


BOOST_AUTO_TEST_SUITE_END()
