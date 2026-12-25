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

#include <tracked_files.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <utility>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include <json_common.h>
#include <ki_exception.h>
#include <kiplatform/io.h>
#include <wildcards_and_files_ext.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/intl.h>


/// The coarsest file times in use, those of FAT
static constexpr std::chrono::seconds TIME_STEP( 2 );

/// Of the START_CHECK on this thread, until the first file is replaced
static thread_local std::function<bool()> s_mayStart;


#ifdef _WIN32
static std::filesystem::path fsPath( const wxString& aPath )
{
    return std::filesystem::path( aPath.ToStdWstring() );
}
#endif


TRACKED_FILES& TRACKED_FILES::Instance()
{
    static TRACKED_FILES s_instance;
    return s_instance;
}


static wxString absolute( const wxString& aPath )
{
    wxFileName fn( aPath );
    fn.Normalize( wxPATH_NORM_DOTS | wxPATH_NORM_ABSOLUTE );
    return fn.GetFullPath();
}


wxString TRACKED_FILES::target( const wxString& aPath )
{
    // Writers resolve a symlink before they replace its target, readers do not
    return absolute( KIPLATFORM::IO::ResolveSymlinkTarget( aPath ) );
}


wxString TRACKED_FILES::key( const wxString& aPath ) const
{
    std::scoped_lock lock( m_mutex );
    auto             it = m_links.find( absolute( aPath ) );

    return it != m_links.end() ? it->second : target( aPath );
}


TRACKED_FILES::STAMP TRACKED_FILES::stampOf( const wxString& aPath )
{
    STAMP stamp;

#ifdef _WIN32
    std::error_code timeError;
    std::error_code sizeError;

    auto time = std::filesystem::last_write_time( fsPath( aPath ), timeError );
    auto size = std::filesystem::file_size( fsPath( aPath ), sizeError );

    if( !timeError && !sizeError )
    {
        stamp.modified = time.time_since_epoch().count();
        stamp.changed = stamp.modified;
        stamp.size = size;
        stamp.exists = true;
    }
    else
    {
        stamp.exists = timeError != std::errc::no_such_file_or_directory
                       && sizeError != std::errc::no_such_file_or_directory;
    }
#else
    struct stat info;

    if( stat( aPath.utf8_string().c_str(), &info ) == 0 )
    {
#ifdef __APPLE__
        const timespec& modified = info.st_mtimespec;
        const timespec& changed = info.st_ctimespec;
#else
        const timespec& modified = info.st_mtim;
        const timespec& changed = info.st_ctim;
#endif

        // `mv` and `rsync -t` keep an old modification time
        stamp.modified = modified.tv_sec * 1000000000LL + modified.tv_nsec;
        stamp.changed = std::max<std::int64_t>( stamp.modified, changed.tv_sec * 1000000000LL + changed.tv_nsec );
        stamp.size = static_cast<std::uint64_t>( info.st_size );
        stamp.inode = static_cast<std::uint64_t>( info.st_ino );
        stamp.exists = true;
    }
    else if( errno != ENOENT && errno != ENOTDIR )
    {
        stamp.exists = true;    // A network share that is away, say.  That is not a file removed.
    }
#endif

    return stamp;
}


std::optional<std::chrono::system_clock::time_point> TRACKED_FILES::ChangeTime( const wxString& aPath )
{
    using namespace std::chrono;

#ifdef _WIN32
    std::error_code error;
    auto            time = std::filesystem::last_write_time( fsPath( aPath ), error );

    if( error )
        return std::nullopt;

    return system_clock::now()
           - duration_cast<system_clock::duration>( std::filesystem::file_time_type::clock::now() - time );
#else
    const STAMP stamp = stampOf( aPath );

    if( !stamp.exists )
        return std::nullopt;

    return system_clock::time_point( duration_cast<system_clock::duration>( nanoseconds( stamp.changed ) ) );
#endif
}


