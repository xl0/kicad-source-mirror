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
#include <board_design_settings.h>
#include <footprint.h>
#include <pcb_plot_params.h>
#include <pcb_shape.h>
#include <pcbplot.h>
#include <plotters/plotter.h>

#include <wx/filename.h>

#include <memory>
#include <regex>
#include <string>


static PCB_SHAPE* makeRect( BOARD_ITEM* aParent, PCB_LAYER_ID aLayer, const VECTOR2I& aStart, const VECTOR2I& aEnd )
{
    PCB_SHAPE* rect = new PCB_SHAPE( aParent, SHAPE_T::RECTANGLE );
    rect->SetLayer( aLayer );
    rect->SetStart( aStart );
    rect->SetEnd( aEnd );
    rect->SetWidth( 0 );
    return rect;
}


BOOST_AUTO_TEST_SUITE( PlotPdfPopupPosition )


/**
 * The footprint popups and bookmarks of a PDF must be where the footprint is drawn, also when the
 * plot is scaled (and so centered on the board), mirrored or moved to the auxiliary origin.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24453
 */
BOOST_AUTO_TEST_CASE( PopupAndBookmarkFollowScaleAndOffset )
{
    const auto mm = []( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    };

    BOARD board; // A4 landscape page, 297 x 210 mm

    // Board center is ( 50, 40 )
    board.Add( makeRect( &board, Edge_Cuts, mm( 30, 30 ), mm( 70, 50 ) ) );
    board.GetDesignSettings().SetAuxOrigin( mm( 10, 20 ) );

    // Footprint body is 4 x 2 mm, centered on ( 60, 45 )
    FOOTPRINT* fp = new FOOTPRINT( &board );
    fp->SetPosition( mm( 60, 45 ) );
    fp->SetReference( wxT( "U1" ) );
    fp->Reference().SetVisible( false );
    fp->Value().SetVisible( false );
    fp->Add( makeRect( fp, F_Fab, mm( 58, 44 ), mm( 62, 46 ) ) );
    board.Add( fp );

    struct CASE
    {
        std::string name;
        double      scale;
        bool        mirror;
        bool        auxOrigin;
        VECTOR2D    center; ///< expected center of the footprint, mm from the top left page corner
    };

    // A scaled plot has the board center in the page center ( 148.5, 105 )
    const std::vector<CASE> cases = {
        { "1:1", 1.0, false, false, { 60.0, 45.0 } },
        { "1:1, auxiliary origin", 1.0, false, true, { 50.0, 25.0 } },
        { "3:1", 3.0, false, false, { 178.5, 120.0 } },
        { "3:1, mirrored", 3.0, true, false, { 118.5, 120.0 } },
        { "1:2", 0.5, false, false, { 153.5, 107.5 } },
    };

    const double ptPerMM = 72.0 / 25.4;

    // Four corner coordinates: x1 y1 x2 y2
    const std::string num = R"((-?[0-9.]+))";
    const std::string box = num + " " + num + " " + num + " " + num + R"(\])";
    const std::regex  popupRe( R"(/Rect \[)" + box );
    const std::regex  bookmarkRe( "/FitR " + box );

    for( const CASE& c : cases )
    {
        BOOST_TEST_CONTEXT( c.name )
        {
            PCB_PLOT_PARAMS opts;
            opts.SetFormat( PLOT_FORMAT::PDF );
            opts.SetPlotFrameRef( false );
            opts.SetScale( c.scale );
            opts.SetMirror( c.mirror );
            opts.SetUseAuxOrigin( c.auxOrigin );
            opts.m_PDFFrontFPPropertyPopups = true;

            const wxString path = wxFileName::CreateTempFileName( wxT( "kicad_pdf_popup" ) );

            std::unique_ptr<PLOTTER> plotter( StartPlotBoard( &board, &opts, F_Fab, wxT( "F.Fab" ), path,
                                                              wxEmptyString, wxEmptyString ) );
            BOOST_REQUIRE( plotter );

            PlotBoardLayers( &board, plotter.get(), LSEQ( { F_Fab } ), opts );
            PlotInteractiveLayer( &board, plotter.get(), opts );
            BOOST_REQUIRE( plotter->EndPlot() );
            delete plotter->RenderSettings();

            std::string pdf;
            BOOST_REQUIRE( ReadPdfWithDecompressedStreams( path, pdf ) );
            wxRemoveFile( path );

            std::smatch popup;
            std::smatch bookmark;
            BOOST_REQUIRE( std::regex_search( pdf, popup, popupRe ) );
            BOOST_REQUIRE( std::regex_search( pdf, bookmark, bookmarkRe ) );

            const auto coord = []( const std::smatch& aMatch, int aIdx )
            {
                return std::stod( aMatch[aIdx] );
            };

            const double expectedX = c.center.x * ptPerMM;
            const double expectedY = ( 210.0 - c.center.y ) * ptPerMM; // PDF y axis goes up

            BOOST_CHECK_SMALL( ( coord( popup, 1 ) + coord( popup, 3 ) ) / 2 - expectedX, 0.2 );
            BOOST_CHECK_SMALL( ( coord( popup, 2 ) + coord( popup, 4 ) ) / 2 - expectedY, 0.2 );

            // The popup area is the footprint body, with at most a small clearance
            BOOST_CHECK_SMALL( std::abs( coord( popup, 3 ) - coord( popup, 1 ) ) - 4.0 * c.scale * ptPerMM,
                               0.6 * c.scale * ptPerMM );

            // Bookmark coordinates are whole points
            BOOST_CHECK_SMALL( ( coord( bookmark, 1 ) + coord( bookmark, 3 ) ) / 2 - expectedX, 1.2 );
            BOOST_CHECK_SMALL( ( coord( bookmark, 2 ) + coord( bookmark, 4 ) ) / 2 - expectedY, 1.2 );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
