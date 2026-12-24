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
 * @file
 * Test suite for SCH_SCREEN
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include "eeschema_test_utils.h"

#include <schematic.h>
#include <sch_bitmap.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_plotter.h>
#include <sch_render_settings.h>
#include <sch_sheet.h>
#include <wildcards_and_files_ext.h>

// Code under test
#include <sch_screen.h>

#include <qa_utils/file_utils.h>
#include <qa_utils/uuid_test_utils.h>
#include <qa_utils/wx_utils/wx_assert.h>

#include <wx/image.h>

#include <string>

class TEST_SCH_SCREEN_FIXTURE : public KI_TEST::SCHEMATIC_TEST_FIXTURE
{
protected:
    wxFileName SchematicQAPath( const wxString& aRelativePath ) override;
};


wxFileName TEST_SCH_SCREEN_FIXTURE::SchematicQAPath( const wxString& aRelativePath )
{
    wxFileName fn( KI_TEST::GetEeschemaTestDataDir() );

    wxString path = fn.GetFullPath();
    path += aRelativePath + wxT( "." ) + FILEEXT::KiCadSchematicFileExtension;

    return wxFileName( path );
}


/**
 * Declare the test suite
 */
BOOST_FIXTURE_TEST_SUITE( SchScreen, TEST_SCH_SCREEN_FIXTURE )


/**
 * Test SCH_SCREEN::InProjectPath().
 */
BOOST_AUTO_TEST_CASE( TestInProjectPath )
{
    LoadSchematic( SchematicQAPath( "schematic_object_tests/not_shared_by_multiple_projects/"
                                    "not_shared_by_multiple_projects" ) );

    SCH_SCREEN testScreen( m_schematic.get() );
    wxFileName testFn( m_schematic->RootScreen()->GetFileName() );

    // File is in same folder as project.
    testFn.SetName( "test" );
    testScreen.SetFileName( testFn.GetFullPath() );
    BOOST_CHECK( testScreen.InProjectPath() );

    // File is in a sub-folder inside project.
    testFn.AppendDir( "sch" );
    testScreen.SetFileName( testFn.GetFullPath() );
    BOOST_CHECK( testScreen.InProjectPath() );

    // File is one folder below poject folder.
    testFn.RemoveLastDir();
    testFn.RemoveLastDir();
    testScreen.SetFileName( testFn.GetFullPath() );
    BOOST_CHECK( !testScreen.InProjectPath() );

    // File is in a completely different path with the same folder depth.
    testFn.SetPath( "/home/foo/kicad" );

    wxFileName projectFn( m_schematic->Project().GetProjectFullName() );

    // Just in case someone has a build path with no subfolders.
    BOOST_CHECK( testFn.GetDirCount() < projectFn.GetDirCount() );

    int subDirCount = 1;

    while( projectFn.GetDirCount() != testFn.GetDirCount() )
    {
        testFn.AppendDir( wxString::Format( wxS( "subdir%d" ), subDirCount ) );
        subDirCount += 1;
    }

    testScreen.SetFileName( testFn.GetFullPath() );
    BOOST_CHECK( !testScreen.InProjectPath() );
}


/**
 * Test SCH_SCREEN::HasInstanceDataFromOtherProjects().
 */
BOOST_AUTO_TEST_CASE( TestSharedByMultipleProjects )
{
    LoadSchematic( SchematicQAPath( "schematic_object_tests/not_shared_by_multiple_projects/"
                                    "not_shared_by_multiple_projects" ) );

    const SCH_SCREEN* rootScreen = m_schematic->RootScreen();
    BOOST_CHECK( !rootScreen->HasInstanceDataFromOtherProjects() );
    BOOST_CHECK( rootScreen->InProjectPath() );
}


/**
 * Test that SCH_SCREEN::Plot() stacks images the way the canvas does.
 *
 * Images used to be plotted before every background fill, so an opaque sheet background
 * buried them. https://gitlab.com/kicad/code/kicad/-/issues/25463
 */
