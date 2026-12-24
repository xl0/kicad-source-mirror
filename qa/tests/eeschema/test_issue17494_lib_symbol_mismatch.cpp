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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/17494
 *
 * ERC reported symbols of database libraries as different from the library after a schematic was
 * reopened, although nothing had changed.  HTTP libraries had the same faults.
 */

#include <boost/test/unit_test.hpp>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <wx/ffile.h>
#include <wx/filename.h>

#include <database/database_lib_settings.h>
#include <kiid.h>
#include <lib_symbol.h>
#include <libraries/library_manager.h>
#include <libraries/symbol_library_adapter.h>
#include <reporter.h>
#include <richio.h>
#include <schematic_settings.h>
#include <sch_io/database/sch_io_database.h>
#include <sch_io/http_lib/sch_io_http_lib.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>

#include "http_lib_fake_server.h"


struct ISSUE17494_FIXTURE
{
    ISSUE17494_FIXTURE() :
            m_dir( wxFileName::GetTempDir() + wxS( "/qa-issue17494-" ) + KIID().AsString() ),
            m_adapter( m_manager )
    {
        const wxString data = wxString::FromUTF8( KI_TEST::GetTestDataRootDir() );

        BOOST_REQUIRE( wxFileName::Mkdir( m_dir ) );

        // Listing the libraries does not load them
        wxFFile table( m_dir + wxS( "/sym-lib-table" ), wxS( "w" ) );
        BOOST_REQUIRE( table.Write( wxS( "(sym_lib_table (version 7)\n"
                                         "(lib (name \"DB\")(type \"Database\")(uri \"" )
                                    + data + wxS( "dblib/qa_dblib_sqlite.kicad_dbl\")(options \"\")(descr \"\"))\n"
                                                  "(lib (name \"Device\")(type \"KiCad\")(uri \"" )
                                    + data + wxS( "libraries/Device.kicad_sym\")(options \"\")(descr \"\"))\n)\n" ) ) );
        table.Close();

        m_manager.LoadProjectTables( m_dir, { LIBRARY_TABLE_TYPE::SYMBOL } );
    }

    ~ISSUE17494_FIXTURE() { wxFileName::Rmdir( m_dir, wxPATH_RMDIR_RECURSIVE ); }

    /// The differences ERC finds between a library symbol and its copy in a schematic that was saved and reopened
    static wxString DifferencesToReloaded( const LIB_SYMBOL& aLibSymbol, const LIB_SYMBOL& aPlaced )
    {
        std::unique_ptr<LIB_SYMBOL> placed = aPlaced.Flatten();
        STRING_FORMATTER            formatter;

        SCH_IO_KICAD_SEXPR::FormatLibSymbol( placed.get(), formatter );

        std::string              text = formatter.GetString();
        std::vector<LIB_SYMBOL*> parsed = SCH_IO_KICAD_SEXPR::ParseLibSymbols( text, "issue17494" );

        BOOST_REQUIRE_EQUAL( parsed.size(), 1u );

        std::unique_ptr<LIB_SYMBOL> reloaded( parsed[0] );
        SCHEMATIC_SETTINGS          settings( nullptr, "empty" );
        WX_STRING_REPORTER          reporter;

        aLibSymbol.Flatten()->Compare( *reloaded, settings.SymbolCompareFlags(), &reporter );
        return reporter.GetMessages();
    }

    std::unique_ptr<LIB_SYMBOL> DatabasePart( const std::string& aFilters, const std::string& aSheet,
                                              const std::string& aSheetFieldName )
    {
        DATABASE_LIB_TABLE table;
        table.name = "Parts";
        table.key_col = "Id";
        table.symbols_col = "Symbols";
        table.footprints_col = "Footprints";
        table.properties.footprint_filters = "Filters";
        table.fields.emplace_back( "Sheet", aSheetFieldName, false, false, false, false );

        DATABASE_CONNECTION::ROW row;
        row["Id"] = std::string( "R1" );
        row["Symbols"] = std::string( "Device:R" );
        row["Footprints"] = std::string( "Resistor_SMD:R_0603" );
        row["Filters"] = aFilters;
        row["Sheet"] = aSheet;

        std::vector<std::unique_ptr<LIB_SYMBOL>> symbols =
                SCH_IO_DATABASE::BuildPreviewSymbols( &m_adapter, table, false, { row }, nullptr );

        BOOST_REQUIRE_EQUAL( symbols.size(), 1u );
        return std::move( symbols[0] );
    }

    wxString               m_dir;
    LIBRARY_MANAGER        m_manager;
    SYMBOL_LIBRARY_ADAPTER m_adapter;
};


