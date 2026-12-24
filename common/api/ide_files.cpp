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

#include <api/ide_files.h>

#include <chrono>
#include <filesystem>
#include <random>
#include <regex>
#include <vector>

#include <wx/process.h>
#include <wx/utils.h>

#ifndef __WINDOWS__
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;


wxString IDE_FILES::NewDirectoryPath( const wxString& aParent )
{
    return aParent + wxString::Format( wxS( "/kicad-agent-%lu-%08x" ), wxGetProcessId(), std::random_device()() );
}


bool IDE_FILES::IsOwnDirectory( const wxString& aPath )
{
#ifdef __WINDOWS__
    // The temporary directory is the user's own there
    std::error_code error;
    return fs::is_directory( fs::symlink_status( aPath.ToStdWstring(), error ) );
#else
    struct stat info;
    return lstat( aPath.fn_str(), &info ) == 0 && S_ISDIR( info.st_mode ) && info.st_uid == geteuid()
           && ( info.st_mode & 0777 ) == 0700;
#endif
}


/// The paths in a directory whose names match, none if it cannot be read
static std::vector<fs::path> list( const fs::path& aDir, const std::regex& aName )
{
    std::vector<fs::path>  paths;
    std::error_code        error;
    fs::directory_iterator it( aDir, error );

    for( ; !error && it != fs::directory_iterator(); it.increment( error ) )
    {
        if( std::regex_match( wxString( it->path().filename().native() ).utf8_string(), aName ) )
            paths.push_back( it->path() );
    }

    return paths;
}


/// Not changed for a day. Not to be asked of links, which it follows.
static bool isOld( const fs::path& aPath )
{
    std::error_code error;
    const auto      time = fs::last_write_time( aPath, error );

    return !error && fs::file_time_type::clock::now() - time > std::chrono::hours( 24 );
}


void IDE_FILES::RemoveStale( const wxString& aParent )
{
    static const std::regex DIR_NAME( "kicad-agent-([1-9][0-9]{0,8})-[0-9a-f]{8}" );
    static const std::regex FILE_NAME( "[0-9]{3,9}-.*\\.(view\\.png|area\\.png|selection\\.png|selection\\.md)" );

#ifdef __WINDOWS__
    const fs::path parent( aParent.ToStdWstring() );
#else
    const fs::path parent( aParent.fn_str().data() );
#endif

    std::error_code error; // What cannot be removed stays

    for( const fs::path& dir : list( parent, DIR_NAME ) )
    {
        const wxString path( dir.native() );
        const wxString pid = path.BeforeLast( '-' ).AfterLast( '-' );

        if( !IsOwnDirectory( path ) || wxProcess::Exists( wxAtoi( pid ) ) || !isOld( dir ) )
            continue;

        for( const fs::path& file : list( dir, FILE_NAME ) )
        {
            if( fs::is_regular_file( fs::symlink_status( file, error ) ) && isOld( file ) )
                fs::remove( file, error );
        }

        // Fails if there is anything left: unlike remove_all(), this does not go into a directory
        fs::remove( dir, error );
    }
}
