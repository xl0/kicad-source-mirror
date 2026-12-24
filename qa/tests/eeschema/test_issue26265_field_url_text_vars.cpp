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

/**
 * @file test_issue26265_field_url_text_vars.cpp
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26265
 *
 * A URL field like "https://example.com/${PN}/" was shown resolved on the schematic, but the button in the
 * properties dialogs opened it with the variable still in it.
 */

#include <boost/test/unit_test.hpp>

#include <qa_utils/wx_utils/unit_test_utils.h>
#include "eeschema_test_utils.h"

#include <common.h>
#include <fields_grid_table.h>
#include <lib_symbol.h>
#include <project.h>
#include <sch_reference_list.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <title_block.h>

#include <wx/filename.h>
#include <wx/utils.h>


static SCH_FIELD makeField( SCH_ITEM* aParent, FIELD_T aType, const wxString& aName, const wxString& aText )
{
    SCH_FIELD field( aParent, aType, aName );
    field.SetText( aText );
    return field;
}


struct ISSUE26265_FIXTURE : public KI_TEST::SCHEMATIC_TEST_FIXTURE
{
};


BOOST_FIXTURE_TEST_SUITE( Issue26265FieldUrlTextVars, ISSUE26265_FIXTURE )


BOOST_AUTO_TEST_CASE( Symbol )
{
    // A root sheet with one subsheet, which has the only symbol, R1
    wxFileName fn( KI_TEST::GetEeschemaTestDataDir(), wxS( "test_issue24663_sheet_dnp" ),
                   FILEEXT::KiCadSchematicFileExtension );

    LoadSchematic( fn.GetFullPath() );

    SCH_REFERENCE_LIST refs;
    m_schematic->BuildSheetListSortedByPageNumbers().GetSymbols( refs, SYMBOL_FILTER_ALL );
    BOOST_REQUIRE_EQUAL( refs.GetCount(), 1 );

    SCH_SYMBOL* symbol = refs[0].GetSymbol();
    m_schematic->SetCurrentSheet( refs[0].GetSheetPath() );

    const wxString url = wxS( "file:///C:/Datasheets/${PN}/" );

    symbol->AddField( makeField( symbol, FIELD_T::USER, wxS( "PN" ), wxS( "TEST123" ) ) );
    symbol->AddField( makeField( symbol, FIELD_T::USER, wxS( "Documentation" ), url ) );

    // The dialog edits copies of the fields
    std::vector<SCH_FIELD> fields = symbol->GetFields();
    SCH_FIELD&             pn = fields[fields.size() - 2];
    SCH_FIELD&             doc = fields[fields.size() - 1];

    auto resolve =
            [&]( const wxString& aUrl )
            {
                return ResolveFieldUrl( fields, doc, aUrl );
            };

    BOOST_CHECK_EQUAL( resolve( url ), wxS( "file:///C:/Datasheets/TEST123/" ) );
    BOOST_CHECK_EQUAL( resolve( url ), symbol->GetField( wxS( "Documentation" ) )->GetShownText( FOR_GUI ) );

    // Variables which are not fields: from the symbol, and from an ancestor sheet
    BOOST_CHECK_EQUAL( resolve( wxS( "x:${REFERENCE}/${SYMBOL_NAME}/${SHEETPATH}" ) ),
                       wxS( "x:R1/R/" ) + refs[0].GetSheetPath().PathHumanReadable() );

    // Unknown variables stay, the environment variables are expanded later
    BOOST_CHECK_EQUAL( resolve( wxS( "${KICAD_NO_SUCH_VAR}/${pn}.pdf" ) ), wxS( "${KICAD_NO_SUCH_VAR}/TEST123.pdf" ) );

    // A backslash is a path separator
    BOOST_CHECK_EQUAL( resolve( wxS( "C:\\Datasheets\\${PN}\\a.pdf" ) ), wxS( "C:\\Datasheets\\TEST123\\a.pdf" ) );

    // Values of project and environment variables have backslashes as path separators, too.  Compare what is
    // opened in the end, as the environment variables are expanded by GetAssociatedDocument().
    PROJECT& project = m_schematic->Project();

    auto opened =
            [&]( const wxString& aUrl )
            {
                return ResolveUriByEnvVars( resolve( aUrl ), &project );
            };

    BOOST_REQUIRE( wxSetEnv( wxS( "KICAD_ISSUE26265" ), wxS( "ENV" ) ) );
    project.GetTextVars()[wxS( "VENDOR" )] = wxS( "TI" );
    project.GetTextVars()[wxS( "DS" )] = wxS( "D:\\Datasheets\\${VENDOR}" );
    project.GetTextVars()[wxS( "DS_ENV" )] = wxS( "D:\\Datasheets\\${KICAD_ISSUE26265}" );
    project.GetTextVars()[wxS( "DS_PN" )] = wxS( "D:\\Datasheets\\${PN}" );
    project.GetTextVars()[wxS( "WEB_PN" )] = wxS( "https://example.com/${PN}" );

    BOOST_CHECK_EQUAL( opened( wxS( "${DS}\\a.pdf" ) ), wxS( "D:\\Datasheets\\TI\\a.pdf" ) );
    BOOST_CHECK_EQUAL( opened( wxS( "file:///${DS}/a.pdf" ) ), wxS( "file:///D:\\Datasheets\\TI/a.pdf" ) );
    BOOST_CHECK_EQUAL( opened( wxS( "${DS_ENV}\\a.pdf" ) ), wxS( "D:\\Datasheets\\ENV\\a.pdf" ) );
    BOOST_CHECK_EQUAL( opened( wxS( "${DS_PN}\\a.pdf" ) ), wxS( "D:\\Datasheets\\TEST123\\a.pdf" ) );

    // The same for the title block
    TITLE_BLOCK titleBlock = m_schematic->CurrentSheet().LastScreen()->GetTitleBlock();
    titleBlock.SetComment( 0, wxS( "D:\\${VENDOR}" ) );
    m_schematic->CurrentSheet().LastScreen()->SetTitleBlock( titleBlock );
    BOOST_CHECK_EQUAL( opened( wxS( "${COMMENT1}\\a.pdf" ) ), wxS( "D:\\TI\\a.pdf" ) );

    // An edit which is not in the symbol yet, with nested variables and an expression
    pn.SetText( wxS( "${Value}-@{1+1}" ) );
    fields[1].SetText( wxS( "NEW" ) );
    BOOST_REQUIRE( fields[1].GetId() == FIELD_T::VALUE );
    BOOST_CHECK_EQUAL( resolve( url ), wxS( "file:///C:/Datasheets/NEW-2/" ) );
    BOOST_CHECK_EQUAL( opened( wxS( "${WEB_PN}.pdf" ) ), wxS( "https://example.com/NEW-2.pdf" ) );

    // A field which refers to itself must not recurse forever
    pn.SetText( wxS( "${PN}" ) );
    BOOST_CHECK_EQUAL( resolve( url ), url );

    // Such a field in the symbol must not affect other variables
    symbol->GetField( wxS( "PN" ) )->SetText( wxS( "${PN}" ) );
    BOOST_CHECK_EQUAL( opened( wxS( "${KICAD_ISSUE26265}/${VENDOR}/${SYMBOL_NAME}.pdf" ) ), wxS( "ENV/TI/R.pdf" ) );

    wxUnsetEnv( wxS( "KICAD_ISSUE26265" ) );
}


