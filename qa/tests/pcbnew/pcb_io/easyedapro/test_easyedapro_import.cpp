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
 * @file test_easyedapro_import.cpp
 * Test suite for import of EasyEDA Pro footprints
 */

#include <pcbnew_utils/board_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>
#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew/pcb_io/easyedapro/pcb_io_easyedapro.h>

#include <board.h>
#include <board_design_settings.h>
#include <footprint.h>
#include <pad.h>
#include <zone.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>


struct EASYEDAPRO_IMPORT_FIXTURE
{
    EASYEDAPRO_IMPORT_FIXTURE() {}

    PCB_IO_EASYEDAPRO plugin;
};


BOOST_FIXTURE_TEST_SUITE( EasyedaproImport, EASYEDAPRO_IMPORT_FIXTURE )


/**
 * Test importing a footprint with POLYGON-shaped pads (issue #20348)
 * EasyEDA Pro uses POLYGON shape type for complex custom pad shapes,
 * which was previously not handled.
 */
BOOST_AUTO_TEST_CASE( PolygonPadImport )
{
    std::string dataPath = KI_TEST::GetPcbnewTestDataDir()
                           + "plugins/easyedapro/PDFN-8_L3.2-W3.1-P0.65-LS3.4-BL-EP2.efoo";

    wxString                   fpName = wxS( "PDFN-8_L3.2-W3.1-P0.65-LS3.4-BL-EP2" );
    std::unique_ptr<FOOTPRINT> fp = plugin.FootprintLoad( dataPath, fpName, false, nullptr );

    BOOST_REQUIRE( fp );

    // The footprint should have 10 pads: 8 numbered pads plus 2 polygon-shaped pads (9 and 10)
    BOOST_CHECK_EQUAL( fp->Pads().size(), 10 );

    // Find the polygon pads (pads 9 and 10 in the test file)
    PAD* pad9 = fp->FindPadByNumber( "9" );
    PAD* pad10 = fp->FindPadByNumber( "10" );

    BOOST_REQUIRE( pad9 );
    BOOST_REQUIRE( pad10 );

    // These pads should be custom shape (POLYGON in EasyEDA Pro becomes CUSTOM in KiCad)
    BOOST_CHECK_EQUAL( static_cast<int>( pad9->GetShape( PADSTACK::ALL_LAYERS ) ),
                       static_cast<int>( PAD_SHAPE::CUSTOM ) );
    BOOST_CHECK_EQUAL( static_cast<int>( pad10->GetShape( PADSTACK::ALL_LAYERS ) ),
                       static_cast<int>( PAD_SHAPE::CUSTOM ) );

    // Check that primitives were added to the custom pads
    BOOST_CHECK( !pad9->GetPrimitives( PADSTACK::ALL_LAYERS ).empty() );
    BOOST_CHECK( !pad10->GetPrimitives( PADSTACK::ALL_LAYERS ).empty() );
}


// https://gitlab.com/kicad/code/kicad/-/issues/26104
// The board editor infers the edge clearance from the outline width unless the importer flags it as loaded
BOOST_AUTO_TEST_CASE( CopperEdgeClearanceIsFlaggedAsLoaded )
{
    std::string dataPath =
            KI_TEST::GetPcbnewTestDataDir() + "plugins/easyedapro/ProProject_Yuzuki Chameleon_2023-09-02.epro";

    std::map<std::string, UTF8> properties;
    properties["pcb_id"] = "016b867edb3447848ce8f002a762bc59";

    std::unique_ptr<BOARD> board = plugin.LoadBoard( dataPath, &properties );

    BOOST_REQUIRE( board );

    for( FOOTPRINT* definition : plugin.GetImportedCachedLibraryFootprints() )
        delete definition;

    // Smallest clearance to the board outline in the file is 3.5 mil; the importer rounds sizes
    BOOST_CHECK_EQUAL( board->GetDesignSettings().m_CopperEdgeClearance, pcbIUScale.mmToIU( 0.089 ) );
    BOOST_CHECK( board->m_LegacyCopperEdgeClearanceLoaded );
}


/**
 * Blank lines in a footprint file, such as one left by a trailing newline, must be ignored.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25817
 */
BOOST_AUTO_TEST_CASE( FootprintWithBlankLines )
{
    const std::string attr = R"(["ATTR","e1",0,"",3,null,null,"Footprint","TEST",0,0,"default",45,6,0,0,3,0,0,0,0,0])";
    const std::string pad = R"(["PAD","e2",0,"",1,"1",0,0,0,null,["RECT",22,22],[],0,0,0,1,0,2,2,0,0,0])";

    const std::map<std::string, std::string> cases = {
        { "no blank lines", attr + "\n" + pad },
        { "trailing newline", attr + "\n" + pad + "\n" },
        { "trailing CRLF", attr + "\r\n" + pad + "\r\n" },
        { "leading and inner blank lines", "\n" + attr + "\n\n" + pad },
    };

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "easyedapro_blank_lines" ) );
    std::filesystem::path    path = tempDir.Path() / "test.efoo";

    for( const auto& [name, content] : cases )
    {
        BOOST_TEST_CONTEXT( name )
        {
            std::ofstream( path, std::ios::binary ) << content;

            std::unique_ptr<FOOTPRINT> fp;
            BOOST_CHECK_NO_THROW( fp = plugin.FootprintLoad( path.string(), wxS( "TEST" ), false, nullptr ) );

            BOOST_CHECK( fp && fp->Pads().size() == 1 );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
