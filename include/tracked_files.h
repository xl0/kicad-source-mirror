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

#ifndef TRACKED_FILES_H
#define TRACKED_FILES_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <kicommon.h>
#include <wx/string.h>

/**
 * What this process last read from, or wrote to, the files of its open documents.
 *
 * Every writer of such a file replaces it with Replace() or Write(), so that no save of any kind
 * overwrites something it has never seen.  Files nobody tracks are not affected.  The class is
 * thread safe.
 */
class KICOMMON_API TRACKED_FILES
{
public:
    enum class STATE
    {
        UNTRACKED,
        SAME,       ///< The disk holds what we last read or wrote
        CHANGED,    ///< Somebody else wrote the file
        MISSING     ///< Somebody else removed the file
    };

    /// Files that are never written, each with the reason.
    using REFUSED = std::map<wxString, wxString>;

    static TRACKED_FILES& Instance();

    /**
     * Record that the open document corresponds to @p aContent on disk.
     *
     * @param aContent is the file's bytes, or nullopt when there is no such file.
     * @param aSerialized is what a save of the unedited document would write, if known.  It
     *                    differs from @p aContent when loading normalizes something; a save that
     *                    would write just this is skipped, since nobody edited the document.
     */
    void Track( const wxString& aPath, std::optional<std::string> aContent, const std::string& aSerialized = {} );

    void Untrack( const wxString& aPath );

    bool IsTracked( const wxString& aPath ) const;

    /// Set the unedited document's serialized form, see Track().
    void SetSerialized( const wxString& aPath, const std::string& aSerialized );

    bool HasSerialized( const wxString& aPath ) const;

    /// @return true if @p aPayload is what the document held when it was last read or written.
    bool IsUnedited( const wxString& aPath, const std::string& aPayload ) const;

    /// Compare with the disk.  Cheap while the file's size and time stay as they were.
    STATE Check( const wxString& aPath );

    /// The bytes last read or written, at most @p aMaxSize of them; empty if untracked or missing then.
    std::string KnownContent( const wxString& aPath, size_t aMaxSize = std::string::npos ) const;

    /**
     * Reads the file rather than trust its time.
     *
     * @return true if @p aPath may be written: it is untracked or still what we know, and neither
     *         read-only nor refused.
     */
    bool MayReplace( const wxString& aPath );

    /**
     * Put a temp file, complete, closed and beside the file, in the place of @p aPath if
     * MayReplace().  Where files can be exchanged, one written in the last moment is put back.
     *
     * @param aContent is what the temp file holds.
     * @param aError is the reason for a failure.
     * @return false if it failed.  The temp file may be left then, for the caller to remove.
     */
    bool Replace( const wxString& aTempPath, const wxString& aPath, const std::string& aContent, wxString& aError );

    /// Write a file atomically, as Replace() does.  Leaves nothing behind on failure.
    bool Write( const wxString& aPath, const std::string& aContent, wxString& aError );

    /**
     * While one exists, the first Replace() on this thread asks @p aMayStart right before it, and
     * fails if that says no.  Later ones don't ask: what has begun had better be completed.
     */
    class KICOMMON_API START_CHECK
    {
    public:
        explicit START_CHECK( std::function<bool()> aMayStart );
        ~START_CHECK();
    };

    /**
     * Tell about an open document.  Nobody in this process can write the files of a read-only one,
     * nor the project file while all open documents of the project are.
     *
     * @param aOwner has the document open.  A second call for it replaces the first.
     * @param aRefused are single files that must not be written.
     */
    void NoteDocument( const void* aOwner, const std::vector<wxString>& aFiles, const wxString& aProjectFile,
                       bool aReadOnly, const REFUSED& aRefused = {} );
    void DropDocument( const void* aOwner );
    bool IsReadOnly( const wxString& aPath ) const;

    /// The user's answer whether to convert files in an older format, which holds for a project as
    /// long as one of the owners it was noted for has a document open.
    void                NoteConvert( const void* aOwner, const wxString& aProjectFile, bool aConvert );
    std::optional<bool> GetConvert( const wxString& aProjectFile ) const;

