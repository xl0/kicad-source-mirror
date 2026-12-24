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

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include <ki_exception.h>
#include <live_files.h>
#include <project.h>
#include <project/project_file.h>
#include <richio.h>
#include <settings/settings_manager.h>
#include <tracked_files.h>

using STATE = TRACKED_FILES::STATE;


namespace
{

struct TRACKED_FILE_FIXTURE
{
    TRACKED_FILE_FIXTURE() :
            m_dir( wxS( "kicad_qa_tracked" ) ),
            m_file( m_dir.Path() / "a.kicad_pcb" ),
            m_path( wxString::FromUTF8( m_file.string() ) ),
            m_tracked( TRACKED_FILES::Instance() )
    {
    }

    ~TRACKED_FILE_FIXTURE() { m_tracked.Untrack( m_path ); }

    void writeOutside( const std::string& aContent )
    {
        // File times advance in steps of some milliseconds on older Linux kernels
        std::this_thread::sleep_for( std::chrono::milliseconds( 20 ) );
        std::ofstream file( m_file, std::ios::binary | std::ios::trunc );
        file << aContent;
    }

    std::string onDisk() { return TRACKED_FILES::ReadFile( m_path ).value_or( "<missing>" ); }

    void save( const std::string& aContent )
    {
        PRETTIFIED_FILE_OUTPUTFORMATTER formatter( m_path );
        formatter.Print( "%s", aContent.c_str() );
        formatter.Finish();
    }

    /// What save() of @p aContent puts in the file
    std::string prettified( std::string aContent )
    {
        KICAD_FORMAT::Prettify( aContent, KICAD_FORMAT::FORMAT_MODE::NORMAL );
        return aContent;
    }

    KI_TEST::SCOPED_TEMP_DIR m_dir;
    std::filesystem::path    m_file;
    wxString                 m_path;
    TRACKED_FILES&           m_tracked;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( TrackedFiles, TRACKED_FILE_FIXTURE )


BOOST_AUTO_TEST_CASE( StatesOfAFile )
{
    writeOutside( "(one)" );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::UNTRACKED );

    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::SAME );

    writeOutside( "(two)" );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::CHANGED );

    // Written again with what we know: no change to speak of
    writeOutside( "(one)" );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::SAME );

    std::filesystem::remove( m_file );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::MISSING );

    m_tracked.Track( m_path, std::nullopt );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::SAME );

    writeOutside( "(one)" );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::CHANGED );
}


// `git checkout`, `mv` and `rsync -t` may leave a file of the same size and with an old time
BOOST_AUTO_TEST_CASE( SameSizeAndOldTimeIsSeen )
{
    writeOutside( "(one)" );
    const auto time = std::filesystem::last_write_time( m_file );

    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::SAME );

    // Status change times advance with the kernel's tick
    std::this_thread::sleep_for( std::chrono::milliseconds( 30 ) );

    const std::filesystem::path other = m_dir.Path() / "other";
    {
        std::ofstream file( other, std::ios::binary );
        file << "(two)";
    }
    std::filesystem::last_write_time( other, time );
    std::filesystem::rename( other, m_file );

    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::CHANGED );
}


BOOST_AUTO_TEST_CASE( SaveRefusesToOverwriteAnUnseenChange )
{
    writeOutside( "(one)" );
    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );

    save( "(mine)" );
    BOOST_CHECK_EQUAL( onDisk(), prettified( "(mine)" ) );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::SAME );    // Our own write is no change

    writeOutside( "(theirs)" );
    BOOST_CHECK_THROW( save( "(mine again)" ), IO_ERROR );
    BOOST_CHECK_EQUAL( onDisk(), "(theirs)" );

    // Nothing is left behind of the refused save
    BOOST_CHECK_EQUAL( std::distance( std::filesystem::directory_iterator( m_dir.Path() ),
                                      std::filesystem::directory_iterator() ),
                       1 );

    // Seen by now, so it may be replaced
    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );
    save( "(mine again)" );
    BOOST_CHECK_EQUAL( onDisk(), prettified( "(mine again)" ) );
}