std::optional<std::string> TRACKED_FILES::ReadFile( const wxString& aPath )
{
    // Another program may be writing it
    for( int attempt = 0; attempt < 3; ++attempt )
    {
        FILE* file = KIPLATFORM::IO::SeqFOpen( aPath, wxS( "rb" ) );

        if( !file )
            return std::nullopt;

        std::string content;
        size_t      used = 0;

        content.resize( std::max<size_t>( stampOf( aPath ).size + 1, 4096 ) );

        while( size_t got = std::fread( content.data() + used, 1, content.size() - used, file ) )
        {
            used += got;

            if( used == content.size() )
                content.resize( 2 * used );
        }

        // Not every failure is reported, so what was read has to reach to the end as well
        const bool failed = std::ferror( file ) != 0;
        const bool complete = !failed && std::fseek( file, 0, SEEK_END ) == 0
                              && std::ftell( file ) == static_cast<long>( used );

        std::fclose( file );

        if( complete )
        {
            content.resize( used );
            return content;
        }
    }

    return std::nullopt;
}


void TRACKED_FILES::CheckRead( const wxString& aPath, const std::optional<std::string>& aContent )
{
    if( !aContent && stampOf( aPath ).exists )
        THROW_IO_ERRORF( _( "'%s' could not be read to its end." ), aPath );
}


std::string TRACKED_FILES::ReadForLoading( const wxString& aPath )
{
    TRACKED_FILES&             self = Instance();
    std::optional<std::string> content;

    {
        std::scoped_lock lock( self.m_mutex );

        if( !self.m_reused.empty() )
        {
            if( auto it = self.m_reused.find( self.key( aPath ) ); it != self.m_reused.end() )
                content = it->second;
        }
    }

    if( !content )
        content = ReadFile( aPath );

    if( !content )
        THROW_IO_ERRORF( _( "Unable to open %s for reading." ), aPath );

    std::scoped_lock lock( self.m_mutex );

    if( self.m_reading > 0 )
        self.m_reads[self.key( aPath )] = *content;

    return std::move( *content );
}


TRACKED_FILES::READS::READS()
{
    std::scoped_lock lock( Instance().m_mutex );
    Instance().m_reading++;
}


TRACKED_FILES::READS::~READS()
{
    std::scoped_lock lock( Instance().m_mutex );

    if( --Instance().m_reading == 0 )
    {
        Instance().m_reads.clear();
        Instance().m_reused.clear();
    }
}


TRACKED_FILES::CONTENTS TRACKED_FILES::READS::All() const
{
    std::scoped_lock lock( Instance().m_mutex );
    return Instance().m_reads;
}


void TRACKED_FILES::READS::Reuse( CONTENTS aContents )
{
    std::scoped_lock lock( Instance().m_mutex );
    Instance().m_reused = std::move( aContents );
}


bool TRACKED_FILES::IsReusing() const
{
    std::scoped_lock lock( m_mutex );
    return !m_reused.empty();
}


std::optional<std::string> TRACKED_FILES::TakeRead( const wxString& aPath )
{
    const wxString  path = key( aPath );
    std::scoped_lock lock( m_mutex );
    auto            node = m_reads.extract( path );

    return node ? std::optional<std::string>( std::move( node.mapped() ) ) : std::nullopt;
}


void TRACKED_FILES::Track( const wxString& aPath, std::optional<std::string> aContent, const std::string& aSerialized )
{
    ENTRY entry;
    entry.content = std::move( aContent );
    entry.serialized = aSerialized;

    if( wxFileName( aPath ).GetExt() == FILEEXT::ProjectFileExtension )
    {
        if( entry.content )
            entry.damage = ProjectDamage( *entry.content );
        else if( stampOf( target( aPath ) ).exists )
            entry.damage = _( "It could not be read to its end." );
    }

    const wxString path = absolute( aPath );
    const wxString file = target( aPath );

    // The stamp stays empty, so that the first Check() compares the contents
    std::scoped_lock lock( m_mutex );

    if( file != path )
        m_links[path] = file;
    else
        m_links.erase( path );

    m_files[file] = std::move( entry );
}


