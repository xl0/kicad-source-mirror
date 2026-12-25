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
#include <schematic_utils/schematic_file_util.h>

#include <sch_edit_frame.h>
#include <sch_screen.h>
#include <sch_symbol.h>
#include <sch_text.h>
#include <schematic.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <tools/sch_selection_tool.h>
#include <view/view.h>
#include <eeschema/widgets/search_handlers.h>

// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24840
// Items picked in the search pane on more than one sheet were dropped, so the properties panel stayed empty.

BOOST_AUTO_TEST_SUITE( Issue24840SearchHitsOnSheets )


/// Finds the symbols of a list of references, and shows the reference in column 0 and the value in column 1.
class REFERENCE_SEARCH_HANDLER : public SCH_SEARCH_HANDLER
{
public:
    REFERENCE_SEARCH_HANDLER( SCHEMATIC& aSchematic ) :
            SCH_SEARCH_HANDLER( wxS( "Test" ), nullptr ),
            m_sheets( aSchematic.Hierarchy() )
    {
    }

    int Search( const wxString& aReferences ) override
    {
        m_hitlist.clear();

        for( SCH_SHEET_PATH& sheet : m_sheets )
        {
            for( SCH_ITEM* item : sheet.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
            {
                SCH_SEARCH_HIT hit = { item, &sheet };

                if( wxSplit( aReferences, ' ' ).Index( getResultCell( hit, 0 ) ) != wxNOT_FOUND )
                    m_hitlist.push_back( hit );
            }
        }

        return (int) m_hitlist.size();
    }

    std::vector<long> Rows( const std::set<wxString>& aReferences )
    {
        std::vector<long> rows;

        for( size_t row = 0; row < m_hitlist.size(); ++row )
        {
            if( aReferences.contains( getResultCell( m_hitlist[row], 0 ) ) )
                rows.push_back( (long) row );
        }

        return rows;
    }

protected:
    wxString getResultCell( const SCH_SEARCH_HIT& aHit, int aCol ) override
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( aHit.item );

        return aCol == 0 ? symbol->GetRef( aHit.sheetPath ) : symbol->GetField( FIELD_T::VALUE )->GetText();
    }

private:
    SCH_SHEET_LIST m_sheets;
};


BOOST_AUTO_TEST_CASE( RowsFollowItemAndSheet )
{
    SETTINGS_MANAGER           settings;
    std::unique_ptr<SCHEMATIC> schematic;

    KI_TEST::LoadSchematic( settings, "netlists/complex_hierarchy/complex_hierarchy", schematic );

    REFERENCE_SEARCH_HANDLER handler( *schematic );
    std::vector<long>        rows;

    // RV1 and RV2 are one symbol, on two instances of its sheet
    BOOST_REQUIRE_EQUAL( handler.Search( wxS( "D1 D2 RV1 RV2" ) ), 4 );
    handler.Sort( 0, true, &rows );
    BOOST_CHECK( rows.empty() );

    rows = handler.Rows( { wxS( "D1" ), wxS( "RV2" ) } );
    BOOST_REQUIRE_EQUAL( rows.size(), 2 );

    // Sorting must not pick RV1 too
    for( int col : { 1, 0 } )
    {
        for( bool ascending : { false, true } )
        {
            handler.Sort( col, ascending, &rows );
            BOOST_CHECK( rows == handler.Rows( { wxS( "D1" ), wxS( "RV2" ) } ) );
        }
    }

    // D1 drops out of the results, and RV2 moves to another row.  An edit invalidates the results before that.
    handler.InvalidateResults();
    BOOST_REQUIRE_EQUAL( handler.Search( wxS( "D2 RV1 RV2" ) ), 3 );
    handler.Sort( 0, true, &rows );
    BOOST_CHECK_EQUAL( rows.size(), 1 );
    BOOST_CHECK( rows == handler.Rows( { wxS( "RV2" ) } ) );

    // No row may be picked in place of one which is gone
    handler.InvalidateResults();
    BOOST_REQUIRE_EQUAL( handler.Search( wxS( "D2 RV1" ) ), 2 );
    handler.Sort( 0, true, &rows );
    BOOST_CHECK( rows.empty() );
}


BOOST_AUTO_TEST_CASE( HitsResolveOncePerSheetInstance )
{
    SETTINGS_MANAGER           settings;
    std::unique_ptr<SCHEMATIC> schematic;

    // The root sheet has two instances of one sub-sheet file
    KI_TEST::LoadSchematic( settings, "netlists/complex_hierarchy/complex_hierarchy", schematic );

    std::map<KIID_PATH, std::set<KIID>> hits;
    std::set<wxString>                  expected = { wxS( "D1" ), wxS( "RV1" ), wxS( "RV2" ) };

    for( const SCH_SHEET_PATH& sheet : schematic->Hierarchy() )
    {
        for( SCH_ITEM* item : sheet.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            if( expected.contains( static_cast<SCH_SYMBOL*>( item )->GetRef( &sheet ) ) )
                hits[sheet.Path()].insert( item->m_Uuid );
        }
    }

    BOOST_REQUIRE_EQUAL( hits.size(), 3 );

    // Neither a deleted item nor a deleted sheet may come back
    hits.begin()->second.insert( KIID() );
    hits[KIID_PATH( KIID().AsString() )].insert( KIID() );

    std::set<wxString>  found;
    std::set<SCH_ITEM*> items;

    for( const auto& [item, sheet] : schematic->Hierarchy().ResolveItems( hits ) )
    {
        found.insert( static_cast<SCH_SYMBOL*>( item )->GetRef( &sheet ) );
        items.insert( item );
    }

    BOOST_CHECK( found == expected );
    BOOST_CHECK_EQUAL( items.size(), 2 );
}


BOOST_AUTO_TEST_CASE( HitsEndWithTheSelection )
{
    KIGFX::VIEW         view;
    TOOL_MANAGER        manager;
    SCH_SELECTION_TOOL* tool = new SCH_SELECTION_TOOL();
    SCH_TEXT            text;

    manager.SetEnvironment( nullptr, &view, nullptr, nullptr, nullptr );
    manager.RegisterTool( tool );

    const std::map<KIID_PATH, std::set<KIID>> hits = { { KIID_PATH(), { text.m_Uuid } } };

    tool->SetSearchHits( hits );
    BOOST_CHECK_EQUAL( tool->GetSearchHits().size(), 1 );

    // Nothing is selected, but the hits have to go all the same
    tool->ClearSelection();
    BOOST_CHECK( tool->GetSearchHits().empty() );

    tool->SetSearchHits( hits );
    tool->AddItemToSel( &text );
    BOOST_CHECK( tool->GetSearchHits().empty() );

    tool->ClearSelection();
}


BOOST_AUTO_TEST_SUITE_END()
