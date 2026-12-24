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
#include "eeschema_test_utils.h"

#include <fields_grid_table.h>
#include <lib_symbol.h>
#include <project.h>
#include <sch_reference_list.h>
#include <sch_symbol.h>
#include <schematic.h>


// Regression tests for https://gitlab.com/kicad/code/kicad/-/issues/26265

BOOST_FIXTURE_TEST_SUITE( Issue26265FieldUrlTextVars, KI_TEST::SCHEMATIC_TEST_FIXTURE )


BOOST_AUTO_TEST_CASE( Symbol )
{
    LoadSchematic( wxFileName( KI_TEST::GetEeschemaTestDataDir(), wxS( "test_issue24663_sheet_dnp" ),
                               FILEEXT::KiCadSchematicFileExtension ) );

    SCH_REFERENCE_LIST refs;
    m_schematic->BuildSheetListSortedByPageNumbers().GetSymbols( refs, SYMBOL_FILTER_ALL );
    BOOST_REQUIRE_EQUAL( refs.GetCount(), 1 );
    m_schematic->SetCurrentSheet( refs[0].GetSheetPath() );

    SCH_SYMBOL* symbol = refs[0].GetSymbol();
    SCH_FIELD   storedPn( symbol, FIELD_T::USER, wxS( "PN" ) );
    storedPn.SetText( wxS( "TEST123" ) );
    symbol->AddField( storedPn );

    // The dialog edits copies of the fields
    std::vector<SCH_FIELD> fields = symbol->GetFields();
    SCH_FIELD&             pn = fields.back();
    PROJECT&               project = m_schematic->Project();

    auto resolve =
            [&]( const wxString& aUrl )
            {
                return ResolveFieldUrl( fields, aUrl, project );
            };

    BOOST_CHECK_EQUAL( resolve( wxS( "file:///C:/Datasheets/${PN}/" ) ), wxS( "file:///C:/Datasheets/TEST123/" ) );
    BOOST_CHECK_EQUAL( resolve( wxS( "https://a.com/${REFERENCE}/${SYMBOL_NAME}" ) ), wxS( "https://a.com/R1/R" ) );

    // A backslash is a path separator, also in the value of a project variable
    project.GetTextVars()[wxS( "VENDOR" )] = wxS( "TI" );
    project.GetTextVars()[wxS( "DS" )] = wxS( "D:\\ds\\${VENDOR}\\${PN}" );
    BOOST_CHECK_EQUAL( resolve( wxS( "${DS}\\a.pdf" ) ), wxS( "D:\\ds\\TI\\TEST123\\a.pdf" ) );

    // Edits which are not in the symbol yet
    pn.SetText( wxS( "${VENDOR}-NEW" ) );
    BOOST_CHECK_EQUAL( resolve( wxS( "${DS}\\${PN}.pdf" ) ), wxS( "D:\\ds\\TI\\TI-NEW\\TI-NEW.pdf" ) );

    // A field which refers to itself must not affect other variables
    symbol->GetField( wxS( "PN" ) )->SetText( wxS( "${PN}" ) );
    BOOST_CHECK_EQUAL( resolve( wxS( "${KIPRJMOD}/${SYMBOL_NAME}.pdf" ) ), wxS( "${KIPRJMOD}/R.pdf" ) );
}


BOOST_AUTO_TEST_CASE( LibSymbol )
{
    LIB_SYMBOL             symbol( wxS( "part" ) );
    std::vector<SCH_FIELD> fields = { SCH_FIELD( &symbol, FIELD_T::USER, wxS( "PN" ) ) };
    fields[0].SetText( wxS( "TEST123" ) );

    BOOST_CHECK_EQUAL( ResolveFieldUrl( fields, wxS( "https://a.com/${SYMBOL_NAME}/${PN}" ), m_manager.Prj() ),
                       wxS( "https://a.com/part/TEST123" ) );
}


BOOST_AUTO_TEST_SUITE_END()
