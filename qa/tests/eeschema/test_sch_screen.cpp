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
#include <sch_sheet_pin.h>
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
 * Changing the type of a label must only reverse it where the wire calls for it.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26251
 */
BOOST_AUTO_TEST_CASE( ConvertedLabelOrientation )
{
    struct CASE
    {
        std::string name;
        int         wireStart; ///< mils from the label, positive in the direction of the text
        int         wireEnd;
        bool        reverseToGlobal;
        bool        reverseToLocal;
    };

    const std::vector<CASE> cases = {
        { "text off a stub", 0, -50, false, false },
        { "text off a long wire", 0, -1000, false, true },
        { "text on a stub", 0, 50, true, false },
        { "text on a long wire", 1000, 0, true, false },
        { "label within a wire", -1000, 1000, false, false }
    };

    auto check =
            [&]( SPIN_STYLE aSpin, SPIN_STYLE aReversed, const VECTOR2I& aTextDir )
            {
                for( const CASE& c : cases )
                {
                    BOOST_TEST_CONTEXT( c.name << ", orientation " << aSpin )
                    {
                        SCH_SCREEN screen( m_schematic.get() );
                        SCH_LINE*  wire = new SCH_LINE( aTextDir * schIUScale.MilsToIU( c.wireStart ), LAYER_WIRE );

                        wire->SetEndPoint( aTextDir * schIUScale.MilsToIU( c.wireEnd ) );
                        screen.Append( wire );

                        SCH_LABEL       local( VECTOR2I( 0, 0 ), wxT( "IOX_CS2" ) );
                        SCH_GLOBALLABEL global( VECTOR2I( 0, 0 ), wxT( "IOX_CS2" ) );

                        local.SetSpinStyle( aSpin );
                        global.SetSpinStyle( aSpin );

                        BOOST_CHECK_EQUAL( screen.GetConvertedLabelOrientation( local, SCH_GLOBAL_LABEL_T ),
                                           c.reverseToGlobal ? aReversed : aSpin );
                        BOOST_CHECK_EQUAL( screen.GetConvertedLabelOrientation( global, SCH_LABEL_T ),
                                           c.reverseToLocal ? aReversed : aSpin );
                    }
                }
            };

    check( SPIN_STYLE::LEFT, SPIN_STYLE::RIGHT, VECTOR2I( -1, 0 ) );
    check( SPIN_STYLE::UP, SPIN_STYLE::BOTTOM, VECTOR2I( 0, -1 ) );

    // On a pin, a label whose text lies on the wire must not be thrown onto the sheet
    const int  mm = schIUScale.mmToIU( 1 );
    SCH_SCREEN screen( m_schematic.get() );
    SCH_LINE*  wire = new SCH_LINE( VECTOR2I( 0, 0 ), LAYER_WIRE );
    SCH_SHEET* sheet = new SCH_SHEET( m_schematic.get(), VECTOR2I( 0, -10 * mm ), VECTOR2I( 20 * mm, 20 * mm ) );

    wire->SetEndPoint( VECTOR2I( -20 * mm, 0 ) );
    sheet->AddPin( new SCH_SHEET_PIN( sheet, VECTOR2I( 0, 0 ), wxT( "PIN" ) ) );
    screen.Append( wire );
    screen.Append( sheet );

    SCH_LABEL label( VECTOR2I( 0, 0 ), wxT( "IOX_CS2" ) );
    label.SetSpinStyle( SPIN_STYLE::LEFT );

    BOOST_CHECK_EQUAL( screen.GetConvertedLabelOrientation( label, SCH_GLOBAL_LABEL_T ), SPIN_STYLE::LEFT );
}


BOOST_AUTO_TEST_SUITE_END()