void TRACKED_FILES::Untrack( const wxString& aPath )
{
    std::scoped_lock lock( m_mutex );
    m_files.erase( key( aPath ) );
    m_links.erase( absolute( aPath ) );
}


bool TRACKED_FILES::IsTracked( const wxString& aPath ) const
{
    std::scoped_lock lock( m_mutex );
    return m_files.count( key( aPath ) ) > 0;
}


void TRACKED_FILES::SetSerialized( const wxString& aPath, const std::string& aSerialized )
{
    std::scoped_lock lock( m_mutex );

    if( auto it = m_files.find( key( aPath ) ); it != m_files.end() )
        it->second.serialized = aSerialized;
}


bool TRACKED_FILES::HasSerialized( const wxString& aPath ) const
{
    std::scoped_lock lock( m_mutex );
    auto            it = m_files.find( key( aPath ) );

    return it != m_files.end() && !it->second.serialized.empty();
}


bool TRACKED_FILES::IsUnedited( const wxString& aPath, const std::string& aPayload ) const
{
    const wxString  path = key( aPath );
    std::scoped_lock lock( m_mutex );
    auto            it = m_files.find( path );

    if( it == m_files.end() || it->second.serialized.empty() || it->second.serialized != aPayload )
        return false;

    // A file that is gone has to be written even if the document is as it was, unless there was
    // nothing to load it from
    return it->second.content || !refusedReason( path ).IsEmpty();
}


bool TRACKED_FILES::holdsKnown( const wxString& aKey, ENTRY& aEntry )
{
    // Taken before the read: a write in between leaves a stamp that does not match next time
    const STAMP stamp = stampOf( aKey );
    const auto  now = std::chrono::steady_clock::now();

    if( !stamp.exists || !aEntry.content )
        return stamp.exists == aEntry.content.has_value();

    if( stamp.size != aEntry.content->size() || ReadFile( aKey ) != aEntry.content )
        return false;

    if( stamp != aEntry.stamp )
    {
        aEntry.stamp = stamp;
        aEntry.stamped = now;
    }

    aEntry.settled = now - aEntry.stamped >= TIME_STEP;
    return true;
}


TRACKED_FILES::STATE TRACKED_FILES::Check( const wxString& aPath )
{
    const wxString  path = key( aPath );
    std::scoped_lock lock( m_mutex );
    auto            it = m_files.find( path );

    if( it == m_files.end() )
        return STATE::UNTRACKED;

    ENTRY&         entry = it->second;
    const wxString file = target( aPath );
    const STAMP    stamp = stampOf( file );

    if( !stamp.exists )
        return entry.content ? STATE::MISSING : STATE::SAME;

    if( file != path )
        return STATE::CHANGED;

    if( entry.content && stamp == entry.stamp
        && ( entry.settled || std::chrono::steady_clock::now() - entry.stamped < TIME_STEP ) )
    {
        return STATE::SAME;
    }

    return holdsKnown( path, entry ) ? STATE::SAME : STATE::CHANGED;
}


std::string TRACKED_FILES::KnownContent( const wxString& aPath, size_t aMaxSize ) const
{
    std::scoped_lock lock( m_mutex );
    auto            it = m_files.find( key( aPath ) );

    return it != m_files.end() && it->second.content ? it->second.content->substr( 0, aMaxSize ) : std::string();
}


bool TRACKED_FILES::MayReplace( const wxString& aPath )
{
    const wxString  path = key( aPath );
    std::scoped_lock lock( m_mutex );
    auto            it = m_files.find( path );

    if( isReadOnly( path ) || !refusedReason( path ).IsEmpty() || target( aPath ) != path )
        return false;

    return it == m_files.end() || holdsKnown( path, it->second );
}


TRACKED_FILES::START_CHECK::START_CHECK( std::function<bool()> aMayStart )
{
    s_mayStart = std::move( aMayStart );
}


TRACKED_FILES::START_CHECK::~START_CHECK()
{
    s_mayStart = nullptr;
}


