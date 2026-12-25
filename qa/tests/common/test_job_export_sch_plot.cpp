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
#include <jobs/job_export_sch_netlist.h>
#include <jobs/job_export_sch_plot.h>
#include <json_common.h>
#include <project.h>
#include <settings/settings_manager.h>


BOOST_AUTO_TEST_SUITE( JobExportSchPlot )


BOOST_AUTO_TEST_CASE( VariantRoundTrip )
{
    JOB_EXPORT_SCH_PLOT_PDF job;
    job.m_variant = wxS( "var2" );

    nlohmann::json j;
    job.ToJson( j );

    BOOST_CHECK_EQUAL( j.value( "variant_name", "" ), "var2" );

    JOB_EXPORT_SCH_PLOT_PDF loaded;
    loaded.FromJson( j );

    BOOST_CHECK( loaded.m_variant == wxS( "var2" ) );
}


BOOST_AUTO_TEST_CASE( EmptyVariantRoundTrip )
{
    JOB_EXPORT_SCH_PLOT_PDF job;

    nlohmann::json j;
    job.ToJson( j );

    BOOST_CHECK_EQUAL( j.value( "variant_name", "" ), "" );

    JOB_EXPORT_SCH_PLOT_PDF loaded;
    loaded.FromJson( j );

    BOOST_CHECK( loaded.m_variant.IsEmpty() );
    BOOST_CHECK( loaded.m_variantNames.empty() );
}


BOOST_AUTO_TEST_CASE( VariantFromJobsetJson )
{
    // Simulate loading a jobset that specifies variant_name but not m_variantNames.
    // This is the exact scenario from issue #22891.
    nlohmann::json j = {
        { "variant_name", "var2" },
        { "format", "pdf" },
        { "plot_all", true },
        { "black_and_white", false }
    };

    JOB_EXPORT_SCH_PLOT_PDF loaded;
    loaded.FromJson( j );

    BOOST_CHECK( loaded.m_variant == wxS( "var2" ) );
    BOOST_CHECK( loaded.m_variantNames.empty() );
}


static wxString resolveVariantPath( const JOB& aJob, PROJECT* aProject = nullptr )
{
    return aJob.ResolveOutputPath( wxS( "sch-${VARIANT}.pdf" ), false, aProject );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24373
// ${VARIANT} in the output path is the variant the job holds when it runs
BOOST_AUTO_TEST_CASE( OutputPathFollowsTheJobVariant )
{
    // The command line fills only the list
    JOB_EXPORT_SCH_PLOT_PDF cli;
    cli.m_variantNames = { wxS( "var1" ) };
    BOOST_CHECK_EQUAL( resolveVariantPath( cli ), wxString( wxS( "sch-var1.pdf" ) ) );

    // A job just added in the jobset editor was never loaded from a file
    JOB_EXPORT_SCH_PLOT_PDF created;
    created.m_variant = wxS( "var1" );
    BOOST_CHECK_EQUAL( resolveVariantPath( created ), wxString( wxS( "sch-var1.pdf" ) ) );

    JOB_EXPORT_SCH_PLOT_PDF edited;
    edited.FromJson( nlohmann::json{ { "variant_name", "var1" } } );
    BOOST_CHECK_EQUAL( resolveVariantPath( edited ), wxString( wxS( "sch-var1.pdf" ) ) );

    edited.m_variant = wxS( "var2" );
    BOOST_CHECK_EQUAL( resolveVariantPath( edited ), wxString( wxS( "sch-var2.pdf" ) ) );

    // Back to the default variant, which has no name
    edited.m_variant.clear();
    BOOST_CHECK_EQUAL( resolveVariantPath( edited ), wxString( wxS( "sch-.pdf" ) ) );

    JOB_EXPORT_SCH_NETLIST netlist;
    netlist.m_variantNames = { wxS( "var1" ) };
    BOOST_CHECK_EQUAL( resolveVariantPath( netlist ), wxString( wxS( "sch-var1.pdf" ) ) );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24373
// A project variable named VARIANT must not name the output of a job for the default variant
BOOST_AUTO_TEST_CASE( DefaultVariantIgnoresTheProjectVariable )
{
    SETTINGS_MANAGER manager;
    manager.LoadProject( "" );
    PROJECT& project = manager.Prj();
    project.GetTextVars()[wxS( "VARIANT" )] = wxS( "other" );

    // Just added in the jobset editor
    JOB_EXPORT_SCH_PLOT_PDF created;
    BOOST_CHECK_EQUAL( resolveVariantPath( created, &project ), wxString( wxS( "sch-.pdf" ) ) );

    nlohmann::json json;
    created.ToJson( json );

    JOB_EXPORT_SCH_PLOT_PDF loaded;
    loaded.FromJson( json );
    BOOST_CHECK_EQUAL( resolveVariantPath( loaded, &project ), wxString( wxS( "sch-.pdf" ) ) );

    // A jobset from before variants, and the command line without --variant, name no variant at all
    JOB_EXPORT_SCH_PLOT_PDF old;
    old.FromJson( nlohmann::json{ { "format", "pdf" } } );
    BOOST_CHECK_EQUAL( resolveVariantPath( old, &project ), wxString( wxS( "sch-other.pdf" ) ) );

    JOB_EXPORT_SCH_PLOT_PDF cli;
    cli.SetVarOverrides( {} );
    BOOST_CHECK_EQUAL( resolveVariantPath( cli, &project ), wxString( wxS( "sch-other.pdf" ) ) );
}


BOOST_AUTO_TEST_SUITE_END()
