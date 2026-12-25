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
 * @file
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25334
 *
 * A database part with several alternative symbols took the number of units from the first one.
 * The units of the others were drawn on top of each other and could not be placed.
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
#include <sch_io/database/sch_io_database.h>


struct ISSUE25334_FIXTURE
{
    ISSUE25334_FIXTURE() :
            m_dir( wxFileName::GetTempDir() + wxS( "/qa-issue25334-" ) + KIID().AsString() ),
            m_adapter( m_manager )
    {
        const wxString data = wxString::FromUTF8( KI_TEST::GetEeschemaTestDataDir() );

        BOOST_REQUIRE( wxFileName::Mkdir( m_dir ) );

        wxFFile table( m_dir + wxS( "/sym-lib-table" ), wxS( "w" ) );
        BOOST_REQUIRE( table.Write( wxS( "(sym_lib_table (version 7)\n"
                                         "(lib (name \"src\")(type \"KiCad\")(uri \"" )
                                    + data + wxS( "issue25334/issue25334.kicad_sym\")(options \"\")(descr \"\"))\n)\n" ) ) );
        table.Close();

        m_manager.LoadProjectTables( m_dir, { LIBRARY_TABLE_TYPE::SYMBOL } );

        std::optional<LIB_STATUS> status = m_adapter.LoadOne( wxS( "src" ) );
        BOOST_REQUIRE( status && status->load_status == LOAD_STATUS::LOADED );
    }

    ~ISSUE25334_FIXTURE() { wxFileName::Rmdir( m_dir, wxPATH_RMDIR_RECURSIVE ); }

    std::unique_ptr<LIB_SYMBOL> DatabasePart( const std::string& aSymbols )
    {
        DATABASE_LIB_TABLE table;
        table.name = "Parts";
        table.key_col = "Id";
        table.symbols_col = "Symbols";
        table.footprints_col = "Footprints";

        DATABASE_CONNECTION::ROW row;
        row["Id"] = std::string( "U1" );
        row["Symbols"] = aSymbols;
        row["Footprints"] = std::string();

        std::vector<std::unique_ptr<LIB_SYMBOL>> symbols =
                SCH_IO_DATABASE::BuildPreviewSymbols( &m_adapter, table, false, { row }, nullptr );

        BOOST_REQUIRE_EQUAL( symbols.size(), 1u );
        return std::move( symbols[0] );
    }

    wxString               m_dir;
    LIBRARY_MANAGER        m_manager;
    SYMBOL_LIBRARY_ADAPTER m_adapter;
};


BOOST_FIXTURE_TEST_SUITE( Issue25334DatabaseAlternateUnits, ISSUE25334_FIXTURE )


BOOST_AUTO_TEST_CASE( AllUnitsOfAlternatesExist )
{
    struct CASE
    {
        std::string symbols;
        int         twoUnitsStyle;
        int         oneUnitStyle;
    };

    for( const CASE& c : { CASE{ "src:OneUnit;src:TwoUnits", 2, 1 }, CASE{ "src:TwoUnits;src:OneUnit", 1, 2 } } )
    {
        BOOST_TEST_CONTEXT( c.symbols )
        {
            std::unique_ptr<LIB_SYMBOL> part = DatabasePart( c.symbols );

            BOOST_CHECK_EQUAL( part->GetBodyStyleCount(), 2 );
            BOOST_CHECK_EQUAL( part->GetUnitCount(), 2 );
            BOOST_CHECK_EQUAL( part->GetGraphicalPins( 1, c.twoUnitsStyle ).size(), 2u );
            BOOST_CHECK_EQUAL( part->GetGraphicalPins( 2, c.twoUnitsStyle ).size(), 2u );
            BOOST_CHECK_EQUAL( part->GetGraphicalPins( 1, c.oneUnitStyle ).size(), 4u );
        }
    }
}


BOOST_AUTO_TEST_CASE( SingleUnitAlternatesStaySingleUnit )
{
    BOOST_CHECK_EQUAL( DatabasePart( "src:OneUnit;src:OneUnit" )->GetUnitCount(), 1 );
}


BOOST_AUTO_TEST_SUITE_END()
