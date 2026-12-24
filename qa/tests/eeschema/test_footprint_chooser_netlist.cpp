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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <fields_grid_table.h>
#include <lib_symbol.h>


BOOST_AUTO_TEST_SUITE( FootprintChooserNetlist )


/**
 * The footprint chooser opened from the symbol properties must get the filters being edited there,
 * not those still stored in the symbol.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25939
 */
BOOST_AUTO_TEST_CASE( EditedFiltersReplaceStoredOnes )
{
    LIB_SYMBOL    symbol( wxS( "LP2985" ) );
    wxArrayString filters;

    filters.Add( wxS( "SOT?23*" ) );
    symbol.SetFPFilters( filters );
    BOOST_CHECK_EQUAL( BuildFootprintChooserSymbolNetlist( &symbol ), wxS( "\rSOT?23*\r" ) );

    filters[0] = wxS( "SOT?67*" );
    BOOST_CHECK_EQUAL( BuildFootprintChooserSymbolNetlist( &symbol, &filters ), wxS( "\rSOT?67*\r" ) );

    // All filters deleted in the dialog: the stored ones must not come back
    filters.Clear();
    BOOST_CHECK_EQUAL( BuildFootprintChooserSymbolNetlist( &symbol, &filters ), wxS( "\r\r" ) );
}


BOOST_AUTO_TEST_SUITE_END()
