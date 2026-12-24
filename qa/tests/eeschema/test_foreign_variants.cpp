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

// A file of another project, such as a design block, must not bring that project's variants or bus aliases
// Follow-up to https://gitlab.com/kicad/code/kicad/-/issues/25915

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <qa_utils/file_utils.h>

#include <eeschema_helpers.h>
#include <locale_io.h>
#include <pgm_base.h>
#include <project.h>
#include <project/project_file.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <settings/settings_manager.h>

#include <wx/ffile.h>


struct FOREIGN_VARIANTS_FIXTURE
{
    FOREIGN_VARIANTS_FIXTURE() :
            m_directory( "foreign_variants" ),
            m_path( m_directory.PathStr() ),
            m_block( KI_TEST::GetEeschemaTestDataDir() + "variants/variants.kicad_sch" ),
            m_manager( Pgm().GetSettingsManager() )
    {
        m_manager.LoadProject( m_path + wxS( "/host.kicad_pro" ) );
        m_project = &m_manager.Prj();
        m_schematic = std::make_unique<SCHEMATIC>( m_project );
        m_schematic->CreateDefaultScreens();

        SCH_SHEET* root = m_schematic->GetTopLevelSheet( 0 );
        root->GetScreen()->SetFileName( m_path + wxS( "/host.kicad_sch" ) );
        const_cast<KIID&>( root->m_Uuid ) = root->GetScreen()->GetUuid();
        m_schematic->RefreshHierarchy();
        m_schematic->AddVariant( wxS( "Mine" ) );
    }

    ~FOREIGN_VARIANTS_FIXTURE()
    {
        m_schematic->SetProject( nullptr );
        m_schematic.reset();
        m_manager.UnloadProject( m_project, false );
    }

    /// Link aFile as a sheet of the root, as SCH_EDIT_FRAME::LoadSheetFromFile() does
    SCH_SHEET* Link( const wxString& aFile )
    {
        std::map<std::string, UTF8> properties = { { "hierarchical_sheet_load", "1" } };
        SCH_SHEET*                  sheet = new SCH_SHEET( m_schematic.get() );
        SCH_SHEET_PATH              root = m_schematic->Hierarchy()[0];

        sheet->SetFileName( aFile );
        m_io.LoadSchematicFile( aFile, m_schematic.get(), sheet, &properties );

        SCH_SHEET_LIST loaded( sheet );
        loaded.AddNewSymbolInstances( root, m_project->GetProjectName(), true );
        loaded.AddNewSheetInstances( root, 1 );

        root.LastScreen()->Append( sheet );
        m_schematic->RefreshHierarchy();
        m_schematic->LoadVariants();
        return sheet;
    }

    /// The names of all variants overriding a symbol placed on aSheet in this project
    std::set<wxString> Overrides( SCHEMATIC& aSchematic )
    {
        std::set<wxString> names;

        for( const SCH_SHEET_PATH& path : aSchematic.Hierarchy() )
        {
            for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
            {
                SCH_SYMBOL_INSTANCE instance;
                BOOST_REQUIRE( static_cast<SCH_SYMBOL*>( item )->GetInstance( instance, path.Path() ) );

                for( const auto& [name, variant] : instance.m_Variants )
                    names.insert( name );
            }
        }

        return names;
    }

    /// Save to copies in the project directory and load them
    void Reopen()
    {
        for( const SCH_SHEET_PATH& path : m_schematic->Hierarchy() )
        {
            wxFileName file( path.LastScreen()->GetFileName() );
            file.SetPath( m_path );
            path.LastScreen()->SetFileName( file.GetFullPath() );

            if( path.size() > 1 )
                path.Last()->SetFileName( file.GetFullName() );
        }

        for( const SCH_SHEET_PATH& path : m_schematic->Hierarchy() )
            m_io.SaveSchematicFile( path.LastScreen()->GetFileName(), path.Last(), m_schematic.get() );

        m_schematic->SetProject( nullptr );
        m_schematic.reset( EESCHEMA_HELPERS::LoadSchematic( m_path + wxS( "/host.kicad_sch" ),
                                                            SCH_IO_MGR::SCH_KICAD, false, false, m_project, false ) );
        BOOST_REQUIRE( m_schematic );
    }

    LOCALE_IO                  m_locale;
    KI_TEST::SCOPED_TEMP_DIR   m_directory;
    wxString                   m_path;
    wxString                   m_block;
    SETTINGS_MANAGER&          m_manager;
    PROJECT*                   m_project;
    SCH_IO_KICAD_SEXPR         m_io;
    std::unique_ptr<SCHEMATIC> m_schematic;
    const std::set<wxString>   m_mine = { wxS( "Mine" ) };
};


BOOST_FIXTURE_TEST_SUITE( ForeignVariants, FOREIGN_VARIANTS_FIXTURE )


BOOST_AUTO_TEST_CASE( LinkedBlockBringsNoVariants )
{
    SCH_SHEET* sheet = Link( m_block );

    // The block still carries its own project's data, which that project may need
    std::set<wxString> stored;

    for( SCH_ITEM* item : sheet->GetScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        for( const SCH_SYMBOL_INSTANCE& instance : static_cast<SCH_SYMBOL*>( item )->GetInstances() )
        {
            for( const auto& [name, variant] : instance.m_Variants )
                stored.insert( name );
        }
    }

    BOOST_CHECK( stored.contains( wxS( "Variant 1" ) ) );
    BOOST_CHECK( m_schematic->GetVariantNames() == m_mine );

    Reopen();
    BOOST_REQUIRE_GT( m_schematic->Hierarchy().size(), 1 );
    BOOST_CHECK( m_schematic->GetVariantNames() == m_mine );
    BOOST_CHECK( Overrides( *m_schematic ).empty() );
}