    /**
     * @return the whole file, or nullopt if there is none or it could not be read to its end.
     *         Tracked with nullopt, a file that does exist counts as changed and is never written.
     */
    static std::optional<std::string> ReadFile( const wxString& aPath );

    /// @throw IO_ERROR if @p aContent, from ReadFile(), is missing although there is such a file.
    static void CheckRead( const wxString& aPath, const std::optional<std::string>& aContent );

    /**
     * ReadFile() for a loader of documents.  While a READS exists, the bytes are kept for
     * TakeRead(), so that a document is tracked with just what it was made from.
     *
     * @throw IO_ERROR if the file can't be read.
     */
    static std::string ReadForLoading( const wxString& aPath );

    using CONTENTS = std::map<wxString, std::string>;

    class KICOMMON_API READS
    {
    public:
        READS();
        ~READS();

        /// What was read and not taken yet.
        CONTENTS All() const;

        /// Until the last READS is gone, ReadForLoading() returns these for their files, so that a load gets just what
        /// was found to be loadable, whatever another program writes meanwhile.
        void Reuse( CONTENTS aContents );
    };

    /// True after READS::Reuse() with any contents.
    bool IsReusing() const;

    /// What ReadForLoading() last read from the file, once, or nothing if it did not.
    std::optional<std::string> TakeRead( const wxString& aPath );

    /// When the file last came to be what it is, which a preserved modification time doesn't hide.
    static std::optional<std::chrono::system_clock::time_point> ChangeTime( const wxString& aPath );

    /// The files of a project that no document is made of, whether they exist or not: the one given,
    /// the custom design rules and the library tables.
    static std::vector<wxString> ProjectFiles( const wxString& aProjectFile );

    /// The message for a save refused by MayReplace().
    static wxString RefusalMessage( const wxString& aPath );

    /**
     * Why a file is never written, or empty.  This is so for the files a document was noted to
     * refuse, and for a project file as long as what was read of it is damaged: KiCad then works
     * with default settings, which must not get into the file.
     */
    wxString Refusal( const wxString& aPath ) const;

    /// What is wrong with a project file of this content, or empty.  One without any content is fine.
    static wxString ProjectDamage( const std::string& aContent );

private:
    struct STAMP
    {
        std::int64_t  changed = 0;     ///< The later of modification and status change
        std::int64_t  modified = 0;
        std::uint64_t size = 0;
        std::uint64_t inode = 0;
        bool          exists = false;  ///< Alone if nothing else could be found out

        bool operator==( const STAMP& ) const = default;

        /// Unlike the time of the status change, these survive a rename.
        bool SameFile( const STAMP& aOther ) const
        {
            return exists && aOther.exists && changed != 0 && inode == aOther.inode && modified == aOther.modified
                   && size == aOther.size;
        }
    };

    struct ENTRY
    {
        std::optional<std::string> content;
        std::string                serialized;
        wxString                   damage;     ///< See ProjectDamage()
        STAMP                      stamp;     ///< Of the disk file last found to hold content

        /// When the stamp was first seen.  File times advance in steps, so a write right after it may
        /// leave the same stamp, and the content is compared once more when that is over.
        std::chrono::steady_clock::time_point stamped;
        bool                                  settled = false;
    };

    struct DOCUMENT
    {
        std::set<wxString> files;
        REFUSED            refused;
        wxString           projectFile;
        bool               readOnly = false;
    };

    static STAMP    stampOf( const wxString& aPath );
    static wxString target( const wxString& aPath );        ///< The file a path leads to now
    wxString        key( const wxString& aPath ) const;     ///< The file it led to when it was tracked
    bool            isReadOnly( const wxString& aKey ) const;
    wxString        refusedReason( const wxString& aKey ) const;
    bool            holdsKnown( const wxString& aKey, ENTRY& aEntry );

    mutable std::recursive_mutex    m_mutex;
    std::map<wxString, ENTRY>       m_files;
    std::map<wxString, wxString>    m_links;        ///< Tracked paths that are symlinks, and their files
    std::map<const void*, DOCUMENT> m_documents;

    int                             m_reading = 0;
    CONTENTS                        m_reads;
    CONTENTS                        m_reused;

    std::map<const void*, std::pair<wxString, bool>> m_convert;     ///< Project file and answer
};

#endif // TRACKED_FILES_H
