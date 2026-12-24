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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>
#include <qa_utils/file_utils.h>
#include <boost/test/unit_test.hpp>

#include <filesystem>
#include <fstream>
#include <functional>
#include <regex>
#include <set>
#include <sstream>

#include <board.h>
#include <cli/exit_codes.h>
#include <footprint.h>
#include <jobs/job_export_bom.h>
#include <jobs/job_export_pcb_3d.h>
#include <jobs/job_export_pcb_drill.h>
#include <jobs/job_export_pcb_dxf.h>
#include <jobs/job_export_pcb_gencad.h>
#include <jobs/job_export_pcb_gerber.h>
#include <jobs/job_export_pcb_gerbers.h>
#include <jobs/job_export_pcb_hyperlynx.h>
#include <jobs/job_export_pcb_idf.h>
#include <jobs/job_export_pcb_ipc2581.h>
#include <jobs/job_export_pcb_ipcd356.h>
#include <jobs/job_export_pcb_odb.h>
#include <jobs/job_export_pcb_pdf.h>
#include <jobs/job_export_pcb_pos.h>
#include <jobs/job_export_pcb_ps.h>
#include <jobs/job_export_pcb_specctra_dsn.h>
#include <jobs/job_export_pcb_stackup.h>
#include <jobs/job_export_pcb_stats.h>
#include <jobs/job_export_pcb_svg.h>
#include <jobs/job_pcb_drc.h>
#include <kiway.h>
#include <locale_io.h>
#include <pcb_shape.h>
#include <pcb_text.h>
#include <pcbnew_jobs_handler.h>
#include <pgm_base.h>
#include <project.h>
#include <reporter.h>
#include <settings/settings_manager.h>
#include <template_fieldnames.h>


// Gives the test the board that the handler keeps between jobs, which is a private member.
// Access checks do not apply to the arguments of an explicit instantiation.
static BOARD* cachedBoard( PCBNEW_JOBS_HANDLER& aHandler );

template <std::unique_ptr<BOARD> PCBNEW_JOBS_HANDLER::*Member>
struct CACHED_BOARD_ACCESS
{
    friend BOARD* cachedBoard( PCBNEW_JOBS_HANDLER& aHandler ) { return ( aHandler.*Member ).get(); }
};

template struct CACHED_BOARD_ACCESS<&PCBNEW_JOBS_HANDLER::m_cliBoard>;


// DRC asks the kiway for CvPcb and runs without it
class NO_FACE_KIWAY : public KIWAY
{
public:
    NO_FACE_KIWAY() : KIWAY( KFCTL_STANDALONE ) {}

    KIFACE* KiFACE( FACE_T aFaceId, bool doLoad = true ) override { return nullptr; }
};


/// The contents of all files below a directory, without the times in them
static std::string readTree( const std::filesystem::path& aDir )
{
    namespace fs = std::filesystem;

    std::set<fs::path> files;

    for( const fs::directory_entry& entry : fs::recursive_directory_iterator( aDir ) )
    {
        if( entry.is_regular_file() )
            files.insert( entry.path() );
    }

    std::stringstream content;

    for( const fs::path& path : files )
    {
        std::ifstream file( path, std::ios::binary );
        content << "== " << fs::relative( path, aDir ).generic_string() << "\n" << file.rdbuf();
        content.clear();
    }

    // The first form is that of IDF files, without leading zeros, the last that of ctime(), in PostScript files
    static const std::regex times( "[0-9]{4}(?:/[0-9]{1,2}){2}\\.[0-9]{1,2}(?::[0-9]{1,2}){2}"
                                   "|[0-9]{4}[-/:]?[0-9]{2}[-/:]?[0-9]{2}[ T.:]?[0-9]{2}[:.]?[0-9]{2}[:.]?[0-9]{2}"
                                   "|[0-9]{2}:[0-9]{2}:[0-9]{2} [0-9]{4}" );

    return std::regex_replace( content.str(), times, "TIME" );
}


/**
 * Seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/24373
 *
 * A job which names no variant exports the default one. Run from the project manager it works on the
 * board open in the editor, and must neither export nor change the variant shown there.
 */