BOOST_AUTO_TEST_CASE( SymbolAddedByOtherProjectBringsNoVariants )
{
    Link( m_block );

    // As if the other project had added them to the shared file since
    for( const SCH_SHEET_PATH& path : m_schematic->Hierarchy() )
    {
        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            if( static_cast<SCH_SYMBOL*>( item )->GetInstances().size() > 1 )
                static_cast<SCH_SYMBOL*>( item )->RemoveInstance( path );
        }
    }

    // The root holds data of this project
    SCH_SCREEN* root = m_schematic->GetTopLevelSheet( 0 )->GetScreen();
    SCH_SHEET*  sheet = static_cast<SCH_SHEET*>( *root->Items().OfType( SCH_SHEET_T ).begin() );
    SCH_SYMBOL* own = static_cast<SCH_SYMBOL*>(
            ( *sheet->GetScreen()->Items().OfType( SCH_SYMBOL_T ).begin() )->Duplicate( IGNORE_PARENT_GROUP ) );

    for( const SCH_SYMBOL_INSTANCE& instance : std::vector<SCH_SYMBOL_INSTANCE>( own->GetInstances() ) )
        own->RemoveInstance( instance.m_Path );

    own->SetRef( &m_schematic->Hierarchy()[0], wxS( "R999" ) );
    own->SetInstanceProjectName( m_schematic->Hierarchy()[0].Path(), m_project->GetProjectName() );
    root->Append( own );

    Reopen();
    BOOST_CHECK( m_schematic->GetVariantNames() == m_mine );
    BOOST_CHECK( Overrides( *m_schematic ).empty() );
}


BOOST_AUTO_TEST_CASE( VariantsOfThisProjectAreKept )
{
    m_schematic->AddVariant( wxS( "Variant 1" ) );

    const std::set<wxString> expected = { wxS( "Mine" ), wxS( "Variant 1" ) };

    Link( m_block );
    BOOST_CHECK( m_schematic->GetVariantNames() == expected );
    BOOST_CHECK( Overrides( *m_schematic ) == std::set<wxString>( { wxS( "Variant 1" ) } ) );

    Reopen();
    BOOST_CHECK( m_schematic->GetVariantNames() == expected );
    BOOST_CHECK( Overrides( *m_schematic ) == std::set<wxString>( { wxS( "Variant 1" ) } ) );
}


BOOST_AUTO_TEST_CASE( SubsheetOpenedAloneKeepsItsVariants )
{
    // No data of this project anywhere, so the file is opened outside of its own
    for( const wxString& name : { wxS( "/variants.kicad_sch" ), wxS( "/pic_sockets.kicad_sch" ) } )
    {
        wxString text;
        wxFFile  source( KI_TEST::GetEeschemaTestDataDir() + "variants" + name );
        BOOST_REQUIRE( source.IsOpened() && source.ReadAll( &text ) );

        text.Replace( wxS( "(path \"/2e45d1d2-c73f-46e5-98d6-3a9dc360bff5" ),
                      wxS( "(path \"/11111111-c73f-46e5-98d6-3a9dc360bff5/22222222-c73f-46e5-98d6-3a9dc360bff5" ) );

        wxFFile copy( m_path + name, wxS( "w" ) );
        BOOST_REQUIRE( copy.IsOpened() && copy.Write( text ) );
    }

    m_schematic->SetProject( nullptr );
    m_schematic.reset( EESCHEMA_HELPERS::LoadSchematic( m_path + wxS( "/variants.kicad_sch" ),
                                                        SCH_IO_MGR::SCH_KICAD, false, false, m_project, false ) );
    BOOST_REQUIRE( m_schematic );
    BOOST_CHECK( m_schematic->GetVariantNames().contains( wxS( "Variant 1" ) ) );
    BOOST_CHECK( Overrides( *m_schematic ).contains( wxS( "Variant 1" ) ) );
}


BOOST_AUTO_TEST_CASE( PreviewLeavesBusAliasesAlone )
{
    const wxString file = m_path + wxS( "/block.kicad_sch" );

    {
        wxFFile block( file, wxS( "w" ) );
        BOOST_REQUIRE( block.IsOpened()
                       && block.Write( wxS( "(kicad_sch (version 20250114) (generator \"eeschema\")"
                                            " (uuid \"33333333-c73f-46e5-98d6-3a9dc360bff5\") (paper \"A4\")"
                                            " (lib_symbols) (bus_alias \"FOREIGN\" (members \"A\" \"B\")))" ) ) );
    }

    std::unique_ptr<SCHEMATIC> preview(
            EESCHEMA_HELPERS::LoadSchematic( file, SCH_IO_MGR::SCH_KICAD, false, true, nullptr, false ) );

    BOOST_REQUIRE( preview );
    BOOST_CHECK( preview->GetBusAlias( wxS( "FOREIGN" ) ) );
    BOOST_CHECK( m_project->GetProjectFile().m_BusAliases.empty() );
}


BOOST_AUTO_TEST_SUITE_END()