BOOST_AUTO_TEST_CASE( SaveDoesNotBringBackARemovedFile )
{
    writeOutside( "(one)" );
    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );
    std::filesystem::remove( m_file );

    BOOST_CHECK_THROW( save( "(mine)" ), IO_ERROR );
    BOOST_CHECK( !std::filesystem::exists( m_file ) );
}


BOOST_AUTO_TEST_CASE( UntrackedFilesAreWrittenAsEver )
{
    writeOutside( "(one)" );
    save( "(mine)" );
    writeOutside( "(theirs)" );
    save( "(mine)" );
    BOOST_CHECK_EQUAL( onDisk(), prettified( "(mine)" ) );
}


// Loading may normalize a document, and saving it without an edit must not write that
BOOST_AUTO_TEST_CASE( UneditedDocumentIsNotWritten )
{
    const std::string original = "(as another program  wrote it)";
    const std::string normalized = prettified( "(as KiCad would write it)" );

    writeOutside( original );
    m_tracked.Track( m_path, original, normalized );

    save( "(as KiCad would write it)" );
    BOOST_CHECK_EQUAL( onDisk(), original );

    save( "(edited)" );
    BOOST_CHECK_EQUAL( onDisk(), prettified( "(edited)" ) );

    // Undoing the edit is an edit of what is on disk now
    save( "(as KiCad would write it)" );
    BOOST_CHECK_EQUAL( onDisk(), normalized );
}


// The document is made of the bytes that were read, whatever the file holds when loading is done
BOOST_AUTO_TEST_CASE( WriteWhileLoadingCountsAsChanged )
{
    writeOutside( "(one)" );

    {
        TRACKED_FILES::READS reads;
        BOOST_CHECK_EQUAL( TRACKED_FILES::ReadForLoading( m_path ), "(one)" );
        writeOutside( "(two)" );
        LIVE_FILES::TrackLoaded( { { m_path, "(normalized)" } } );
    }

    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::CHANGED );
    BOOST_CHECK_EQUAL( m_tracked.KnownContent( m_path ), "(one)" );

    // Nothing is left over for a document that is read some other way
    LIVE_FILES::TrackLoaded( { { m_path, "(normalized)" } } );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::SAME );

    // One that wasn't there to be loaded is a change when it comes
    LIVE_FILES::TrackLoaded( { { m_path, "(empty)" } }, { { m_path, wxS( "missing" ) } } );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::CHANGED );

    std::filesystem::remove( m_file );
    BOOST_CHECK_THROW( TRACKED_FILES::ReadForLoading( m_path ), IO_ERROR );
}


// START_CHECK is asked between the check of the file and its replacement
BOOST_AUTO_TEST_CASE( WriteInTheLastMomentIsPutBack )
{
    writeOutside( "(one)" );
    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );

    {
        TRACKED_FILES::START_CHECK check(
                [&]()
                {
                    writeOutside( "(theirs)" );
                    return true;
                } );

        wxString error;
        BOOST_CHECK( !m_tracked.Write( m_path, "(mine)", error ) );
        BOOST_CHECK( !error.IsEmpty() );
    }

    BOOST_CHECK_EQUAL( onDisk(), "(theirs)" );
    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::CHANGED );
    BOOST_CHECK_EQUAL( std::distance( std::filesystem::directory_iterator( m_dir.Path() ),
                                      std::filesystem::directory_iterator() ),
                       1 );

    // Nor is a file that appears where there was none
    std::filesystem::remove( m_file );
    m_tracked.Track( m_path, std::nullopt );

    {
        TRACKED_FILES::START_CHECK check(
                [&]()
                {
                    writeOutside( "(theirs)" );
                    return true;
                } );

        wxString error;
        BOOST_CHECK( !m_tracked.Write( m_path, "(mine)", error ) );
    }

    BOOST_CHECK_EQUAL( onDisk(), "(theirs)" );
}


