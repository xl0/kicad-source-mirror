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
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25915

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <qa_utils/file_utils.h>

#include <eeschema_helpers.h>
#include <locale_io.h>
#include <pgm_base.h>
#include <project.h>
#include <project/project_file.h>
#include <schematic.h>
#include <schematic_settings.h>
#include <settings/settings_manager.h>

#include <wx/ffile.h>


BOOST_AUTO_TEST_CASE( Issue25915_PreviewLeavesOpenProjectAlone )
{
    LOCALE_IO                dummy;
    KI_TEST::SCOPED_TEMP_DIR directory( "issue25915" );
    const wxString           projectFile = directory.PathStr() + "/unrelated.kicad_pro";
    const wxString           dataDir = KI_TEST::GetEeschemaTestDataDir();

    SETTINGS_MANAGER& manager = Pgm().GetSettingsManager();
    manager.LoadProject( projectFile );
    BOOST_REQUIRE_EQUAL( manager.Prj().GetProjectFullName(), projectFile );

    PROJECT*  project = &manager.Prj();
    SCHEMATIC open( project );
    open.CreateDefaultScreens();
    open.AddVariant( wxS( "Mine" ) );

    const SCHEMATIC_SETTINGS*          settings = &open.Settings();
    const std::map<wxString, wxString> expected = { { wxS( "Mine" ), wxEmptyString } };

    // As the design block preview does.  The file carries variants of another project.
    std::unique_ptr<SCHEMATIC> preview( EESCHEMA_HELPERS::LoadSchematic(
            dataDir + wxS( "variants/variants.kicad_sch" ), SCH_IO_MGR::SCH_KICAD, false, true, nullptr, false ) );

    BOOST_REQUIRE( preview );
    BOOST_CHECK( !preview->GetVariantNames().empty() );
    BOOST_CHECK( &open.Settings() == settings );
    BOOST_CHECK( open.Settings().m_VariantDescriptions == expected );
    preview.reset();

    // A file that fails to load must not take the settings away either
    preview.reset( EESCHEMA_HELPERS::LoadSchematic( directory.PathStr() + wxS( "/missing.kicad_sch" ),
                                                    SCH_IO_MGR::SCH_KICAD, false, true, nullptr, false ) );
    BOOST_CHECK( !preview );
    BOOST_CHECK( project->GetProjectFile().m_SchematicSettings == settings );
    BOOST_CHECK( project->GetProjectFile().m_ErcSettings );

    BOOST_CHECK( manager.SaveProject( projectFile, project ) );

    wxString saved;

    {
        wxFFile file( projectFile );
        BOOST_REQUIRE( file.IsOpened() && file.ReadAll( &saved ) );
    }

    BOOST_CHECK( saved.Contains( wxS( "\"Mine\"" ) ) );
    BOOST_CHECK( !saved.Contains( wxS( "\"Variant 1\"" ) ) );
    BOOST_CHECK( !saved.Contains( wxS( "\"Variant2\"" ) ) );

    open.SetProject( nullptr );
    manager.UnloadProject( project, false );
}
