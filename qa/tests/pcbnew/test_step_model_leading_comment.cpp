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

/*
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25610
 *
 * STEP files with a comment of several lines, or blank lines, before the "ISO-10303-21;" tag were not
 * recognized as STEP, neither by the 3D model import nor by the STEP exporter.
 */

#include <filesystem>
#include <fstream>

#include <boost/test/data/test_case.hpp>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew_utils/board_file_utils.h>
#include <qa_utils/file_utils.h>
#include <reporter.h>
#include <geometry/shape_poly_set.h>
#include <geometry/shape_segment.h>
#include <plugins/3dapi/model_import.h>

#include <exporters/step/step_pcb_model.h>


static const std::vector<std::string> leadingTexts = {
    "",
    "\n\r\n",
    "/* one line */\n",
    "/* same line */ ",
    "/***/\n/* a */ /* b\n * c */\n",

    // As in the reported file
    "/* ===============================COMMENT===============================\n"
    " * COPYRIGHT:SOME CORPORATION <https://www.example.com/>\n"
    " * CREATE DATE:2025-09-20\n"
    " * ORIGINAL\n"
    " *  FILE NAME:MODEL.stp\n"
    " *  SHA256:DC2EAEE907FEA9AE55F4EA6EBE16B025FFE40B317FEC7291412A48E4A58B4AA5\n"
    " */\n\n\n",

    // An 'S' in column 73 is the mark of an IGES file, but not in a comment
    "/*" + std::string( 70, '-' ) + "S\n*/\n",
};


BOOST_AUTO_TEST_SUITE( StepModelLeadingComment )


BOOST_DATA_TEST_CASE( LoadAndExport, boost::unit_test::data::make( leadingTexts ), leadingText )
{
    const std::filesystem::path source =
            std::filesystem::path( KI_TEST::GetPcbnewTestDataDir() ) / "step_model_colors" / "TO-252-2.step";
    const KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_qa_step_comment" );
    const wxString                 modelPath = tempDir.ChildPathStr( "model.step" );

    {
        std::ifstream in( source, std::ios::binary );
        std::ofstream out( modelPath.ToStdString(), std::ios::binary );

        BOOST_REQUIRE( in.good() );
        out << leadingText << in.rdbuf();
        BOOST_REQUIRE( out.good() );
    }

    S3D::MODEL_IMPORT_RESULT imported = S3D::ImportModel( modelPath.ToStdString() );
    BOOST_CHECK_MESSAGE( imported, "ImportModel: " << imported.GetDiagnostic() );

    NULL_REPORTER  reporter;
    STEP_PCB_MODEL model( wxT( "test" ), &reporter );

    BOOST_CHECK( model.AddComponent( wxT( "model" ), modelPath, {}, wxT( "U1" ), false, VECTOR2D( 5.0, 5.0 ), 0.0,
                                     VECTOR3D( 0.0, 0.0, 0.0 ), VECTOR3D( 0.0, 0.0, 0.0 ), VECTOR3D( 1.0, 1.0, 1.0 ),
                                     false ) );
}


/**
 * IGES is recognized by the column of the 'S', so blanks at the start of the first line must count.
 */
BOOST_AUTO_TEST_CASE( IndentedIgesStart )
{
    const KI_TEST::SCOPED_TEMP_DIR tempDir( "kicad_qa_step_comment" );
    const wxString                 modelPath = tempDir.ChildPathStr( "model.igs" );

    std::ofstream( modelPath.ToStdString(), std::ios::binary ) << std::string( 72, ' ' ) << "S      1\n";

    WX_STRING_REPORTER reporter;
    STEP_PCB_MODEL     model( wxT( "test" ), &reporter );

    model.AddComponent( wxT( "model" ), modelPath, {}, wxT( "U1" ), false, VECTOR2D( 5.0, 5.0 ), 0.0,
                        VECTOR3D( 0.0, 0.0, 0.0 ), VECTOR3D( 0.0, 0.0, 0.0 ), VECTOR3D( 1.0, 1.0, 1.0 ), false );

    // There is no shape in this file, but it has to get as far as the IGES reader
    BOOST_CHECK_MESSAGE( reporter.GetMessages().Contains( wxT( "readIGES()" ) ), reporter.GetMessages() );
}


BOOST_AUTO_TEST_SUITE_END()