BOOST_AUTO_TEST_CASE( LibSymbol )
{
    LIB_SYMBOL symbol( wxS( "part" ) );

    std::vector<SCH_FIELD> fields = { makeField( &symbol, FIELD_T::USER, wxS( "PN" ), wxS( "TEST123" ) ),
                                      makeField( &symbol, FIELD_T::DATASHEET, wxEmptyString, wxEmptyString ) };

    BOOST_CHECK_EQUAL( ResolveFieldUrl( fields, fields[1], wxS( "https://example.com/${SYMBOL_NAME}/${PN}.pdf" ) ),
                       wxS( "https://example.com/part/TEST123.pdf" ) );
}


BOOST_AUTO_TEST_CASE( Sheet )
{
    SCH_SHEET sheet;

    std::vector<SCH_FIELD> fields = { makeField( &sheet, FIELD_T::SHEET_USER, wxS( "PN" ), wxS( "upper" ) ),
                                      makeField( &sheet, FIELD_T::SHEET_USER, wxS( "pn" ), wxS( "lower" ) ) };

    // Names of sheet fields are case-sensitive
    BOOST_CHECK_EQUAL( ResolveFieldUrl( fields, fields[0], wxS( "https://example.com/${pn}/${PN}" ) ),
                       wxS( "https://example.com/lower/upper" ) );
}


BOOST_AUTO_TEST_SUITE_END()
