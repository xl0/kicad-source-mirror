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

#include <boost/test/unit_test.hpp>

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <cli/exit_codes.h>
#include <eeschema_jobs_handler.h>
#include <jobs/job_export_bom.h>
#include <jobs/job_export_sch_netlist.h>
#include <jobs/job_export_sch_plot.h>
#include <jobs/job_export_sch_pythonbom.h>
#include <jobs/job_sch_erc.h>
#include <kiway.h>
#include <locale_io.h>
#include <pgm_base.h>
#include <project.h>
#include <reporter.h>
#include <sch_reference_list.h>
#include <sch_symbol.h>
#include <sch_screen.h>
#include <sch_text.h>
#include <schematic.h>
#include <settings/settings_manager.h>

#include <wx/filename.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <set>


// A schematic PDF job whose output is a folder names the file after the schematic
BOOST_AUTO_TEST_CASE( SchPlotJobOutputFolderGetsDefaultName )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    KI_TEST::SCOPED_TEMP_DIR outputDir( wxS( "kicad_sch_plot_folder" ) );

    fs::path schematic = fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "issue24217" / "issue24217.kicad_sch";

    JOB_EXPORT_SCH_PLOT_PDF job;
    job.m_filename = FromFsPath( schematic );

    // A path such as ${KIPRJMOD}/ resolves to a folder with a trailing separator
    job.SetConfiguredOutputPath( outputDir.PathStr() + wxFileName::GetPathSeparator() );

    EESCHEMA_JOBS_HANDLER handler( nullptr );
    WX_STRING_REPORTER    reporter;
    handler.SetReporter( &reporter );

    BOOST_CHECK_EQUAL( handler.JobExportPlot( &job ), CLI::EXIT_CODES::OK );
    BOOST_CHECK( fs::is_regular_file( outputDir.Path() / "issue24217.pdf" ) );
}


// ERC asks the kiway for CvPcb and runs without it
class NO_FACE_KIWAY : public KIWAY
{
public:
    NO_FACE_KIWAY() : KIWAY( KFCTL_STANDALONE ) {}

    KIFACE* KiFACE( FACE_T aFaceId, bool doLoad = true ) override { return nullptr; }
};


// Netlist, BOM and ERC jobs whose output is a folder also get their default file name
BOOST_AUTO_TEST_CASE( SchJobsOutputFolderGetDefaultName )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    KI_TEST::SCOPED_TEMP_DIR outputDir( wxS( "kicad_sch_job_folder" ) );

    fs::path schematic = fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "issue24217" / "issue24217.kicad_sch";
    wxString schPath = FromFsPath( schematic );
    wxString folder = outputDir.PathStr() + wxFileName::GetPathSeparator();

    JOB_EXPORT_SCH_NETLIST   netJob;
    JOB_EXPORT_BOM           bomJob;
    JOB_EXPORT_SCH_PYTHONBOM pyBomJob;
    JOB_SCH_ERC              ercJob;

    netJob.m_filename = schPath;
    bomJob.m_filename = schPath;
    pyBomJob.m_filename = schPath;
    ercJob.m_filename = schPath;
    ercJob.m_exitCodeViolations = false;

    NO_FACE_KIWAY         kiway;
    EESCHEMA_JOBS_HANDLER handler( &kiway );
    WX_STRING_REPORTER    reporter;
    handler.SetReporter( &reporter );

    using HANDLER_FN = int ( EESCHEMA_JOBS_HANDLER::* )( JOB* );

    std::vector<std::tuple<JOB*, HANDLER_FN, std::string>> cases = {
        { &netJob, &EESCHEMA_JOBS_HANDLER::JobExportNetlist, "issue24217.net" },
        { &bomJob, &EESCHEMA_JOBS_HANDLER::JobExportBom, "issue24217.csv" },
        { &pyBomJob, &EESCHEMA_JOBS_HANDLER::JobExportPythonBom, "issue24217-bom.xml" },
        { &ercJob, &EESCHEMA_JOBS_HANDLER::JobSchErc, "issue24217-erc.rpt" }
    };

    for( auto& [job, run, expected] : cases )
    {
        BOOST_TEST_CONTEXT( expected )
        {
            job->SetConfiguredOutputPath( folder );

            BOOST_CHECK_EQUAL( ( handler.*run )( job ), CLI::EXIT_CODES::OK );
            BOOST_CHECK_MESSAGE( fs::is_regular_file( outputDir.Path() / expected ), reporter.GetMessages() );
        }
    }
}


