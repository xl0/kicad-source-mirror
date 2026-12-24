/*
 * This program source code file is part of KiCad, a free EDA CAD application.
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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <api/ide_files.h>

#include <chrono>
#include <filesystem>
#include <fstream>

#include <wx/utils.h>

#ifndef __WINDOWS__
#include <unistd.h>
#endif

namespace fs = std::filesystem;


/// A temporary directory with what a KiCad that crashed two days ago left in it, and room for more
struct IDE_FILES_FIXTURE
{
    // No process gets so high a number: Linux ends at 4194304, macOS at 99998
    const std::string DEAD = "kicad-agent-999999999-0123abcd";
    const std::string PICTURE = "001-a.kicad_pcb.view.png";

    IDE_FILES_FIXTURE() :
            m_dir( fs::temp_directory_path() / ( "qa_ide_files_" + std::to_string( wxGetProcessId() ) ) )
    {
        fs::create_directory( m_dir );
        MakeDir( DEAD );
    }

    ~IDE_FILES_FIXTURE()
    {
        std::error_code error;
        fs::remove_all( m_dir, error );
    }

    fs::path MakeDir( const std::string& aName )
    {
        const fs::path dir = m_dir / aName;

        fs::create_directories( dir );
        fs::permissions( dir, fs::perms::owner_all );
        MakeFile( dir / PICTURE );
        Age( dir );
        return dir;
    }

    static void MakeFile( const fs::path& aPath )
    {
        std::ofstream( aPath ) << "x";
        Age( aPath );
    }

    static void Age( const fs::path& aPath, int aHours = 48 )
    {
        fs::last_write_time( aPath, fs::file_time_type::clock::now() - std::chrono::hours( aHours ) );
    }

    void RemoveStale() const { IDE_FILES::RemoveStale( wxString( m_dir.native() ) ); }

    fs::path m_dir;
};


BOOST_FIXTURE_TEST_SUITE( IdeFiles, IDE_FILES_FIXTURE )


BOOST_AUTO_TEST_CASE( LeftoversAreRemoved )
{
    for( const char* name : { "020-a.kicad_sch.area.png", "1234-a b.selection.png", "003-a.kicad_pcb.selection.md" } )
        MakeFile( m_dir / DEAD / name );

    Age( m_dir / DEAD );
    RemoveStale();

    BOOST_CHECK( !fs::exists( m_dir / DEAD ) );
    BOOST_CHECK( fs::exists( m_dir ) );
}


BOOST_AUTO_TEST_CASE( OtherNamesSurvive )
{
    for( const char* name :
         { "kicad-agent-2024", "kicad-agent-999999999", "kicad-agent-999999999-", "kicad-agent-999999999-notes",
           "kicad-agent-999999999-0123abc", "kicad-agent-999999999-0123abcde", "kicad-agent-999999999-0123ABCD",
           "kicad-agent-999999999-0123abcd-old", "my-kicad-agent-999999999-0123abcd", "kicad-agent--0123abcd",
           "kicad-agent-0-0123abcd", "kicad-agent-99999999999999999999-0123abcd", "kicad-agent-x-0123abcd" } )
    {
        const fs::path dir = MakeDir( name );

        RemoveStale();
        BOOST_CHECK_MESSAGE( fs::exists( dir / PICTURE ), name );
    }
}


BOOST_AUTO_TEST_CASE( RunningInstanceSurvives )
{
    const fs::path dir = MakeDir( "kicad-agent-" + std::to_string( wxGetProcessId() ) + "-0123abcd" );

    RemoveStale();
    BOOST_CHECK( fs::exists( dir / PICTURE ) );
}


BOOST_AUTO_TEST_CASE( RecentSurvives )
{
    // Of a KiCad in a container, which looks dead from here
    Age( m_dir / DEAD, 23 );
    RemoveStale();
    BOOST_CHECK( fs::exists( m_dir / DEAD / PICTURE ) );

    // An old directory with a file that has been written again
    Age( m_dir / DEAD / PICTURE, 1 );
    Age( m_dir / DEAD );
    RemoveStale();
    BOOST_CHECK( fs::exists( m_dir / DEAD / PICTURE ) );
}


BOOST_AUTO_TEST_CASE( OtherContentsSurvive )
{
    const fs::path dir = m_dir / DEAD;
    const fs::path sub = dir / "002-a.kicad_pcb.view.png"; // A directory that is called like a file

    fs::create_directory( sub );
    MakeFile( sub / PICTURE );

    const std::vector<fs::path> others = { dir / "notes.md", dir / "001-holiday.png", dir / "a.view.png",
                                           dir / "01-a.view.png", dir / "001-a.view.png.bak" };

    for( const fs::path& path : others )
        MakeFile( path );

    Age( sub );
    Age( dir );
    RemoveStale();

    BOOST_CHECK( !fs::exists( dir / PICTURE ) );
    BOOST_CHECK( fs::exists( sub / PICTURE ) );

    for( const fs::path& path : others )
        BOOST_CHECK_MESSAGE( fs::exists( path ), path.filename().string() );
}


BOOST_AUTO_TEST_CASE( FileInPlaceOfDirectorySurvives )
{
    const fs::path file = m_dir / "kicad-agent-999999998-0123abcd";

    MakeFile( file );
    RemoveStale();
    BOOST_CHECK( fs::exists( file ) );
}


BOOST_AUTO_TEST_CASE( NoDirectoryIsNoError )
{
    IDE_FILES::RemoveStale( wxString( ( m_dir / "none" ).native() ) );
}


#ifndef __WINDOWS__

BOOST_AUTO_TEST_CASE( LinksAreNotFollowed )
{
    const fs::path precious = MakeDir( "precious" );
    const fs::path link = m_dir / "kicad-agent-999999998-0123abcd";

    fs::create_directory_symlink( precious, link );
    fs::create_symlink( precious / PICTURE, m_dir / DEAD / "002-a.view.png" );
    Age( m_dir / DEAD );
    RemoveStale();

    BOOST_CHECK( fs::is_symlink( link ) );
    BOOST_CHECK( fs::is_symlink( m_dir / DEAD / "002-a.view.png" ) );
    BOOST_CHECK( fs::exists( precious / PICTURE ) );
}


BOOST_AUTO_TEST_CASE( OtherModesSurvive )
{
    for( const int mode : { 0755, 0770, 0701, 0500 } )
    {
        fs::permissions( m_dir / DEAD, static_cast<fs::perms>( mode ) );
        RemoveStale();
        BOOST_CHECK_MESSAGE( fs::exists( m_dir / DEAD / PICTURE ), mode );
    }

    fs::permissions( m_dir / DEAD, fs::perms::owner_all );
}


BOOST_AUTO_TEST_CASE( OtherOwnersAreNotTrusted )
{
    // Only root could make a directory of somebody else's for the test
    if( geteuid() != 0 )
        BOOST_CHECK( !IDE_FILES::IsOwnDirectory( wxS( "/root" ) ) );

    BOOST_CHECK( IDE_FILES::IsOwnDirectory( wxString( ( m_dir / DEAD ).native() ) ) );
}

#endif


BOOST_AUTO_TEST_SUITE_END()
