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

#include <widgets/filter_combobox.h>

#include <wx/frame.h>
#include <wx/sizer.h>
#include <wx/textctrl.h>

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif


namespace
{
boost::test_tools::assertion_result canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


struct FILTER_COMBOBOX_FIXTURE
{
    FILTER_COMBOBOX_FIXTURE() :
            m_frame( new wxFrame( nullptr, wxID_ANY, wxS( "Test" ) ) ),
            m_text( new wxTextCtrl( m_frame, wxID_ANY ) ),
            m_combo( new FILTER_COMBOBOX( m_frame, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0,
                                          nullptr, wxCB_READONLY ) )
    {
        wxBoxSizer* sizer = new wxBoxSizer( wxVERTICAL );
        sizer->Add( m_text );
        sizer->Add( m_combo );
        m_frame->SetSizerAndFit( sizer );
        m_frame->Show();
    }

    ~FILTER_COMBOBOX_FIXTURE() { m_frame->Destroy(); }

    wxFrame*         m_frame;
    wxTextCtrl*      m_text;
    FILTER_COMBOBOX* m_combo;
};
} // namespace


BOOST_FIXTURE_TEST_SUITE( FilterCombobox, FILTER_COMBOBOX_FIXTURE,
                          *boost::unit_test::precondition( canRunDisplayTests ) )


// Regression test for the net selector, seen while checking https://gitlab.com/kicad/code/kicad/-/issues/25835
// The keyboard focus stayed in the window that had it, so typed keys went there: to the board, from the properties panel.
BOOST_AUTO_TEST_CASE( ReadOnlyTakesFocus )
{
    m_text->SetFocus();
    m_combo->SetFocus();

#ifdef __WXGTK__
    // wxWindow::FindFocus() may name a window that GTK does not send the keys to
    BOOST_CHECK( gtk_window_get_focus( GTK_WINDOW( m_frame->GetHandle() ) ) == m_combo->GetHandle() );
#else
    BOOST_CHECK( wxWindow::FindFocus() == m_combo );
#endif
}


// <delete> has a character code, which was put into the filter
BOOST_AUTO_TEST_CASE( DeleteLeavesFilterEmpty )
{
    wxKeyEvent event( wxEVT_CHAR_HOOK );
    event.SetEventObject( m_combo );
    event.m_keyCode = WXK_DELETE;
    event.m_uniChar = WXK_DELETE;
    m_combo->ProcessWindowEvent( event );

    BOOST_REQUIRE( m_combo->IsPopupShown() );

    wxTextCtrl* filter = nullptr;

    for( wxWindow* child : m_combo->GetPopupControl()->GetControl()->GetChildren() )
    {
        if( wxTextCtrl* text = dynamic_cast<wxTextCtrl*>( child ) )
            filter = text;
    }

    BOOST_REQUIRE( filter );
    BOOST_CHECK_EQUAL( filter->GetValue(), wxEmptyString );

    m_combo->Dismiss();
}


BOOST_AUTO_TEST_SUITE_END()
