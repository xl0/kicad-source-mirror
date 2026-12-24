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

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <boost/test/unit_test.hpp>
#include <eeschema_test_utils.h>

#include <map>

#include <api/headless_sch_context.h>
#include <api/sch_api_save.h>
#include <eeschema_helpers.h>
#include <sch_file_versions.h>
#include <sch_live_files.h>
#include <sch_screen.h>
#include <schematic.h>
#include <title_block.h>
#include <tracked_files.h>

#include <wx/dir.h>
#include <wx/filefn.h>


BOOST_FIXTURE_TEST_SUITE( SchLiveFiles, KI_TEST::SCHEMATIC_TEST_FIXTURE )


// A sheet used twice is one file, an unedited schematic leaves all its files alone, and an edit
// of one sheet writes only that one
BOOST_AUTO_TEST_CASE( OnlyEditedSheetsAreWritten )
{
    KI_TEST::SCOPED_TEMP_DIR dir( wxS( "kicad_qa_live_sch" ) );
    const wxString source = wxString( KI_TEST::GetEeschemaTestDataDir() ) + wxS( "netlists/complex_hierarchy/" );
    const wxString target = dir.PathStr() + wxFILE_SEP_PATH;
    const wxString root = target + wxS( "complex_hierarchy.kicad_sch" );
    const wxString sub = target + wxS( "ampli_ht.kicad_sch" );

    for( const wxString& name : { wxS( "complex_hierarchy.kicad_sch" ), wxS( "ampli_ht.kicad_sch" ),
                                  wxS( "complex_hierarchy.kicad_pro" ) } )
    {
        BOOST_REQUIRE( wxCopyFile( source + name, target + name ) );
    }

    LoadSchematic( wxFileName( root ) );

    PROJECT&                    project = SettingsManager().Prj();
    const std::vector<wxString> files = SchSheetFiles( *m_schematic, project );

    BOOST_REQUIRE_EQUAL( files.size(), 2 );
    BOOST_CHECK_EQUAL( files[0], root );
    BOOST_CHECK_EQUAL( files[1], sub );

    std::map<wxString, std::string>       original;
    const std::map<wxString, std::string> serialized = SerializeSheetFiles( *m_schematic, project );

    BOOST_REQUIRE_EQUAL( serialized.size(), 2 );

    for( const auto& [path, content] : serialized )
    {
        original[path] = TRACKED_FILES::ReadFile( path ).value();
        TRACKED_FILES::Instance().Track( path, original[path], content );
    }

    BOOST_CHECK( SCH_API_SAVE::SaveSchematic( *m_schematic, project ) );
    BOOST_CHECK( TRACKED_FILES::ReadFile( root ) == original[root] );
    BOOST_CHECK( TRACKED_FILES::ReadFile( sub ) == original[sub] );

    TITLE_BLOCK title = m_schematic->RootScreen()->GetTitleBlock();
    title.SetTitle( wxS( "Edited" ) );
    m_schematic->RootScreen()->SetTitleBlock( title );

    BOOST_CHECK( SCH_API_SAVE::SaveSchematic( *m_schematic, project ) );
    BOOST_CHECK( TRACKED_FILES::ReadFile( root ) == SerializeSheetFiles( *m_schematic, project )[root] );
    BOOST_CHECK( TRACKED_FILES::ReadFile( root ) != original[root] );
    BOOST_CHECK( TRACKED_FILES::ReadFile( sub ) == original[sub] );

    // An unseen change isn't overwritten
    BOOST_REQUIRE( wxCopyFile( source + wxS( "complex_hierarchy.kicad_sch" ), root ) );
    title.SetTitle( wxS( "Edited again" ) );
    m_schematic->RootScreen()->SetTitleBlock( title );

    BOOST_CHECK( !SCH_API_SAVE::SaveSchematic( *m_schematic, project ) );
    BOOST_CHECK( TRACKED_FILES::ReadFile( root ) == original[root] );

    for( const wxString& path : files )
        TRACKED_FILES::Instance().Untrack( path );
}