BOOST_FIXTURE_TEST_SUITE( Issue17494LibSymbolMismatch, ISSUE17494_FIXTURE )


/// The libraries load in parallel, so the one that holds the symbols may come after the database.
BOOST_AUTO_TEST_CASE( DatabaseLoadsItsSourceLibrary )
{
    BOOST_REQUIRE( !m_adapter.IsLibraryLoaded( wxS( "Device" ) ) );

    std::optional<LIB_STATUS> status = m_adapter.LoadOne( wxS( "DB" ) );
    BOOST_REQUIRE( status && status->load_status == LOAD_STATUS::LOADED );

    std::unique_ptr<LIB_SYMBOL> part( m_adapter.LoadSymbol( wxS( "DB" ), wxS( "Resistors/RES-002" ) ) );
    BOOST_REQUIRE( part );
    BOOST_CHECK_EQUAL( part->GetGraphicalPins().size(), 2u );
}


BOOST_AUTO_TEST_CASE( HttpLibraryLoadsItsSourceLibrary )
{
    const std::string    root = "http://fake.test/v1/";
    HTTP_LIB_FAKE_SERVER server;
    server.InstallStandardLibrary( root );
    server.SetResponse( root + "parts/category/1.json", { 200, R"([ { "id": "res-10k", "name": "R_10K" } ])" } );
    server.SetResponse( root + "parts/res-10k.json", { 200, R"({
  "id": "res-10k",
  "name": "R_10K",
  "symbolIdStr": "Device:R",
  "footprint_filters": [ "", "R_*\nR0603*" ],
  "fields": { "value": { "value": "10k" } }
})" } );

    SCH_IO_HTTP_LIB plugin;
    plugin.SetLibraryManagerAdapter( &m_adapter );
    plugin.SetConnectionBuilder( [&]( const HTTP_LIB_SOURCE& aSource )
                                 {
                                     return std::make_unique<HTTP_LIB_CONNECTION>( aSource, true,
                                                                                   server.MakeRetriever() );
                                 } );

    const wxString path = wxString::FromUTF8( KI_TEST::GetEeschemaTestDataDir() + "test_http_lib.kicad_httplib" );
    wxArrayString  names;
    plugin.EnumerateSymbolLib( names, path );

    std::unique_ptr<LIB_SYMBOL> part( plugin.LoadSymbol( path, wxS( "R_10K" ) ) );
    BOOST_REQUIRE( part );
    BOOST_CHECK_EQUAL( part->GetGraphicalPins().size(), 2u );
    BOOST_CHECK_EQUAL( DifferencesToReloaded( *part, *part ), wxString() );
}


/// A disabled library must not be contacted, whoever refers to it.
BOOST_AUTO_TEST_CASE( DisabledSourceLibraryStaysUnloaded )
{
    std::optional<LIBRARY_TABLE_ROW*> row = m_adapter.GetRow( wxS( "Device" ) );
    BOOST_REQUIRE( row );
    ( *row )->SetDisabled( true );

    m_adapter.LoadOne( wxS( "DB" ) );
    BOOST_CHECK( !m_adapter.IsLibraryLoaded( wxS( "Device" ) ) );
}


BOOST_AUTO_TEST_CASE( DatabasePartMatchesItsReloadedCopy )
{
    for( const std::string& filters : { "", "R_*", "R_* R0603*", "R_*\r\nR0603*", "R_*\tR0603*" } )
    {
        for( const std::string& fieldName : { "Datasheet", "datasheet", "Sheet" } )
        {
            BOOST_TEST_CONTEXT( "filters '" << filters << "', field " << fieldName )
            {
                std::unique_ptr<LIB_SYMBOL> part = DatabasePart( filters, "https://example.com/r.pdf", fieldName );
                BOOST_CHECK_EQUAL( DifferencesToReloaded( *part, *part ), wxString() );
            }
        }
    }
}


/// What did change in the database is still reported.
BOOST_AUTO_TEST_CASE( ChangedDatabasePartStillDiffers )
{
    std::unique_ptr<LIB_SYMBOL> placed = DatabasePart( "R_*", "old", "datasheet" );
    std::unique_ptr<LIB_SYMBOL> filters = DatabasePart( "R_*\nR0603*", "old", "datasheet" );
    std::unique_ptr<LIB_SYMBOL> sheet = DatabasePart( "R_*", "new", "datasheet" );

    BOOST_CHECK( !DifferencesToReloaded( *filters, *placed ).IsEmpty() );
    BOOST_CHECK( !DifferencesToReloaded( *sheet, *placed ).IsEmpty() );
}


BOOST_AUTO_TEST_SUITE_END()