BOOST_AUTO_TEST_CASE( StartOfASaveCanBeStopped )
{
    int  asked = 0;
    bool mayStart = false;

    writeOutside( "(one)" );
    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );

    {
        TRACKED_FILES::START_CHECK check(
                [&]()
                {
                    asked++;
                    return mayStart;
                } );

        BOOST_CHECK_THROW( save( "(mine)" ), IO_ERROR );
        BOOST_CHECK_EQUAL( onDisk(), "(one)" );

        // What has begun is completed
        mayStart = true;
        save( "(mine)" );
        mayStart = false;
        save( "(mine again)" );
    }

    BOOST_CHECK_EQUAL( asked, 2 );
    BOOST_CHECK_EQUAL( onDisk(), prettified( "(mine again)" ) );

    save( "(and again)" );
    BOOST_CHECK_EQUAL( asked, 2 );
}


BOOST_AUTO_TEST_CASE( RefusedFileIsNotWritten )
{
    const int document = 0;

    writeOutside( "<<<<<<< conflict" );
    m_tracked.Track( m_path, "<<<<<<< conflict", prettified( "(empty)" ) );
    m_tracked.NoteDocument( &document, { m_path }, wxEmptyString, false, { { m_path, wxS( "damaged" ) } } );

    BOOST_CHECK_NO_THROW( save( "(empty)" ) );      // Unedited, so there is nothing to refuse
    BOOST_CHECK_THROW( save( "(edited)" ), IO_ERROR );
    BOOST_CHECK_EQUAL( onDisk(), "<<<<<<< conflict" );
    BOOST_CHECK( TRACKED_FILES::RefusalMessage( m_path ).Contains( wxS( "damaged" ) ) );

    // A missing one isn't created either
    std::filesystem::remove( m_file );
    m_tracked.Track( m_path, std::nullopt, prettified( "(empty)" ) );
    BOOST_CHECK_NO_THROW( save( "(empty)" ) );
    BOOST_CHECK_THROW( save( "(edited)" ), IO_ERROR );
    BOOST_CHECK( !std::filesystem::exists( m_file ) );

    m_tracked.DropDocument( &document );
}


BOOST_AUTO_TEST_CASE( DamagedProjectFileIsNotWritten )
{
    const std::string good = "{\n  \"meta\": { \"version\": 3 }\n}\n";
    const std::string conflict = "{\n<<<<<<< HEAD\n  \"a\": 1\n=======\n  \"a\": 2\n>>>>>>> other\n}\n";
    const auto        file = m_dir.Path() / "a.kicad_pro";
    const wxString    path = wxString::FromUTF8( file.string() );
    wxString          error;

    auto writeProject = [&]( const std::string& aContent )
                        {
                            std::ofstream( file, std::ios::binary | std::ios::trunc ) << aContent;
                        };

    BOOST_CHECK( TRACKED_FILES::ProjectDamage( good ).IsEmpty() );
    BOOST_CHECK( TRACKED_FILES::ProjectDamage( "\n" ).IsEmpty() );
    BOOST_CHECK( TRACKED_FILES::ProjectDamage( conflict ).Contains( wxS( "conflict" ) ) );

    for( const std::string& damaged : { conflict, good.substr( 0, good.size() / 2 ) } )
    {
        writeProject( damaged );
        m_tracked.Track( path, damaged );

        BOOST_CHECK( !m_tracked.Refusal( path ).IsEmpty() );
        BOOST_CHECK( !m_tracked.Write( path, "{}\n", error ) );
        BOOST_CHECK( error.Contains( m_tracked.Refusal( path ) ) );
        BOOST_CHECK_EQUAL( TRACKED_FILES::ReadFile( path ).value_or( "" ), damaged );

        // Put right and loaded again
        writeProject( good );
        BOOST_CHECK( !m_tracked.Write( path, "{}\n", error ) );
        m_tracked.Track( path, good );
        BOOST_CHECK( m_tracked.Refusal( path ).IsEmpty() );
        BOOST_CHECK( m_tracked.Write( path, "{}\n", error ) );
        BOOST_CHECK_EQUAL( TRACKED_FILES::ReadFile( path ).value_or( "" ), "{}\n" );
    }

    m_tracked.Untrack( path );
}