// The files of a schematic are those the project lists, whatever the project is called
BOOST_AUTO_TEST_CASE( NoTopLevelSheetNamedAfterTheProject )
{
    KI_TEST::SCOPED_TEMP_DIR dir( wxS( "kicad_qa_live_sch_top" ) );
    const wxString source = wxString( KI_TEST::GetEeschemaTestDataDir() ) + wxS( "netlists/complex_hierarchy/" );
    const wxString target = dir.PathStr() + wxFILE_SEP_PATH;
    const wxString first = target + wxS( "first.kicad_sch" );
    const wxString second = target + wxS( "second.kicad_sch" );
    wxString       error;

    BOOST_REQUIRE( wxCopyFile( source + wxS( "ampli_ht.kicad_sch" ), first ) );
    BOOST_REQUIRE( wxCopyFile( source + wxS( "ampli_ht.kicad_sch" ), second ) );
    BOOST_REQUIRE( TRACKED_FILES::Instance().Write(
            target + wxS( "p.kicad_pro" ),
            R"({ "meta": { "version": 3 }, "schematic": { "top_level_sheets": [
                 { "filename": "first.kicad_sch", "name": "a", "uuid": "11111111-0000-4000-8000-000000000001" },
                 { "filename": "second.kicad_sch", "name": "b", "uuid": "11111111-0000-4000-8000-000000000002" }
               ] } })",
            error ) );

    m_schematic.reset();
    SettingsManager().LoadProject( target + wxS( "p.kicad_pro" ) );

    PROJECT& project = SettingsManager().Prj();

    m_schematic.reset( EESCHEMA_HELPERS::LoadSchematic( first, true, false, &project ) );
    BOOST_REQUIRE( m_schematic );

    SCHEMATIC*           schematic = m_schematic.get();
    HEADLESS_SCH_CONTEXT context( &schematic, &project );

    BOOST_CHECK( SchSheetFiles( *schematic, project ) == std::vector<wxString>( { first, second } ) );
    BOOST_CHECK( SchIncompleteFiles( *schematic, project ).empty() );

    const std::optional<std::string> original = TRACKED_FILES::ReadFile( first );
    SCH_SCREEN*                      screen = schematic->GetTopLevelSheet( 1 )->GetScreen();
    TITLE_BLOCK                      title = screen->GetTitleBlock();

    title.SetTitle( wxS( "Edited" ) );
    screen->SetTitleBlock( title );
    screen->SetContentModified();

    BOOST_CHECK_MESSAGE( context.SaveSchematic( error ), error );
    BOOST_CHECK( TRACKED_FILES::ReadFile( first ) == original );
    BOOST_CHECK( TRACKED_FILES::ReadFile( second ).value().find( "Edited" ) != std::string::npos );
    BOOST_CHECK( !wxFileName::FileExists( target + wxS( "p.kicad_sch" ) ) );
}


// What stands in for a sheet that could not be loaded must not be written over its file, or where
// the file is missing
BOOST_AUTO_TEST_CASE( SheetThatFailedToLoadIsNotWritten )
{
    const wxString source = wxString( KI_TEST::GetEeschemaTestDataDir() ) + wxS( "netlists/complex_hierarchy/" );

    for( const std::string& damaged : { std::string(), std::string( "<<<<<<< HEAD\n(kicad_sch (version 20261130)\n" ) } )
    {
        KI_TEST::SCOPED_TEMP_DIR dir( wxS( "kicad_qa_live_sch_damaged" ) );
        const wxString           target = dir.PathStr() + wxFILE_SEP_PATH;
        const wxString           root = target + wxS( "complex_hierarchy.kicad_sch" );
        const wxString           sub = target + wxS( "ampli_ht.kicad_sch" );
        wxString                 error;

        for( const wxString& name : { wxS( "complex_hierarchy.kicad_sch" ), wxS( "complex_hierarchy.kicad_pro" ) } )
            BOOST_REQUIRE( wxCopyFile( source + name, target + name ) );

        if( !damaged.empty() )
            BOOST_REQUIRE( TRACKED_FILES::Instance().Write( sub, damaged, error ) );

        // The fixture's own takes an error for a failure
        m_schematic.reset();
        SettingsManager().LoadProject( target + wxS( "complex_hierarchy.kicad_pro" ) );

        PROJECT& project = SettingsManager().Prj();

        m_schematic.reset( EESCHEMA_HELPERS::LoadSchematic( root, true, false, &project ) );
        BOOST_REQUIRE( m_schematic );

        SCHEMATIC*           schematic = m_schematic.get();
        HEADLESS_SCH_CONTEXT context( &schematic, &project );

        BOOST_CHECK_EQUAL( SchIncompleteFiles( *m_schematic, project ).size(), 1 );
        BOOST_CHECK_EQUAL( SchIncompleteFiles( *m_schematic, project ).count( sub ), 1 );

        auto untouched = [&]()
                         {
                             return TRACKED_FILES::ReadFile( sub ).value_or( std::string() ) == damaged
                                    && wxFileName::FileExists( sub ) == !damaged.empty();
                         };

        // The other sheets can be saved
        TITLE_BLOCK title = m_schematic->RootScreen()->GetTitleBlock();
        title.SetTitle( wxS( "Edited" ) );
        m_schematic->RootScreen()->SetTitleBlock( title );
        m_schematic->RootScreen()->SetContentModified();

        wxString saveError;
        BOOST_CHECK( context.SaveSchematic( saveError ) );
        BOOST_CHECK( TRACKED_FILES::ReadFile( root ).value().find( "Edited" ) != std::string::npos );
        BOOST_CHECK( untouched() );

        // An edit of the damaged one can't
        SCH_SCREENS screens( m_schematic->Root() );

        for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
        {
            if( !screen->GetLoadError().IsEmpty() )
            {
                screen->SetTitleBlock( title );
                screen->SetContentModified();
            }
        }

        BOOST_CHECK( !context.SaveSchematic( saveError ) );
        BOOST_CHECK( untouched() );

        // Nor is it converted
        BOOST_CHECK( LIVE_FILES::ConvertFiles( project, nullptr, SchSheetFiles( *m_schematic, project ),
                                               [&]()
                                               {
                                                   return context.SaveSchematic( saveError );
                                               },
                                               error )
                             .IsEmpty() );
        BOOST_CHECK( untouched() );
    }
}