// Running a jobset job with no output path must not store the default name in the job
BOOST_AUTO_TEST_CASE( SchJobsRunKeepEmptyOutputPath )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    KI_TEST::SCOPED_TEMP_DIR outputDir( wxS( "kicad_sch_job_empty" ) );

    fs::path schematic = fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "issue24217" / "issue24217.kicad_sch";
    wxString schPath = FromFsPath( schematic );

    JOB_EXPORT_SCH_PLOT_PDF  plotJob;
    JOB_EXPORT_SCH_NETLIST   netJob;
    JOB_EXPORT_BOM           bomJob;
    JOB_EXPORT_SCH_PYTHONBOM pyBomJob;

    plotJob.m_filename = schPath;
    netJob.m_filename = schPath;
    bomJob.m_filename = schPath;
    pyBomJob.m_filename = schPath;

    EESCHEMA_JOBS_HANDLER handler( nullptr );
    WX_STRING_REPORTER    reporter;
    handler.SetReporter( &reporter );

    using HANDLER_FN = int ( EESCHEMA_JOBS_HANDLER::* )( JOB* );

    std::vector<std::tuple<JOB*, HANDLER_FN, std::string>> cases = {
        { &plotJob, &EESCHEMA_JOBS_HANDLER::JobExportPlot, "issue24217.pdf" },
        { &netJob, &EESCHEMA_JOBS_HANDLER::JobExportNetlist, "issue24217.net" },
        { &bomJob, &EESCHEMA_JOBS_HANDLER::JobExportBom, "issue24217.csv" },
        { &pyBomJob, &EESCHEMA_JOBS_HANDLER::JobExportPythonBom, "issue24217-bom.xml" }
    };

    for( auto& [job, run, expected] : cases )
    {
        BOOST_TEST_CONTEXT( expected )
        {
            job->SetTempOutputDirectory( outputDir.PathStr() );

            BOOST_CHECK_EQUAL( ( handler.*run )( job ), CLI::EXIT_CODES::OK );
            BOOST_CHECK_MESSAGE( fs::is_regular_file( outputDir.Path() / expected ), reporter.GetMessages() );
            BOOST_CHECK( job->GetConfiguredOutputPath().IsEmpty() );
        }
    }

    // A default name carrying ${VARIANT} still splits the BOM per variant
    fs::path variantsDir = outputDir.Path() / "variants";
    fs::copy( fs::path( KI_TEST::GetTestDataRootDir() ) / "eeschema" / "variants", variantsDir );
    fs::rename( variantsDir / "variants.kicad_sch", variantsDir / "variants-${VARIANT}.kicad_sch" );

    JOB_EXPORT_BOM variantBomJob;
    variantBomJob.m_filename = FromFsPath( variantsDir / "variants-${VARIANT}.kicad_sch" );
    variantBomJob.m_variantNames = { wxS( "Variant 1" ), wxS( "Variant2" ) };
    variantBomJob.SetTempOutputDirectory( outputDir.PathStr() );

    handler.ClearCachedSchematic();

    BOOST_CHECK_EQUAL( handler.JobExportBom( &variantBomJob ), CLI::EXIT_CODES::OK );
    BOOST_CHECK( fs::is_regular_file( outputDir.Path() / "variants-Variant 1.csv" ) );
    BOOST_CHECK( fs::is_regular_file( outputDir.Path() / "variants-Variant2.csv" ) );
}


