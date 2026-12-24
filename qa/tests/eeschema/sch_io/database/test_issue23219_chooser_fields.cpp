/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <ki_exception.h>
#include <lib_symbol.h>
#include <libraries/library_manager.h>
#include <libraries/symbol_library_adapter.h>
#include <sch_io/database/sch_io_database.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>


BOOST_AUTO_TEST_SUITE( Issue23219ChooserFields )


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23219
// A database library lists the fields marked visible_in_chooser, KiCad's own fields such as Value included.
BOOST_AUTO_TEST_CASE( DatabaseListsFieldsVisibleInChooser )
{
    LIBRARY_MANAGER        manager;
    SYMBOL_LIBRARY_ADAPTER adapter( manager );

    SCH_IO_DATABASE plugin;
    plugin.SetLibraryManagerAdapter( &adapter );

    try
    {
        plugin.CheckLibrary( KI_TEST::GetTestDataRootDir() + "dblib/qa_dblib.kicad_dbl" );
    }
    catch( const IO_ERROR& )
    {
        // Without an ODBC driver there is no connection, but the settings are loaded
    }

    std::vector<wxString> shown;
    plugin.GetDefaultSymbolFields( shown );

    const std::vector<wxString> expected = { wxS( "MPN" ), wxS( "Value" ), wxS( "Voltage Rating" ), wxS( "Cost" ),
                                             wxS( "Mass" ) };
    BOOST_CHECK_EQUAL_COLLECTIONS( shown.begin(), shown.end(), expected.begin(), expected.end() );
}


// A KiCad library has no such setting: its fields can be picked as columns but are not shown unasked.
BOOST_AUTO_TEST_CASE( KiCadLibraryShowsNoFieldsUnasked )
{
    SCH_IO_KICAD_SEXPR       plugin;
    std::vector<LIB_SYMBOL*> symbols; // owned by the plugin
    plugin.EnumerateSymbolLib( symbols, KI_TEST::GetTestDataRootDir() + "libraries/Device.kicad_sym" );

    std::vector<wxString> available;
    plugin.GetAvailableSymbolFields( available );
    BOOST_CHECK( !available.empty() );

    std::vector<wxString> shown;
    plugin.GetDefaultSymbolFields( shown );
    BOOST_CHECK( shown.empty() );
}


BOOST_AUTO_TEST_SUITE_END()
