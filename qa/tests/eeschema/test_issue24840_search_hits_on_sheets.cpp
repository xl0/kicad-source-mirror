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


/// Finds the symbols of a list of references.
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

protected:
    wxString getResultCell( const SCH_SEARCH_HIT& aHit, int aCol ) override
    {
        return static_cast<SCH_SYMBOL*>( aHit.item )->GetRef( aHit.sheetPath );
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

    // Pick D1 and RV2.  Sorting must not pick RV1 too.
    rows = { 0, 3 };
    handler.Sort( 0, false, &rows );
    BOOST_CHECK( rows == std::vector<long>( { 0, 3 } ) );

    // D1 drops out of the results.  D2 must not be picked in its place.
    BOOST_REQUIRE_EQUAL( handler.Search( wxS( "D2 RV1 RV2" ) ), 3 );
    handler.Sort( 0, true, &rows );
    BOOST_CHECK( rows == std::vector<long>( { 2 } ) );
}


BOOST_AUTO_TEST_CASE( HitsEndWithTheSelection )
{
    KIGFX::VIEW         view;
    TOOL_MANAGER        manager;
    SCH_SELECTION_TOOL* tool = new SCH_SELECTION_TOOL();
    SCH_TEXT            text;

    manager.SetEnvironment( nullptr, &view, nullptr, nullptr, nullptr );
    manager.RegisterTool( tool );

    const std::set<std::pair<KIID_PATH, KIID>> hits = { { KIID_PATH(), text.m_Uuid } };

    tool->SetSearchHits( hits );

    // Nothing is selected, but the hits have to go all the same
    tool->ClearSelection();
    BOOST_CHECK( tool->GetSearchHits().empty() );

    tool->SetSearchHits( hits );
    tool->AddItemToSel( &text );
    BOOST_CHECK( tool->GetSearchHits().empty() );

    tool->ClearSelection();
}


BOOST_AUTO_TEST_SUITE_END()