#ifdef __linux__
// An intact project file must not pass for a blank one, whose defaults may be saved
BOOST_AUTO_TEST_CASE( FailingReadIsNoBlankFile )
{
    // Opens, says that its size is 0, and fails to be read
    const std::filesystem::path unreadable = "/proc/self/mem";
    const auto                  file = m_dir.Path() / "b.kicad_pro";
    const wxString              path = wxString::FromUTF8( file.string() );
    wxString                    error;

    std::filesystem::create_symlink( unreadable, file );

    BOOST_CHECK( !TRACKED_FILES::ReadFile( path ) );
    BOOST_CHECK_THROW( TRACKED_FILES::CheckRead( path, std::nullopt ), IO_ERROR );
    BOOST_CHECK_THROW( TRACKED_FILES::ReadForLoading( path ), IO_ERROR );
    BOOST_CHECK_NO_THROW( TRACKED_FILES::CheckRead( m_path, std::nullopt ) );

    m_tracked.Track( path, TRACKED_FILES::ReadFile( path ) );
    BOOST_CHECK( m_tracked.Check( path ) == STATE::CHANGED );
    BOOST_CHECK( !m_tracked.MayReplace( path ) );
    BOOST_CHECK( !m_tracked.Refusal( path ).IsEmpty() );
    m_tracked.Untrack( path );

    // Fails to be read later on
    m_tracked.Track( path, std::string() );
    BOOST_CHECK( m_tracked.Check( path ) == STATE::CHANGED );
    BOOST_CHECK( !m_tracked.MayReplace( path ) );
    m_tracked.Untrack( path );

    // Loaded, it leaves default settings
    SETTINGS_MANAGER manager;
    manager.LoadProject( path );
    BOOST_CHECK( !m_tracked.Refusal( path ).IsEmpty() );

    // Put right and loaded again
    const std::string good = "{\n  \"meta\": { \"version\": 3 }\n}\n";
    std::filesystem::remove( file );
    std::ofstream( file, std::ios::binary ) << good;
    manager.Prj().GetProjectFile().LoadFromFile( m_dir.PathStr() );
    BOOST_CHECK( m_tracked.Refusal( path ).IsEmpty() );
    BOOST_CHECK_EQUAL( m_tracked.KnownContent( path ), good );
    m_tracked.Untrack( path );
}


// A load gets what was found to be loadable, and a file written since is seen as changed
BOOST_AUTO_TEST_CASE( LoadsWhatWasChecked )
{
    writeOutside( "checked" );

    {
        TRACKED_FILES::READS load;

        {
            TRACKED_FILES::READS check;
            TRACKED_FILES::ReadForLoading( m_path );
            load.Reuse( check.All() );
        }

        writeOutside( "half of the ne" );

        BOOST_CHECK( m_tracked.IsReusing() );
        BOOST_CHECK_EQUAL( TRACKED_FILES::ReadForLoading( m_path ), "checked" );
        m_tracked.Track( m_path, m_tracked.TakeRead( m_path ) );
    }

    BOOST_CHECK( m_tracked.Check( m_path ) == STATE::CHANGED );
    BOOST_CHECK( !m_tracked.IsReusing() );
    BOOST_CHECK_EQUAL( TRACKED_FILES::ReadForLoading( m_path ), "half of the ne" );
}