bool TRACKED_FILES::Replace( const wxString& aTempPath, const wxString& aPath, const std::string& aContent,
                             wxString& aError )
{
    const wxString path = key( aPath );

    if( !MayReplace( aPath ) )
    {
        aError = RefusalMessage( aPath );
        return false;
    }

    if( s_mayStart && !s_mayStart() )
    {
        aError = wxString::Format( _( "'%s' has not been written: another program is writing files of the project." ),
                                   path );
        return false;
    }

    if( !IsTracked( path ) )
    {
        if( !KIPLATFORM::IO::CommitTempFile( aTempPath, path, &aError ) )
            return false;

        s_mayStart = nullptr;
        return true;
    }

    std::scoped_lock lock( m_mutex );
    ENTRY&          entry = m_files[path];
    const STAMP     ours = stampOf( aTempPath );
    bool            exchanged = false;
    const bool      durable = KIPLATFORM::IO::CommitTempFile( aTempPath, path, &aError, &exchanged );

    if( !durable && !exchanged && wxFileName::FileExists( aTempPath ) )
        return false;   // Nothing was replaced

    // What has come out should be the file MayReplace() has just looked at
    if( exchanged && !( entry.settled && stampOf( aTempPath ).SameFile( entry.stamp ) )
        && ( !entry.content || ReadFile( aTempPath ) != entry.content ) )
    {
        bool supported;

        KIPLATFORM::IO::ExchangeFiles( aTempPath, path, supported );
        aError = RefusalMessage( path );

        // The same could happen again.  Whatever isn't ours is not to be removed as a temp file.
        if( !stampOf( aTempPath ).SameFile( ours ) )
        {
            const wxString other = path + wxS( ".other" );
            KIPLATFORM::IO::RenameNoReplace( aTempPath, other );
            aError += wxS( " " ) + wxString::Format( _( "Another version is in '%s'." ), other );
        }

        return false;
    }

    entry = ENTRY{ aContent, aContent, {} };

    // Not if somebody has written it since
    if( const STAMP now = stampOf( path ); now.SameFile( ours ) )
    {
        entry.stamp = now;
        entry.stamped = std::chrono::steady_clock::now();
    }

    s_mayStart = nullptr;

    if( exchanged )
        wxRemoveFile( aTempPath );

    // Our content is there, but may not survive a power loss.  The save has to count as failed.
    return durable;
}


bool TRACKED_FILES::Write( const wxString& aPath, const std::string& aContent, wxString& aError )
{
    wxString tempPath;
    FILE*    file = KIPLATFORM::IO::OpenUniqueSiblingTempFile( key( aPath ), wxS( "wb" ), &tempPath, &aError );

    if( !file )
        return false;

    bool written = ( aContent.empty() || std::fwrite( aContent.data(), 1, aContent.size(), file ) == aContent.size() )
                   && KIPLATFORM::IO::FlushToDisk( file );

    int error = errno;

    // Some file systems only tell at this point
    if( std::fclose( file ) != 0 && written )
    {
        error = errno;
        written = false;
    }

    if( !written )
        aError = wxString::Format( _( "Cannot write '%s': %s" ), tempPath, wxString::FromUTF8( strerror( error ) ) );

    if( written && Replace( tempPath, aPath, aContent, aError ) )
        return true;

    if( wxFileName::FileExists( tempPath ) )
        wxRemoveFile( tempPath );

    return false;
}


std::vector<wxString> TRACKED_FILES::ProjectFiles( const wxString& aProjectFile )
{
    const wxFileName project( aProjectFile );
    wxFileName       rules( project );

    rules.SetExt( FILEEXT::DesignRulesFileExtension );

    return { aProjectFile, rules.GetFullPath(),
             wxFileName( project.GetPath(), FILEEXT::SymbolLibraryTableFileName ).GetFullPath(),
             wxFileName( project.GetPath(), FILEEXT::FootprintLibraryTableFileName ).GetFullPath() };
}