BOOST_AUTO_TEST_CASE( TestPlotImageAboveSheetBackground )
{
    SCHEMATIC   schematic( nullptr );
    SCH_SHEET*  root = new SCH_SHEET( &schematic );
    SCH_SCREEN* screen = new SCH_SCREEN( &schematic );

    root->SetScreen( screen );
    schematic.SetTopLevelSheets( { root } );

    SCH_SHEET* sheet = new SCH_SHEET( &schematic );

    sheet->SetSize( VECTOR2I( schIUScale.mmToIU( 50 ), schIUScale.mmToIU( 30 ) ) );
    sheet->SetBackgroundColor( KIGFX::COLOR4D( 1.0, 1.0, 0.0, 1.0 ) );
    screen->Append( sheet );

    SCH_BITMAP* image = new SCH_BITMAP( VECTOR2I( schIUScale.mmToIU( 25 ), schIUScale.mmToIU( 15 ) ) );

    image->GetReferenceImage().SetImage( wxImage( 16, 16 ) );
    screen->Append( image );

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "sch_screen_plot" ) );
    SCH_RENDER_SETTINGS      renderSettings;
    SCH_PLOT_OPTS            opts;

    opts.m_plotAll = false;
    opts.m_plotDrawingSheet = false;
    opts.m_outputDirectory = tempDir.PathStr();

    SCH_PLOTTER plotter( &schematic );
    plotter.Plot( PLOT_FORMAT::SVG, opts, &renderSettings, nullptr );

    BOOST_REQUIRE_EQUAL( plotter.GetOutputFilePaths().size(), 1u );

    std::string svg = KI_TEST::LoadStringData( plotter.GetOutputFilePaths()[0] );

    // emitSetRGBColor() writes the sheet's yellow background as six upper case hex digits
    size_t fill = svg.find( "fill:#FFFF00" );
    size_t bitmap = svg.find( "<image " );

    BOOST_REQUIRE( fill != std::string::npos );
    BOOST_REQUIRE( bitmap != std::string::npos );

    BOOST_CHECK_MESSAGE( bitmap > fill, "image is plotted under the sheet background fill" );
}


/**
 * "Change to Global Label" etc. must only reverse a label whose text would otherwise end up on its wire
 * (or, for a local label, off it).
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26251
 */
BOOST_AUTO_TEST_CASE( ConvertedLabelOrientation )
{
    const VECTOR2I pos( schIUScale.MilsToIU( 3000 ), schIUScale.MilsToIU( 3000 ) );
    const int      stub = schIUScale.MilsToIU( 50 );
    const int      run = schIUScale.MilsToIU( 1000 );

    const std::vector<std::pair<SPIN_STYLE::SPIN, VECTOR2I>> directions = {
        { SPIN_STYLE::LEFT, VECTOR2I( -1, 0 ) },
        { SPIN_STYLE::UP, VECTOR2I( 0, -1 ) },
        { SPIN_STYLE::RIGHT, VECTOR2I( 1, 0 ) },
        { SPIN_STYLE::BOTTOM, VECTOR2I( 0, 1 ) }
    };

    struct CASE
    {
        std::string      name;
        std::vector<int> wirePoints; ///< distances from the label, positive in the direction of the text
        bool             reverseToHanging;
        bool             reverseToLocal;
    };

    const std::vector<CASE> cases = {
        { "no wire", {}, false, false },
        { "text off a stub", { 0, -stub }, false, false },
        { "text off a long wire", { 0, -run }, false, true },
        { "text off a long wire in two parts", { 0, -stub, -run }, false, true },
        { "text on a stub", { 0, stub }, true, false },
        { "text on a long wire", { run, 0 }, true, false },
        { "label within a wire", { -run, run }, false, false },
        { "label between two wires", { -run, 0, run }, false, false }
    };

    for( const auto& [spin, dir] : directions )
    {
        SPIN_STYLE reversed = SPIN_STYLE( spin ).MirrorX().MirrorY();

        for( const CASE& c : cases )
        {
            SCH_SCREEN screen( m_schematic.get() );

            for( size_t i = 1; i < c.wirePoints.size(); ++i )
            {
                SCH_LINE* wire = new SCH_LINE( pos + dir * c.wirePoints[i - 1], LAYER_WIRE );
                wire->SetEndPoint( pos + dir * c.wirePoints[i] );
                screen.Append( wire );
            }

            SCH_LABEL       local( pos, wxT( "IOX_CS2" ) );
            SCH_GLOBALLABEL global( pos, wxT( "IOX_CS2" ) );
            SCH_HIERLABEL   hier( pos, wxT( "IOX_CS2" ) );

            for( SCH_LABEL_BASE* label : std::vector<SCH_LABEL_BASE*>{ &local, &global, &hier } )
                label->SetSpinStyle( spin );

            BOOST_TEST_CONTEXT( c.name << ", orientation " << static_cast<int>( spin ) )
            {
                auto check =
                        [&]( const SCH_LABEL_BASE& aLabel, KICAD_T aNewType, bool aReverse )
                        {
                            SPIN_STYLE result = screen.GetConvertedLabelOrientation( aLabel, aNewType );
                            SPIN_STYLE expected = aReverse ? reversed : SPIN_STYLE( spin );

                            BOOST_CHECK_EQUAL( static_cast<int>( result ), static_cast<int>( expected ) );
                        };

                check( local, SCH_GLOBAL_LABEL_T, c.reverseToHanging );
                check( local, SCH_HIER_LABEL_T, c.reverseToHanging );
                check( global, SCH_LABEL_T, c.reverseToLocal );
                check( hier, SCH_LABEL_T, c.reverseToLocal );
                check( global, SCH_HIER_LABEL_T, false );
            }
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
