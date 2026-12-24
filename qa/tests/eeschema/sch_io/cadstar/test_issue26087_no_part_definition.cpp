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

/**
 * @file test_issue26087_no_part_definition.cpp
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26087
 *
 * Older CADSTAR designs store parts without a part definition.  The gates placed for such a part
 * must share one library symbol with one unit per gate, which also goes into the symbol library.
 */

#include <boost/test/unit_test.hpp>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <map>
#include <memory>
#include <set>

#include <lib_symbol.h>
#include <sch_io/cadstar/sch_io_cadstar_archive.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <settings/settings_manager.h>


BOOST_AUTO_TEST_CASE( CadstarNoPartDefinition )
{
    SETTINGS_MANAGER           manager;
    std::unique_ptr<SCHEMATIC> schematic( new SCHEMATIC( nullptr ) );

    manager.LoadProject( "" );
    schematic->SetProject( &manager.Prj() );
    schematic->CurrentSheet().clear();
    schematic->CurrentSheet().push_back( &schematic->Root() );

    SCH_IO_CADSTAR_ARCHIVE plugin;
    plugin.LoadSchematicFile( KI_TEST::GetEeschemaTestDataDir() + "io/cadstar/issue26087_no_part_definition.csa",
                              schematic.get() );

    const std::map<wxString, std::set<wxString>> expectedPins = {
        { wxS( "U1A" ), { wxS( "1" ), wxS( "2" ) } },
        { wxS( "U1B" ), { wxS( "3" ), wxS( "4" ) } },
        { wxS( "U2A" ), { wxS( "5" ), wxS( "6" ) } },
        { wxS( "U2C" ), { wxS( "7" ), wxS( "8" ) } }
    };

    std::map<wxString, std::set<wxString>> placedPins;
    const SCH_SHEET_PATH                   path = schematic->BuildSheetListSortedByPageNumbers().front();

    for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

        // A symbol which differs from the one already on the screen gets a library name of its own
        BOOST_CHECK( symbol->UseLibIdLookup() );

        for( SCH_PIN* pin : symbol->GetPins( &path ) )
            placedPins[symbol->GetRef( &path, true )].insert( pin->GetNumber() );
    }

    BOOST_CHECK( placedPins == expectedPins );

    std::map<wxString, int> unitCounts;

    for( LIB_SYMBOL* symbol : plugin.GetImportedCachedLibrarySymbols() )
    {
        unitCounts[symbol->GetName()] = symbol->GetUnitCount();
        delete symbol;
    }

    // The gates of TEST_GAP are A and C
    BOOST_CHECK_EQUAL( unitCounts[wxS( "TEST_DUAL" )], 2 );
    BOOST_CHECK_EQUAL( unitCounts[wxS( "TEST_GAP" )], 3 );
}