void TRACKED_FILES::NoteDocument( const void* aOwner, const std::vector<wxString>& aFiles,
                                  const wxString& aProjectFile, bool aReadOnly, const REFUSED& aRefused )
{
    DOCUMENT document;
    document.projectFile = aProjectFile.IsEmpty() ? wxString() : key( aProjectFile );
    document.readOnly = aReadOnly;

    for( const wxString& path : aFiles )
        document.files.insert( key( path ) );

    for( const auto& [path, reason] : aRefused )
        document.refused[key( path )] = reason;

    std::scoped_lock lock( m_mutex );
    m_documents[aOwner] = std::move( document );
}


void TRACKED_FILES::DropDocument( const void* aOwner )
{
    std::scoped_lock lock( m_mutex );
    m_documents.erase( aOwner );
    m_convert.erase( aOwner );
}


void TRACKED_FILES::NoteConvert( const void* aOwner, const wxString& aProjectFile, bool aConvert )
{
    std::scoped_lock lock( m_mutex );
    m_convert[aOwner] = { key( aProjectFile ), aConvert };
}


std::optional<bool> TRACKED_FILES::GetConvert( const wxString& aProjectFile ) const
{
    const wxString  path = key( aProjectFile );
    std::scoped_lock lock( m_mutex );

    for( const auto& [owner, answer] : m_convert )
    {
        if( answer.first == path )
            return answer.second;
    }

    return std::nullopt;
}


bool TRACKED_FILES::isReadOnly( const wxString& aKey ) const
{
    bool readOnlyProject = false;
    bool editableProject = false;

    for( const auto& [owner, document] : m_documents )
    {
        if( document.readOnly && document.files.contains( aKey ) )
            return true;

        if( document.projectFile == aKey )
            ( document.readOnly ? readOnlyProject : editableProject ) = true;
    }

    return readOnlyProject && !editableProject;
}


wxString TRACKED_FILES::ProjectDamage( const std::string& aContent )
{
    if( aContent.find_first_not_of( " \t\r\n" ) == std::string::npos
        || nlohmann::json::accept( aContent, true /* ignore comments */ ) )
    {
        return wxEmptyString;
    }

    if( aContent.starts_with( "<<<<<<< " ) || aContent.find( "\n<<<<<<< " ) != std::string::npos )
        return _( "It has the conflict markers of a merge in it." );

    return _( "It is damaged or incomplete." );
}


wxString TRACKED_FILES::Refusal( const wxString& aPath ) const
{
    const wxString   path = key( aPath );
    std::scoped_lock lock( m_mutex );

    return refusedReason( path );
}


wxString TRACKED_FILES::refusedReason( const wxString& aKey ) const
{
    if( auto it = m_files.find( aKey ); it != m_files.end() && !it->second.damage.IsEmpty() )
        return it->second.damage;

    for( const auto& [owner, document] : m_documents )
    {
        if( auto it = document.refused.find( aKey ); it != document.refused.end() )
            return it->second;
    }

    return wxEmptyString;
}


bool TRACKED_FILES::IsReadOnly( const wxString& aPath ) const
{
    const wxString  path = key( aPath );
    std::scoped_lock lock( m_mutex );

    return isReadOnly( path );
}


wxString TRACKED_FILES::RefusalMessage( const wxString& aPath )
{
    const TRACKED_FILES& self = Instance();
    wxString             reason;

    {
        const wxString  path = self.key( aPath );
        std::scoped_lock lock( self.m_mutex );

        if( self.isReadOnly( path ) )
        {
            return wxString::Format( _( "'%s' has not been written: it is in an older file format and open "
                                        "read-only." ),
                                     aPath );
        }

        reason = self.refusedReason( path );
    }

    if( !reason.IsEmpty() )
    {
        return wxString::Format( _( "'%s' has not been written, because it is not loaded as it is on disk. %s" ),
                                 aPath, reason );
    }

    return wxString::Format( _( "'%s' was changed on disk by another program since KiCad last read or wrote it. "
                                "It has not been overwritten." ),
                             aPath );
}