BOOST_AUTO_TEST_CASE( BoardJobsWithoutVariantIgnoreTheShownOne )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    const wxString shown = wxS( "Variant A" );

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad_pcb_job_variant" ) );
    fs::path                 projectDir = tempDir.Path() / "project";
    fs::path                 outputDir = tempDir.Path() / "out";

    fs::copy( fs::path( KI_TEST::GetPcbnewTestDataDir() ) / "variant_test", projectDir );

    // The handler keeps its board between jobs only with a project open
    SETTINGS_MANAGER& manager = Pgm().GetSettingsManager();
    BOOST_REQUIRE( manager.LoadProject( FromFsPath( projectDir / "variant_test.kicad_pro" ) ) );
    PROJECT* project = &manager.Prj();

    {
        NO_FACE_KIWAY       kiway;
        PCBNEW_JOBS_HANDLER handler( &kiway );
        WX_STRING_REPORTER  reporter;
        handler.SetReporter( &reporter );

        using HANDLER_FN = int ( PCBNEW_JOBS_HANDLER::* )( JOB* );

        auto runJob =
                [&]( JOB& aJob, HANDLER_FN aRun, const std::string& aFileName ) -> std::string
                {
                    fs::remove_all( outputDir );
                    fs::create_directories( outputDir );
                    aJob.SetConfiguredOutputPath( FromFsPath( outputDir / aFileName ) );
                    reporter.Clear();

                    BOOST_REQUIRE_MESSAGE( ( handler.*aRun )( &aJob ) == CLI::EXIT_CODES::OK,
                                           reporter.GetMessages() );

                    std::string content = readTree( outputDir );
                    BOOST_REQUIRE( !content.empty() );
                    return content;
                };

        // The first job loads the board
        JOB_EXPORT_PCB_STATS statsJob;
        runJob( statsJob, &PCBNEW_JOBS_HANDLER::JobExportStats, "load.rpt" );

        BOARD* board = cachedBoard( handler );
        BOOST_REQUIRE( board );
        BOOST_REQUIRE( board->HasVariant( shown ) );

        // Let the variant change all that an export can take from it
        for( FOOTPRINT* footprint : board->Footprints() )
        {
            FOOTPRINT_VARIANT* variant = footprint->AddVariant( shown );
            BOOST_REQUIRE( variant );
            footprint->SetHeight( pcbIUScale.mmToIU( 1 ) );    // IDF exports no parts without one
            variant->SetDNP( !footprint->IsDNP() );
            variant->SetFieldValue( GetDefaultFieldName( FIELD_T::VALUE, UNTRANSLATED ), wxS( "ShownValue" ) );
            variant->SetFieldValue( GetDefaultFieldName( FIELD_T::REFERENCE, UNTRANSLATED ),
                                    wxS( "Shown" ) + footprint->GetReference() );

            PCB_FIELD* field = new PCB_FIELD( footprint, FIELD_T::USER, wxS( "Built" ) );
            field->SetText( wxS( "<${VARIANT}>" ) );
            footprint->Add( field );
        }

        BOX2I box = board->GetBoundingBox();
        box.Inflate( pcbIUScale.mmToIU( 5 ) );
        PCB_SHAPE* outline = new PCB_SHAPE( board, SHAPE_T::RECTANGLE );
        outline->SetStart( box.GetOrigin() );
        outline->SetEnd( box.GetEnd() );
        outline->SetLayer( Edge_Cuts );
        board->Add( outline );

        PCB_TEXT* text = new PCB_TEXT( board );
        text->SetText( wxS( "<${VARIANT}>" ) );
        text->SetLayer( F_Cu );
        board->Add( text );

        JOB_EXPORT_PCB_IPC2581 ipcJob;
        JOB_EXPORT_PCB_ODB     odbJob;
        odbJob.m_compressionMode = JOB_EXPORT_PCB_ODB::ODB_COMPRESSION::NONE;
        JOB_EXPORT_PCB_IDF       idfJob;
        idfJob.m_includeUnspecified = true;
        JOB_EXPORT_PCB_POS       posJob;
        posJob.m_format = JOB_EXPORT_PCB_POS::FORMAT::CSV;
        posJob.m_side = JOB_EXPORT_PCB_POS::SIDE::BOTH;
        posJob.m_singleFile = true;
        JOB_EXPORT_PCB_POS       gbrPosJob;
        gbrPosJob.m_format = JOB_EXPORT_PCB_POS::FORMAT::GERBER;
        JOB_EXPORT_PCB_DRILL     drillJob;
        drillJob.m_generateMap = true;
        drillJob.m_generateReport = true;
        JOB_EXPORT_PCB_GENCAD    gencadJob;
        JOB_EXPORT_PCB_SPECCTRA_DSN dsnJob;
        JOB_EXPORT_PCB_STACKUP   stackupJob;
        JOB_EXPORT_PCB_HYPERLYNX hypJob;
        JOB_EXPORT_PCB_IPCD356   d356Job;
        JOB_PCB_DRC              drcJob;
        drcJob.m_parity = false;
        drcJob.m_exitCodeViolations = false;
        JOB_EXPORT_PCB_3D        vrmlJob;
        vrmlJob.m_format = JOB_EXPORT_PCB_3D::FORMAT::VRML;
        JOB_EXPORT_PCB_PDF       pdfJob;
        pdfJob.m_plotLayerSequence = LSEQ( { F_Cu, F_SilkS } );
        pdfJob.m_plotDrawingSheet = true;
        JOB_EXPORT_PCB_PS        psJob;
        psJob.m_plotLayerSequence = LSEQ( { F_Cu, F_SilkS } );
        JOB_EXPORT_PCB_SVG       svgJob;
        svgJob.m_plotLayerSequence = LSEQ( { F_Cu, F_SilkS } );
        JOB_EXPORT_PCB_DXF       dxfJob;
        dxfJob.m_plotLayerSequence = LSEQ( { F_Cu, F_SilkS } );
        JOB_EXPORT_PCB_GERBERS   gerbersJob;
        gerbersJob.m_plotLayerSequence = LSEQ( { F_Cu, F_SilkS } );
        JOB_EXPORT_BOM           bomJob;
        bomJob.m_fieldsOrdered = { wxS( "Reference" ), wxS( "Value" ), wxS( "Built" ) };

        // "all" selects the default variant too
        JOB_EXPORT_BOM           bomAllJob;
        bomAllJob.m_fieldsOrdered = bomJob.m_fieldsOrdered;
        bomAllJob.m_variantNames = { wxS( "all" ) };

        std::vector<std::tuple<JOB*, HANDLER_FN, std::string>> cases = {
            { &ipcJob, &PCBNEW_JOBS_HANDLER::JobExportIpc2581, "out.xml" },
            { &odbJob, &PCBNEW_JOBS_HANDLER::JobExportOdb, "odb/" },
            { &idfJob, &PCBNEW_JOBS_HANDLER::JobExportIdf, "out.emn" },
            { &posJob, &PCBNEW_JOBS_HANDLER::JobExportPos, "pos.csv" },
            { &gbrPosJob, &PCBNEW_JOBS_HANDLER::JobExportPos, "pos.gbr" },
            { &drillJob, &PCBNEW_JOBS_HANDLER::JobExportDrill, "drill/" },
            { &gencadJob, &PCBNEW_JOBS_HANDLER::JobExportGencad, "out.cad" },
            { &dsnJob, &PCBNEW_JOBS_HANDLER::JobExportSpecctraDsn, "out.dsn" },
            { &statsJob, &PCBNEW_JOBS_HANDLER::JobExportStats, "stats.rpt" },
            { &stackupJob, &PCBNEW_JOBS_HANDLER::JobExportStackup, "stackup.csv" },
            { &hypJob, &PCBNEW_JOBS_HANDLER::JobExportHyperlynx, "out.hyp" },
            { &d356Job, &PCBNEW_JOBS_HANDLER::JobExportIpcD356, "out.d356" },
            { &drcJob, &PCBNEW_JOBS_HANDLER::JobExportDrc, "drc.rpt" },
            { &vrmlJob, &PCBNEW_JOBS_HANDLER::JobExportStep, "out.wrl" },
            { &pdfJob, &PCBNEW_JOBS_HANDLER::JobExportPdf, "out.pdf" },
            { &psJob, &PCBNEW_JOBS_HANDLER::JobExportPs, "out.ps" },
            { &svgJob, &PCBNEW_JOBS_HANDLER::JobExportSvg, "out.svg" },
            { &dxfJob, &PCBNEW_JOBS_HANDLER::JobExportDxf, "out.dxf" },
            { &gerbersJob, &PCBNEW_JOBS_HANDLER::JobExportGerbers, "gerbers/" },
            { &bomJob, &PCBNEW_JOBS_HANDLER::JobExportBom, "bom.csv" },
            { &bomAllJob, &PCBNEW_JOBS_HANDLER::JobExportBom, "bom-all.csv" },
        };

        for( auto& [job, run, name] : cases )
        {
            BOOST_TEST_CONTEXT( name )
            {
                board->SetCurrentVariant( wxEmptyString );
                std::string expected = runJob( *job, run, name );

                board->SetCurrentVariant( shown );
                BOOST_CHECK( runJob( *job, run, name ) == expected );
                BOOST_CHECK_EQUAL( board->GetCurrentVariant(), shown );
            }

            BOOST_REQUIRE_EQUAL( cachedBoard( handler ), board );
        }

        // The outputs do depend on the variant
        ipcJob.m_variantNames = { shown };
        BOOST_CHECK( runJob( ipcJob, &PCBNEW_JOBS_HANDLER::JobExportIpc2581, "out.xml" ).find( "ShownValue" )
                     != std::string::npos );
        odbJob.m_variantNames = { shown };
        BOOST_CHECK( runJob( odbJob, &PCBNEW_JOBS_HANDLER::JobExportOdb, "odb/" ).find( "ShownValue" )
                     != std::string::npos );

        handler.ClearCachedBoard();
    }

    manager.UnloadProject( project, false );
}