// Gives the test the schematic that the handler keeps between jobs, which is a private member.
// Access checks do not apply to the arguments of an explicit instantiation.
static SCHEMATIC* cachedSchematic( EESCHEMA_JOBS_HANDLER& aHandler );

template <SCHEMATIC* EESCHEMA_JOBS_HANDLER::*Member>
struct CACHED_SCHEMATIC_ACCESS
{
    friend SCHEMATIC* cachedSchematic( EESCHEMA_JOBS_HANDLER& aHandler ) { return aHandler.*Member; }
};

template struct CACHED_SCHEMATIC_ACCESS<&EESCHEMA_JOBS_HANDLER::m_cliSchematic>;


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24373
 *
 * A netlist or BOM job for the default variant names none. Run from the project manager it works on
 * the schematic open in the editor, and must neither export nor change the variant shown there.
 * The same goes for plots, and for ERC and Python BOM jobs, which have no variant setting.
 */
BOOST_AUTO_TEST_CASE( SchJobsForDefaultVariantIgnoreTheShownOne )
{
    LOCALE_IO dummy;

    namespace fs = std::filesystem;

    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad_sch_job_variant" ) );
    fs::path                 projectDir = tempDir.Path() / "variants";

    fs::copy( fs::path( KI_TEST::GetTestDataRootDir() ) / "cli" / "variants", projectDir );

    // The handler keeps its schematic between jobs only with a project open
    SETTINGS_MANAGER& manager = Pgm().GetSettingsManager();
    BOOST_REQUIRE( manager.LoadProject( FromFsPath( projectDir / "variants.kicad_pro" ) ) );
    PROJECT* project = &manager.Prj();

    {
        NO_FACE_KIWAY         kiway;
        EESCHEMA_JOBS_HANDLER handler( &kiway );
        WX_STRING_REPORTER    reporter;
        handler.SetReporter( &reporter );

        using HANDLER_FN = int ( EESCHEMA_JOBS_HANDLER::* )( JOB* );

        auto runJob =
                [&]( JOB& aJob, HANDLER_FN aRun, const std::string& aFileName ) -> std::multiset<std::string>
                {
                    fs::path output = tempDir.Path() / aFileName;
                    aJob.SetConfiguredOutputPath( FromFsPath( output ) );

                    BOOST_REQUIRE_MESSAGE( ( handler.*aRun )( &aJob ) == CLI::EXIT_CODES::OK,
                                           reporter.GetMessages() );

                    // A second plot draws the items in another order, and reports hold the time they were made
                    std::ifstream              file( output );
                    std::multiset<std::string> lines;
                    static const std::regex    time( "[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}" );

                    for( std::string line; std::getline( file, line ); )
                        lines.insert( std::regex_replace( line, time, "TIME" ) );

                    BOOST_REQUIRE( !lines.empty() );
                    return lines;
                };

        JOB_EXPORT_SCH_NETLIST netJob;
        netJob.format = JOB_EXPORT_SCH_NETLIST::FORMAT::SPICE;

        JOB_EXPORT_SCH_NETLIST netVariantJob;
        netVariantJob.format = JOB_EXPORT_SCH_NETLIST::FORMAT::SPICE;
        netVariantJob.m_variantNames = { wxS( "Variant2" ) };

        JOB_EXPORT_BOM bomJob;
        bomJob.m_fieldsOrdered = { wxS( "Reference" ), wxS( "Shown" ) };

        JOB_EXPORT_BOM bomVariantJob;
        bomVariantJob.m_fieldsOrdered = bomJob.m_fieldsOrdered;
        bomVariantJob.m_variantNames = { wxS( "Variant2" ) };

        JOB_EXPORT_SCH_PLOT_DXF plotJob( false );
        JOB_EXPORT_SCH_PLOT_DXF plotVariantJob( false );
        plotVariantJob.m_variant = wxS( "Variant2" );

        JOB_EXPORT_SCH_PYTHONBOM pyBomJob;
        JOB_SCH_ERC              ercJob;
        ercJob.m_exitCodeViolations = false;

        // The first job loads the schematic
        runJob( netJob, &EESCHEMA_JOBS_HANDLER::JobExportNetlist, "load.cir" );

        SCHEMATIC* schematic = cachedSchematic( handler );
        BOOST_REQUIRE( schematic );
        BOOST_REQUIRE( schematic->HasVariant( wxS( "Variant2" ) ) );

        // The BOM takes field values from the variant of the job. Only text variables in them
        // depend on the current variant of the schematic.
        SCH_REFERENCE_LIST references;
        schematic->Hierarchy().GetSymbols( references, SYMBOL_FILTER_NON_POWER );
        BOOST_REQUIRE( references.GetCount() > 0 );

        SCH_SYMBOL* symbol = references[0].GetSymbol();
        SCH_FIELD   field( symbol, FIELD_T::USER, wxS( "Shown" ) );
        field.SetText( wxS( "<${VARIANT}>" ) );
        symbol->AddField( field );

        // ERC reports this text
        SCH_TEXT* text = new SCH_TEXT( VECTOR2I( 0, 0 ), wxS( "${ERC_WARNING marked} <${VARIANT}>" ) );
        schematic->RootScreen()->Append( text );

        // "all" selects the default variant too
        JOB_EXPORT_SCH_NETLIST netAllJob;
        netAllJob.format = JOB_EXPORT_SCH_NETLIST::FORMAT::SPICE;
        netAllJob.m_variantNames = { wxS( "all" ) };

        JOB_EXPORT_BOM bomAllJob;
        bomAllJob.m_fieldsOrdered = bomJob.m_fieldsOrdered;
        bomAllJob.m_variantNames = { wxS( "all" ) };

        std::vector<std::tuple<JOB*, JOB*, HANDLER_FN, std::string>> cases = {
            { &netAllJob, &netVariantJob, &EESCHEMA_JOBS_HANDLER::JobExportNetlist, "netlist-all" },
            { &bomAllJob, &bomVariantJob, &EESCHEMA_JOBS_HANDLER::JobExportBom, "bom-all" },
            { &netJob, &netVariantJob, &EESCHEMA_JOBS_HANDLER::JobExportNetlist, "netlist" },
            { &bomJob, &bomVariantJob, &EESCHEMA_JOBS_HANDLER::JobExportBom, "bom" },
            { &plotJob, &plotVariantJob, &EESCHEMA_JOBS_HANDLER::JobExportPlot, "plot.dxf" },
            { &pyBomJob, nullptr, &EESCHEMA_JOBS_HANDLER::JobExportPythonBom, "pythonbom" },
            { &ercJob, nullptr, &EESCHEMA_JOBS_HANDLER::JobSchErc, "erc" }
        };

        for( auto& [defaultJob, variantJob, run, name] : cases )
        {
            BOOST_TEST_CONTEXT( name )
            {
                schematic->SetCurrentVariant( wxEmptyString );
                std::multiset<std::string> expected = runJob( *defaultJob, run, "default-" + name );

                schematic->SetCurrentVariant( wxS( "Variant2" ) );
                BOOST_CHECK( runJob( *defaultJob, run, "shown-" + name ) == expected );
                BOOST_CHECK_EQUAL( schematic->GetCurrentVariant(), wxString( wxS( "Variant2" ) ) );

                // The output does depend on the variant
                if( variantJob )
                    BOOST_CHECK( runJob( *variantJob, run, "variant-" + name ) != expected );
            }

            BOOST_REQUIRE_EQUAL( cachedSchematic( handler ), schematic );
        }

        handler.ClearCachedSchematic();
    }

    manager.UnloadProject( project, false );
}