BOOST_AUTO_TEST_CASE( LinkPointedElsewhereIsAChange )
{
    const auto     a = m_dir.Path() / "a";
    const auto     b = m_dir.Path() / "b";
    const auto     link = m_dir.Path() / "link";
    const wxString path = wxString::FromUTF8( link.string() );
    wxString       error;

    std::ofstream( a ) << "a";
    std::ofstream( b ) << "b";
    std::filesystem::create_symlink( a, link );
    m_tracked.Track( path, "a" );
    BOOST_CHECK( m_tracked.Check( path ) == STATE::SAME );

    std::filesystem::remove( link );
    BOOST_CHECK( m_tracked.Check( path ) == STATE::MISSING );
    std::filesystem::create_symlink( b, link );
    BOOST_CHECK( m_tracked.Check( path ) == STATE::CHANGED );
    BOOST_CHECK( !m_tracked.MayReplace( path ) );
    BOOST_CHECK( !m_tracked.Write( path, "mine", error ) );
    BOOST_CHECK_EQUAL( m_tracked.KnownContent( path ), "a" );

    m_tracked.Track( path, TRACKED_FILES::ReadFile( path ) );
    BOOST_CHECK( m_tracked.Check( path ) == STATE::SAME );
    BOOST_CHECK( m_tracked.Write( path, "mine", error ) );
    BOOST_CHECK( std::filesystem::is_symlink( link ) );
    BOOST_CHECK( TRACKED_FILES::ReadFile( wxString::FromUTF8( b.string() ) ) == "mine" );
    BOOST_CHECK( TRACKED_FILES::ReadFile( wxString::FromUTF8( a.string() ) ) == "a" );
    m_tracked.Untrack( path );
}
#endif


// Keeping one's own project settings, none of them edited, means writing over another's file
BOOST_AUTO_TEST_CASE( ForcedSaveBringsProjectBack )
{
    const auto        file = m_dir.Path() / "c.kicad_pro";
    const wxString    path = wxString::FromUTF8( file.string() );
    const std::string theirs = "{\n  \"text_variables\": { \"THEIRS\": \"1\" }\n}\n";

    std::ofstream( file, std::ios::binary ) << "{\n  \"text_variables\": { \"MINE\": \"1\" }\n}\n";

    SETTINGS_MANAGER manager;
    manager.LoadProject( path );

    PROJECT_FILE& project = manager.Prj().GetProjectFile();
    m_tracked.SetSerialized( path, project.SerializeToString() );

    for( bool removed : { false, true } )
    {
        std::filesystem::remove( file );

        if( !removed )
            std::ofstream( file, std::ios::binary ) << theirs;

        // Never by itself, as long as the other's version was not looked at
        project.SaveToFile( m_dir.PathStr(), true );
        BOOST_CHECK( TRACKED_FILES::ReadFile( path ) == ( removed ? std::nullopt : std::optional( theirs ) ) );

        m_tracked.Track( path, TRACKED_FILES::ReadFile( path ) );
        BOOST_CHECK( !m_tracked.HasSerialized( path ) );
        project.SaveToFile( m_dir.PathStr(), true );
        BOOST_CHECK( !project.LastSaveFailed() );
        BOOST_CHECK( m_tracked.HasSerialized( path ) );
        BOOST_CHECK( TRACKED_FILES::ReadFile( path ).value_or( "" ).find( "MINE" ) != std::string::npos );
    }

    m_tracked.Untrack( path );
}


BOOST_AUTO_TEST_CASE( ReadsFilesOfAnySize )
{
    for( size_t size : { 0, 1, 4095, 4096, 4097, 3000000 } )
    {
        std::string content( size, 'x' );

        if( size )
            content.back() = '\0';

        writeOutside( content );
        BOOST_CHECK( TRACKED_FILES::ReadFile( m_path ) == content );
    }
}


