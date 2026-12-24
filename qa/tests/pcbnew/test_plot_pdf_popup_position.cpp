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

#include <qa_utils/pdf_test_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <board.h>
#include <footprint.h>
#include <pcb_plot_params.h>
#include <pcb_shape.h>
#include <pcbplot.h>
#include <plotters/plotter.h>

#include <wx/filename.h>

#include <memory>
#include <regex>
#include <string>


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24453
 *
 * The footprint popups and bookmarks of a PDF must be where the footprint is drawn, also in a scaled plot.
 */
BOOST_AUTO_TEST_CASE( PdfPopupAndBookmarkFollowPlotScale )
{
    const auto addRect = []( BOARD_ITEM_CONTAINER& aParent, PCB_LAYER_ID aLayer, const BOX2D& aBoxMM )
    {
        PCB_SHAPE* rect = new PCB_SHAPE( &aParent, SHAPE_T::RECTANGLE );
        rect->SetLayer( aLayer );
        rect->SetStart( VECTOR2I( aBoxMM.GetOrigin() * pcbIUScale.IU_PER_MM ) );
        rect->SetEnd( VECTOR2I( aBoxMM.GetEnd() * pcbIUScale.IU_PER_MM ) );
        aParent.Add( rect );
    };

    BOARD      board; // A4 landscape page, 297 x 210 mm
    FOOTPRINT* fp = new FOOTPRINT( &board );

    // The board center is ( 50, 40 ), the footprint center is ( 60, 45 )
    addRect( board, Edge_Cuts, BOX2D( { 30, 30 }, { 40, 20 } ) );
    fp->SetPosition( VECTOR2I( pcbIUScale.mmToIU( 60 ), pcbIUScale.mmToIU( 45 ) ) );
    addRect( *fp, F_Fab, BOX2D( { 58, 44 }, { 4, 2 } ) );
    fp->Reference().SetVisible( false );
    fp->Value().SetVisible( false );
    board.Add( fp );

    PCB_PLOT_PARAMS opts;
    opts.SetFormat( PLOT_FORMAT::PDF );
    opts.SetPlotFrameRef( false );
    opts.SetScale( 3.0 );
    opts.m_PDFFrontFPPropertyPopups = true;

    const wxString           path = wxFileName::CreateTempFileName( wxT( "kicad_pdf_popup" ) );
    std::unique_ptr<PLOTTER> plotter( StartPlotBoard( &board, &opts, F_Fab, wxT( "F.Fab" ), path, wxEmptyString,
                                                      wxEmptyString ) );
    BOOST_REQUIRE( plotter );

    PlotBoardLayers( &board, plotter.get(), LSEQ( { F_Fab } ), opts );
    PlotInteractiveLayer( &board, plotter.get(), opts );
    BOOST_REQUIRE( plotter->EndPlot() );
    delete plotter->RenderSettings();

    std::string pdf;
    BOOST_REQUIRE( ReadPdfWithDecompressedStreams( path, pdf ) );
    wxRemoveFile( path );

    // The board center is plotted in the page center. The y axis of a PDF goes up.
    const double ptPerMM = 72.0 / 25.4;
    const double expectedX = ( 297.0 / 2 + 3.0 * 10 ) * ptPerMM;
    const double expectedY = ( 210.0 / 2 - 3.0 * 5 ) * ptPerMM;

    for( const std::string& key : { "/Rect", "/FitR" } )
    {
        BOOST_TEST_CONTEXT( key )
        {
            std::smatch box; // x1 y1 x2 y2
            BOOST_REQUIRE( std::regex_search( pdf, box, std::regex( key + R"( \[?(\S+) (\S+) (\S+) (\S+)\])" ) ) );

            // Bookmark coordinates are whole points
            BOOST_CHECK_SMALL( ( std::stod( box[1] ) + std::stod( box[3] ) ) / 2 - expectedX, 1.2 );
            BOOST_CHECK_SMALL( ( std::stod( box[2] ) + std::stod( box[4] ) ) / 2 - expectedY, 1.2 );
        }
    }
}