// A schematic with sheets in an older format is not written until it is converted, all or none
BOOST_AUTO_TEST_CASE( OlderHierarchyIsReadOnlyUntilConverted )
{
    KI_TEST::SCOPED_TEMP_DIR dir( wxS( "kicad_qa_live_sch_older" ) );
    const wxString source = wxString( KI_TEST::GetEeschemaTestDataDir() ) + wxS( "netlists/complex_hierarchy/" );
    const wxString target = dir.PathStr() + wxFILE_SEP_PATH;

    for( const wxString& name : { wxS( "complex_hierarchy.kicad_sch" ), wxS( "ampli_ht.kicad_sch" ),
                                  wxS( "complex_hierarchy.kicad_pro" ) } )
    {
        BOOST_REQUIRE( wxCopyFile( source + name, target + name ) );
    }

    LoadSchematic( wxFileName( target + wxS( "complex_hierarchy.kicad_sch" ) ) );

    PROJECT&                    project = SettingsManager().Prj();
    const std::vector<wxString> files = SchSheetFiles( *m_schematic, project );
    SCH_SCREENS                 screens( m_schematic->Root() );
    SCHEMATIC*                  schematic = m_schematic.get();

    for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
        screen->SetContentModified( false );

    HEADLESS_SCH_CONTEXT context( &schematic, &project );

    BOOST_REQUIRE_EQUAL( files.size(), 2 );

    std::map<wxString, std::string> original;

    for( const wxString& path : files )
    {
        original[path] = TRACKED_FILES::ReadFile( path ).value();
        TRACKED_FILES::Instance().Track( path, original[path], SerializeSheetFiles( *m_schematic, project )[path] );
        BOOST_CHECK( LIVE_FILES::OlderFormat( { path }, SEXPR_SCHEMATIC_FILE_VERSION ) );
    }

    // A conversion that fails halfway puts back what it has written
    wxString error;
    bool     written = false;

    BOOST_CHECK( LIVE_FILES::ConvertFiles( project, nullptr, files,
                                           [&]()
                                           {
                                               wxString ignored;
                                               context.SaveSchematic( ignored );
                                               written = TRACKED_FILES::ReadFile( files.back() ) != original[files.back()];
                                               return false;
                                           },
                                           error )
                         .IsEmpty() );
    BOOST_CHECK( written );
    BOOST_CHECK( !error.IsEmpty() );

    for( const wxString& path : files )
        BOOST_CHECK( TRACKED_FILES::ReadFile( path ) == original[path] );

    context.RefuseOlderFormat();

    TITLE_BLOCK title = m_schematic->RootScreen()->GetTitleBlock();
    title.SetTitle( wxS( "Edited" ) );
    m_schematic->RootScreen()->SetTitleBlock( title );
    m_schematic->RootScreen()->SetContentModified();

    BOOST_CHECK( !context.SaveSchematic( error ) );

    for( const wxString& path : files )
    {
        BOOST_CHECK( TRACKED_FILES::Instance().IsReadOnly( path ) );
        BOOST_CHECK( TRACKED_FILES::ReadFile( path ) == original[path] );
    }

    error.clear();
    BOOST_CHECK( context.Convert( error ) );
    BOOST_CHECK_EQUAL( error, wxString() );

    for( const wxString& path : files )
    {
        BOOST_CHECK( !TRACKED_FILES::Instance().IsReadOnly( path ) );
        BOOST_CHECK( TRACKED_FILES::ReadFile( path ) != original[path] );
        BOOST_CHECK( !LIVE_FILES::OlderFormat( { path }, SEXPR_SCHEMATIC_FILE_VERSION ) );
    }

    // Without a local history the original is in a copy beside each file
    wxArrayString copies;
    wxDir::GetAllFiles( dir.PathStr(), &copies, wxS( "*-kept-*.kicad_sch" ), wxDIR_FILES );
    BOOST_CHECK_EQUAL( copies.size(), 2 * files.size() );
}


BOOST_AUTO_TEST_SUITE_END()