BOOST_AUTO_TEST_CASE( OlderFormatIsToldFromTheFile )
{
    const wxString project = m_dir.PathStr() + wxFILE_SEP_PATH + wxS( "a.kicad_pro" );

    auto older = [&]( const std::string& aContent )
                 {
                     m_tracked.Track( m_path, aContent );
                     return LIVE_FILES::OlderFormat( { m_path }, 20261217 );
                 };

    BOOST_CHECK( older( "(kicad_pcb\n\t(version 20261031)\n\t(generator \"pcbnew\")\n)" ) );
    BOOST_CHECK( older( "(kicad_pcb (version 4) (host pcbnew 4.0.7)" ) );
    BOOST_CHECK( !older( "(kicad_pcb\n\t(version 20261217)\n)" ) );
    BOOST_CHECK( !older( "" ) );    // No file yet

    // One older file makes the whole document older, but the project file has no say
    m_tracked.Track( project, "{ \"meta\": { \"version\": 1 } }" );
    BOOST_CHECK( !LIVE_FILES::OlderFormat( { m_path, project }, 20261217 ) );

    m_tracked.Track( m_path, "(kicad_pcb (version 20261031))" );
    BOOST_CHECK( LIVE_FILES::OlderFormat( { project, m_path }, 20261217 ) );

    m_tracked.Untrack( project );
}


BOOST_AUTO_TEST_CASE( ReadOnlyDocumentIsNotWritten )
{
    const wxString project = m_dir.PathStr() + wxFILE_SEP_PATH + wxS( "a.kicad_pro" );
    const wxString sheet = m_dir.PathStr() + wxFILE_SEP_PATH + wxS( "a.kicad_sch" );
    const int      board = 0;
    const int      schematic = 0;

    writeOutside( "(old)" );
    m_tracked.Track( m_path, "(old)" );
    m_tracked.NoteDocument( &board, { m_path }, project, true );

    BOOST_CHECK( m_tracked.IsReadOnly( m_path ) );
    BOOST_CHECK( m_tracked.IsReadOnly( project ) );
    BOOST_CHECK( !m_tracked.IsReadOnly( sheet ) );
    BOOST_CHECK_THROW( save( "(new)" ), IO_ERROR );
    BOOST_CHECK_EQUAL( onDisk(), "(old)" );

    // An editable document of the project needs the project file, and a read-only one doesn't mind
    m_tracked.NoteDocument( &schematic, { sheet }, project, false );
    BOOST_CHECK( !m_tracked.IsReadOnly( project ) );
    BOOST_CHECK( m_tracked.IsReadOnly( m_path ) );

    // The answer to the question about converting is there for the other editor, while one is open
    BOOST_CHECK( !m_tracked.GetConvert( project ) );
    m_tracked.NoteConvert( &board, project, false );
    BOOST_CHECK( m_tracked.GetConvert( project ) == std::optional<bool>( false ) );
    BOOST_CHECK( !m_tracked.GetConvert( sheet ) );

    m_tracked.DropDocument( &board );
    BOOST_CHECK( !m_tracked.GetConvert( project ) );
    BOOST_CHECK( !m_tracked.IsReadOnly( m_path ) );
    BOOST_CHECK_NO_THROW( save( "(new)" ) );
    BOOST_CHECK_EQUAL( onDisk(), prettified( "(new)" ) );

    m_tracked.DropDocument( &schematic );
}


BOOST_AUTO_TEST_CASE( ConditionOfADocument )
{
    using CONDITION = LIVE_FILES::CONDITION;

    writeOutside( "(one)" );
    m_tracked.Track( m_path, TRACKED_FILES::ReadFile( m_path ) );

    BOOST_CHECK( LIVE_FILES::Condition( { m_path }, false ) == CONDITION::CLEAN );
    BOOST_CHECK( LIVE_FILES::Condition( { m_path }, true ) == CONDITION::MODIFIED );

    writeOutside( "(two)" );
    BOOST_CHECK( LIVE_FILES::Condition( { m_path }, false ) == CONDITION::FILE_CHANGED );
    BOOST_CHECK( LIVE_FILES::Condition( { m_path }, true ) == CONDITION::CONFLICT );
}


BOOST_AUTO_TEST_SUITE_END()
