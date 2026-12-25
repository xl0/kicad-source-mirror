/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <widgets/search_pane.h>
#include <widgets/search_pane_tab.h>
#include <wx/frame.h>

// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24840
// When an edit changed the search results, the highlight stayed on its row numbers and other items got picked.


namespace
{
bool canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


/// Finds each character of the query, and records what the list picks.
class CHARACTER_SEARCH_HANDLER : public SEARCH_HANDLER
{
public:
    CHARACTER_SEARCH_HANDLER() :
            SEARCH_HANDLER( wxS( "Test" ) )
    {
        m_columns.emplace_back( wxS( "Name" ), 2, wxLIST_FORMAT_LEFT );
    }

    int Search( const wxString& aQuery ) override
    {
        m_found = aQuery;
        return (int) m_found.length();
    }

    wxString GetResultCell( int aRow, int aCol ) override { return m_found.Mid( aRow, 1 ); }

    void Sort( int aCol, bool aAscending, std::vector<long>* aSelection ) override
    {
        std::vector<long> rows;

        for( long row : *aSelection )
        {
            int newRow = m_found.Find( m_sorted[row] );

            if( newRow != wxNOT_FOUND )
                rows.push_back( newRow );
        }

        *aSelection = rows;
        m_sorted = m_found;
    }

    bool SortFollowsItems() const override { return true; }

    void SelectItems( std::vector<long>& aItemRows ) override
    {
        m_picked.clear();

        for( long row : aItemRows )
            m_picked += m_found[row];

        m_pickCount++;
    }

    wxString m_found;
    wxString m_sorted;
    wxString m_picked;
    int      m_pickCount = 0;
};
} // namespace


BOOST_AUTO_TEST_SUITE( Issue24840SearchPaneHighlight, *boost::unit_test::precondition( canRunDisplayTests ) )


BOOST_AUTO_TEST_CASE( HighlightFollowsItems )
{
    auto                  handler = std::make_shared<CHARACTER_SEARCH_HANDLER>();
    wxFrame*              frame = new wxFrame( nullptr, wxID_ANY, wxS( "Search pane test" ) );
    SEARCH_PANE_LISTVIEW* list = new SEARCH_PANE_LISTVIEW( handler, frame );

    auto search = [&]( const wxString& aQuery )
    {
        list->UpdateResults( handler->Search( aQuery ) );
    };

    auto highlighted = [&]()
    {
        wxString found;

        for( long row = list->GetFirstSelected(); row >= 0; row = list->GetNextSelected( row ) )
            found += handler->GetResultCell( (int) row, 0 );

        return found;
    };

    auto update = [&]()
    {
        wxUpdateUIEvent event( list->GetId() );
        list->ProcessWindowEvent( event );
    };

    search( wxS( "ABCDE" ) );
    list->Select( 0 );
    list->Select( 2 );
    list->Select( 4 );
    update();
    BOOST_CHECK_EQUAL( handler->m_picked, wxS( "ACE" ) );
    BOOST_CHECK_EQUAL( handler->m_pickCount, 1 );

    // A picked item drops out.  The others stay highlighted, and nothing is picked anew.
    search( wxS( "BCDE" ) );
    update();
    BOOST_CHECK_EQUAL( highlighted(), wxS( "CE" ) );
    BOOST_CHECK_EQUAL( handler->m_pickCount, 1 );

    search( wxS( "BD" ) );
    update();
    BOOST_CHECK_EQUAL( highlighted(), wxS( "" ) );
    BOOST_CHECK_EQUAL( handler->m_pickCount, 1 );

    // A click which has not been handled yet when the results change is not lost
    list->Select( 1 );
    search( wxS( "ABCD" ) );
    update();
    BOOST_CHECK_EQUAL( handler->m_picked, wxS( "D" ) );
    BOOST_CHECK_EQUAL( handler->m_pickCount, 2 );

    frame->Destroy();
}


BOOST_AUTO_TEST_SUITE_END()
