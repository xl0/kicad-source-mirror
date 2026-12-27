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

#include <live_files.h>

#include <algorithm>
#include <cstdlib>
#include <utility>

#include <nlohmann/json.hpp>
#include <wx/app.h>
#include <wx/button.h>
#include <wx/datetime.h>
#include <wx/dialog.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/utils.h>

#include <api/api_change_scope.h>
#include <confirm.h>
#include <dialog_shim.h>
#include <eda_base_frame.h>
#include <ki_exception.h>
#include <kidialog.h>
#include <kiplatform/io.h>
#include <kiway.h>
#include <kiway_player.h>
#include <libraries/library_manager.h>
#include <local_history.h>
#include <lockfile.h>
#include <mail_type.h>
#include <mdw/client/mdw_client.h>
#include <pgm_base.h>
#include <project.h>
#include <project/project_file.h>
#include <settings/common_settings.h>
#include <settings/settings_manager.h>
#include <tool/tool_dispatcher.h>
#include <trace_helpers.h>
#include <tracked_files.h>
#include <widgets/wx_infobar.h>
#include <wildcards_and_files_ext.h>

using namespace std::chrono_literals;

/// Changed files are left alone until none of them has changed for this long
static constexpr auto SETTLE_TIME = 300ms;

/// A removed file may be about to be written again
static constexpr auto SETTLE_TIME_MISSING = 2s;

/// Git removes its lock when all files are in place; one left over from a crash is ignored after this
static constexpr auto GIT_LOCK_PATIENCE = 60s;

/// A file that can't be read is mentioned after this: it may still be being written
static constexpr auto UNREADABLE_PATIENCE = 3s;

/// Saving stalls the editor, so an autosave prefers a pause in the input this long, or this many
/// times as long as saving took before ...
static constexpr auto INPUT_PAUSE = 500ms;
static constexpr int  INPUT_PAUSE_FACTOR = 4;

/// ... but edits that go on and on are saved at least this often, or with a big document so that
/// saving takes up no more than this part of the time
static constexpr auto LONGEST_DELAY = 10s;
static constexpr int  LONGEST_DELAY_FACTOR = 20;

static constexpr auto RETRY_FAILED_SAVE = 10s;

/// A file that can be read and still not be opened is left alone this long, unless it changes
static constexpr auto RETRY_FAILED_LOAD = 60s;

/// An API commit open this long, with edits waiting to be saved, is worth a word
static constexpr auto COMMIT_PATIENCE = 60s;


static wxString nameList( const std::vector<wxString>& aFiles )
{
    wxString names = wxFileName( aFiles.front() ).GetFullName();

    if( aFiles.size() > 1 )
        names = wxString::Format( _( "%s (and %d more)" ), names, (int) aFiles.size() - 1 );

    return names;
}


static bool contains( const std::vector<wxString>& aFiles, const wxString& aPath )
{
    return std::find( aFiles.begin(), aFiles.end(), aPath ) != aFiles.end();
}


static std::map<wxString, std::string> knownContents( const std::vector<wxString>& aFiles )
{
    std::map<wxString, std::string> contents;

    for( const wxString& path : aFiles )
        contents[path] = TRACKED_FILES::Instance().KnownContent( path );

    return contents;
}


/// Whether the disk holds what this process has just written to each file, rather than read from it
static bool areWritten( const std::vector<wxString>& aFiles )
{
    TRACKED_FILES& tracked = TRACKED_FILES::Instance();

    return std::all_of( aFiles.begin(), aFiles.end(),
                        [&]( const wxString& aPath )
                        {
                            return tracked.HasSerialized( aPath )
                                   && TRACKED_FILES::ReadFile( aPath ) == tracked.KnownContent( aPath );
                        } );
}


/// Who somebody else is that took over the lock of an open document, or empty
static wxString lockHolder( const wxString& aPath )
{
    LOCKFILE lock = LOCKFILE::Inspect( aPath );

    return lock.IsLockedByMe() ? wxString()
                               : wxString::Format( _( "'%s' at '%s'" ), lock.GetUsername(), lock.GetHostname() );
}


static bool isRulesFile( const wxString& aPath )
{
    return wxFileName( aPath ).GetExt() == FILEEXT::DesignRulesFileExtension;
}


/// The format version of a tracked schematic or board file as last read or written, 0 if it tells
/// none.  Nothing for a legacy format, whose files are never written, or an unread file.
static std::optional<int> formatVersion( const wxString& aPath )
{
    const wxString ext = wxFileName( aPath ).GetExt();

    if( ext != FILEEXT::KiCadSchematicFileExtension && ext != FILEEXT::KiCadPcbFileExtension )
        return std::nullopt;

    // The version is the first thing in the file
    const std::string head = TRACKED_FILES::Instance().KnownContent( aPath, 256 );
    const std::string token = "(version ";
    const size_t      pos = head.find( token );

    if( head.empty() )
        return std::nullopt;

    return pos == std::string::npos ? 0 : std::atoi( head.c_str() + pos + token.size() );
}


/// Reject a file cut short, which for a format of nested parentheses always shows
static void checkParentheses( const wxString& aPath, const std::string& aContent )
{
    int  depth = 0;
    bool quoted = false;
    bool any = false;

    for( size_t i = 0; i < aContent.size(); ++i )
    {
        const char c = aContent[i];

        if( quoted )
        {
            if( c == '\\' )
                ++i;
            else if( c == '"' )
                quoted = false;
        }
        else if( c == '"' )
        {
            quoted = true;
        }
        else if( c == '(' )
        {
            ++depth;
            any = true;
        }
        else if( c == ')' && --depth < 0 )
        {
            break;
        }
    }

    if( depth != 0 || quoted || !any )
        THROW_IO_ERRORF( _( "'%s' is incomplete." ), aPath );
}


LIVE_FILES::LIVE_FILES( EDA_BASE_FRAME& aFrame, std::unique_ptr<LIVE_DOCUMENT> aDocument, bool aProjectClean ) :
        m_frame( aFrame ),
        m_document( std::move( aDocument ) ),
        m_projectClean( aProjectClean )
{
    LIVE_EDITORS::Instance().Add( this );
}


LIVE_FILES::~LIVE_FILES()
{
    LIVE_EDITORS::Instance().Remove( this );
    TRACKED_FILES::Instance().DropDocument( this );

    for( const wxString& path : m_tracked )
        TRACKED_FILES::Instance().Untrack( path );
}


LIVE_FILES::LOADING::LOADING( LIVE_FILES* aFiles ) :
        m_files( aFiles )
{
    if( m_files )
        m_files->BeginLoading();
}


LIVE_FILES::LOADING::~LOADING()
{
    if( m_files )
        m_files->EndLoading();
}


void LIVE_FILES::BeginLoading()
{
    if( m_loading++ > 0 )
        return;

    // For the first load it was found out before the frame was made
    if( !m_tracked.empty() )
    {
        m_document->SyncProject();
        m_projectClean = IsProjectClean( m_frame.Prj() );
    }
}


bool LIVE_FILES::IsProjectClean( PROJECT& aProject )
{
    return aProject.IsNullProject()
           || !TRACKED_FILES::Instance().HasSerialized( aProject.GetProjectFullName() )
           || TRACKED_FILES::Instance().IsUnedited( aProject.GetProjectFullName(),
                                                    aProject.GetProjectFile().SerializeToString() );
}


void LIVE_FILES::ApplyProjectDefault( PROJECT& aProject, const std::function<void()>& aChange )
{
    const bool clean = IsProjectClean( aProject );

    aChange();

    if( clean && TRACKED_FILES::Instance().HasSerialized( aProject.GetProjectFullName() ) )
    {
        TRACKED_FILES::Instance().SetSerialized( aProject.GetProjectFullName(),
                                                 aProject.GetProjectFile().SerializeToString() );
    }
}


wxString LIVE_FILES::RefuseWindowlessSave( const PROJECT& aProject, LOCAL_HISTORY* aHistory,
                                           const wxString& aExtension )
{
    if( aProject.IsNullProject() )
        return wxEmptyString;

    if( !aProject.IsReadOnly() || aProject.HoldsLock() )
        return aHistory ? aHistory->UndecidedAutosaves( aProject.GetProjectPath(), aExtension ) : wxString();

    return wxString::Format( _( "The project '%s' is read-only here, because it was open in another KiCad when it was "
                                "opened. Nothing has been written. Close it there and open it here again, or save "
                                "under another name." ),
                             aProject.GetProjectFullName() );
}


wxString LIVE_FILES::ProjectSaveError( PROJECT& aProject )
{
    TRACKED_FILES& tracked = TRACKED_FILES::Instance();
    const wxString path = aProject.GetProjectFullName();

    if( aProject.IsNullProject() )
        return wxEmptyString;

    const bool failed = aProject.GetProjectFile().LastSaveFailed();

    if( !failed && !aProject.IsReadOnly() )
        return wxEmptyString;

    // A document that has no project, or is to have none
    if( aProject.IsReadOnly() && aProject.HoldsLock() && !wxFileName::FileExists( path ) )
        return wxEmptyString;

    // A file that can't be written doesn't matter as long as there is nothing to write
    if( tracked.HasSerialized( path )
                ? tracked.IsUnedited( path, aProject.GetProjectFile().SerializeToString() )
                : !failed )
    {
        return wxEmptyString;
    }

    if( !tracked.MayReplace( path ) )
        return TRACKED_FILES::RefusalMessage( path );

    if( !failed )
    {
        return aProject.HoldsLock()
                       ? wxString::Format( _( "'%s' has not been written: it is write-protected." ), path )
                       : wxString::Format( _( "'%s' has not been written: the project is open in another KiCad." ),
                                           path );
    }

    return wxString::Format( _( "'%s' could not be written." ), path );
}


void LIVE_FILES::TrackLoaded( const std::map<wxString, std::string>& aSerialized,
                              const TRACKED_FILES::REFUSED&          aIncomplete )
{
    TRACKED_FILES& tracked = TRACKED_FILES::Instance();

    for( const auto& [path, serialized] : aSerialized )
    {
        std::optional<std::string> content = tracked.TakeRead( path );

        // A file that wasn't there to be loaded counts as changed if it is by now
        if( !content && !aIncomplete.contains( path ) )
            content = TRACKED_FILES::ReadFile( path );

        tracked.Track( path, std::move( content ), serialized );
    }
}


void LIVE_FILES::DocumentLoaded()
{
    TRACKED_FILES&                  tracked = TRACKED_FILES::Instance();
    std::map<wxString, std::string> serialized;

    m_incomplete = m_document->Incomplete();

    const std::vector<wxString> files = documentFiles();

    try
    {
        serialized = m_document->Serialize();
    }
    catch( const IO_ERROR& e )
    {
        // Only means that the first save writes files nobody edited
        wxLogTrace( traceAutoSave, wxS( "[live] cannot serialize: %s" ), e.What() );
    }

    for( const wxString& path : m_tracked )
        tracked.Untrack( path );

    m_tracked = std::set<wxString>( files.begin(), files.end() );

    for( const wxString& path : files )
        serialized.try_emplace( path );

    TrackLoaded( serialized, m_incomplete );
    m_kept.clear();

    // The project's other files are not reloaded with the document, so what is known of them stays
    for( const wxString& path : projectFiles() )
    {
        if( !tracked.IsTracked( path ) )
            tracked.Track( path, TRACKED_FILES::ReadFile( path ) );
    }

    // What the editor adds to the project file on loading is not an edit.  But there may have been
    // one before, made in another editor and not saved yet.
    if( !m_frame.Prj().IsNullProject() && m_projectClean )
    {
        m_document->SyncProject();
        tracked.SetSerialized( m_frame.Prj().GetProjectFullName(), m_frame.Prj().GetProjectFile().SerializeToString() );
    }

    const bool older = OlderFormat( files, m_document->FormatVersion() );

    if( older )
        m_document->ClearModified();

    setReadOnly( older );
    m_edited = false;
    m_owed = false;
    m_modifiedByLoad = !m_document->ModifiedFiles().empty();
    m_nextSaveAttempt = {};
}


void LIVE_FILES::DocumentModified()
{
    if( m_loading )
        return;

    m_lastEdit = CLOCK::now();

    if( !m_edited )
        m_firstEdit = m_lastEdit;

    m_edited = true;
}


void LIVE_FILES::DocumentSaved()
{
    m_edited = false;
    m_modifiedByLoad = false;
    m_waitNoted = false;
    m_nextSaveAttempt = {};

    writeOwedProject();

    // A manual save only tells about the document itself
    m_owed = !ProjectSaveError( m_frame.Prj() ).IsEmpty();

    trackNewFiles();
}


void LIVE_FILES::ProjectLoaded()
{
    m_kept.erase( ProjectFile() );
    m_projectOwed = false;
}


wxString LIVE_FILES::ProjectFile() const
{
    PROJECT& project = m_frame.Prj();

    return project.IsNullProject() ? wxString() : project.GetProjectFullName();
}


wxString LIVE_FILES::projectDamage() const
{
    const wxString path = ProjectFile();

    return path.IsEmpty() ? wxString() : TRACKED_FILES::Instance().Refusal( path );
}


bool LIVE_FILES::mayKeepMine( const std::vector<wxString>& aChanged ) const
{
    if( m_readOnly )
        return false;

    return std::none_of( aChanged.begin(), aChanged.end(),
                         [&]( const wxString& aPath )
                         {
                             // What is open is only a part of the file, or default settings
                             if( !TRACKED_FILES::Instance().Refusal( aPath ).IsEmpty() )
                                 return true;

                             // A merge has to be finished where it was begun
                             return aPath == ProjectFile()
                                    && !TRACKED_FILES::ProjectDamage(
                                                TRACKED_FILES::ReadFile( aPath ).value_or( std::string() ) )
                                                .IsEmpty();
                         } );
}


std::vector<wxString> LIVE_FILES::documentFiles() const
{
    std::vector<wxString> files = m_document->Files();

    for( const auto& [path, reason] : m_incomplete )
    {
        if( !contains( files, path ) )
            files.push_back( path );
    }

    return files;
}


std::vector<wxString> LIVE_FILES::projectFiles() const
{
    std::vector<wxString> files;

    if( m_frame.Prj().IsNullProject() )
        return files;

    for( const wxString& path : TRACKED_FILES::ProjectFiles( m_frame.Prj().GetProjectFullName() ) )
    {
        if( !isRulesFile( path ) || m_document->UsesRules() )
            files.push_back( path );
    }

    return files;
}


void LIVE_FILES::trackNewFiles()
{
    const std::vector<wxString> files = documentFiles();
    std::vector<wxString>       added;

    // The project may have been saved under another name.  Tracks its own file itself.
    for( const wxString& path : projectFiles() )
    {
        if( path != ProjectFile() && !TRACKED_FILES::Instance().IsTracked( path ) )
            TRACKED_FILES::Instance().Track( path, TRACKED_FILES::ReadFile( path ) );
    }

    // Sheets added, or a document saved under another name, since the document was loaded
    for( const wxString& path : files )
    {
        if( m_tracked.insert( path ).second )
        {
            TRACKED_FILES::Instance().Track( path, TRACKED_FILES::ReadFile( path ) );
            added.push_back( path );
        }
    }

    if( added.empty() )
        return;

    // The user put an old sheet into a current schematic, so the next save writes it as a part of that
    if( !m_readOnly && OlderFormat( added, m_document->FormatVersion() ) )
        preserve( knownContents( added ), _( "Before converting to the current file format" ), KEEP::FOR_GOOD );

    m_incomplete = m_document->Incomplete();
    setReadOnly( m_readOnly && OlderFormat( files, m_document->FormatVersion() ) );
}


bool LIVE_FILES::OlderFormat( const std::vector<wxString>& aFiles, int aVersion )
{
    return std::any_of( aFiles.begin(), aFiles.end(),
                        [&]( const wxString& aPath )
                        {
                            return formatVersion( aPath ).value_or( aVersion ) < aVersion;
                        } );
}


void LIVE_FILES::syncEditors()
{
    m_document->SyncProject();

    for( LIVE_EDITOR* editor : LIVE_EDITORS::Instance().Others( this ) )
        editor->SyncProject();
}


void LIVE_FILES::ensureProjectBaseline()
{
    PROJECT&       project = m_frame.Prj();
    TRACKED_FILES& tracked = TRACKED_FILES::Instance();

    // Whoever reloads the project file leaves its serialized form open, since each editor adds to it
    if( project.IsNullProject() || tracked.HasSerialized( project.GetProjectFullName() )
        || !tracked.IsTracked( project.GetProjectFullName() ) )
    {
        return;
    }

    syncEditors();
    tracked.SetSerialized( project.GetProjectFullName(), project.GetProjectFile().SerializeToString() );
}


std::vector<wxString> LIVE_FILES::changedFiles()
{
    TRACKED_FILES&        tracked = TRACKED_FILES::Instance();
    std::vector<wxString> changed;

    for( const std::vector<wxString>& files : { projectFiles(), documentFiles() } )
    {
        for( const wxString& path : files )
        {
            TRACKED_FILES::STATE state = tracked.Check( path );

            if( state == TRACKED_FILES::STATE::CHANGED || state == TRACKED_FILES::STATE::MISSING )
                changed.push_back( path );
        }
    }

    return changed;
}


bool LIVE_FILES::gitIsWriting()
{
    wxFileName dir = wxFileName::DirName( m_frame.Prj().GetProjectPath() );

    while( dir.IsOk() )
    {
        wxString git = dir.GetPathWithSep() + wxS( ".git" );

        if( wxFileName::FileExists( git ) )
        {
            // A worktree or a submodule: the file names the directory
            wxString line = wxString::FromUTF8( TRACKED_FILES::ReadFile( git ).value_or( std::string() ) );

            if( line.StartsWith( wxS( "gitdir: " ), &line ) )
            {
                wxFileName target = wxFileName::DirName( line.Trim() );
                target.MakeAbsolute( dir.GetPath() );
                git = target.GetPath();
            }
        }

        if( wxFileName::DirExists( git ) )
        {
            const auto now = CLOCK::now();
            const auto created = TRACKED_FILES::ChangeTime( git + wxFILE_SEP_PATH + wxS( "index.lock" ) );

            if( !created )
                break;

            if( !m_gitLockSeen )
                m_gitLockSeen = now;

            return now - *m_gitLockSeen < GIT_LOCK_PATIENCE
                   && std::chrono::system_clock::now() - *created < GIT_LOCK_PATIENCE;
        }

        if( dir.GetDirCount() == 0 )
            break;

        dir.RemoveLastDir();
    }

    m_gitLockSeen.reset();
    return false;
}


bool LIVE_FILES::busy() const
{
    if( !m_frame.IsEnabled() || m_document->Busy() || m_document->CommitOpen() )
        return true;

    // On GTK a modal dialog leaves the frame enabled
    for( wxWindow* window : wxTopLevelWindows )
    {
        if( wxDialog* dialog = dynamic_cast<wxDialog*>( window ); dialog && dialog->IsShown() && dialog->IsModal() )
            return true;
    }

    return false;
}


bool LIVE_FILES::projectIdle() const
{
    const std::vector<LIVE_EDITOR*> others = LIVE_EDITORS::Instance().Others( this );

    return !busy() && std::all_of( others.begin(), others.end(),
                                   []( const LIVE_EDITOR* aEditor )
                                   {
                                       return aEditor->Idle();
                                   } );
}


bool LIVE_FILES::othersUnsaved() const
{
    const std::vector<LIVE_EDITOR*> others = LIVE_EDITORS::Instance().Others( this );

    return std::any_of( others.begin(), others.end(),
                        []( const LIVE_EDITOR* aEditor )
                        {
                            return aEditor->Unsaved();
                        } );
}


bool LIVE_FILES::edited() const
{
    // An edit that was undone some other way than by the undo command may leave nothing modified
    return m_owed || ( m_edited && !m_document->ModifiedFiles().empty() );
}


wxString LIVE_FILES::LoadBlocker() const
{
    for( wxWindow* window : wxTopLevelWindows )
    {
        const DIALOG_SHIM* dialog = dynamic_cast<const DIALOG_SHIM*>( window );

        if( !dialog || !dialog->IsShown() || !dialog->HoldsUnappliedInput() )
            continue;

        for( const wxWindow* parent = dialog->GetParent(); parent; parent = parent->GetParent() )
        {
            if( parent == &m_frame )
            {
                wxString title = dialog->GetTitle();
                title.StartsWith( wxS( "*" ), &title );
                return wxString::Format( _( "'%s' is closed" ), title );
            }
        }
    }

    return m_document->LoadBlocker();
}


bool LIVE_FILES::projectWritable() const
{
    PROJECT& project = m_frame.Prj();

    return !project.IsNullProject() && !project.IsReadOnly()
           && !TRACKED_FILES::Instance().IsReadOnly( project.GetProjectFullName() );
}


std::string LIVE_FILES::editedProject()
{
    PROJECT& project = m_frame.Prj();

    if( project.IsNullProject() )
        return {};

    syncEditors();

    std::string content = project.GetProjectFile().SerializeToString();

    if( TRACKED_FILES::Instance().IsUnedited( project.GetProjectFullName(), content ) )
        content.clear();

    return content;
}


bool LIVE_FILES::projectEdited()
{
    return projectWritable() && !editedProject().empty();
}


void LIVE_FILES::writeOwedProject()
{
    if( !m_projectOwed || !projectWritable() )
        return;

    PROJECT_FILE& project = m_frame.Prj().GetProjectFile();

    // Nothing in it may have been edited, and it is the file that differs
    project.SaveToFile( m_frame.Prj().GetProjectPath(), true );
    m_projectOwed = project.LastSaveFailed();
}


void LIVE_FILES::Tick()
{
    if( m_loading || m_frame.IsClosing() || m_document->Files().empty() )
        return;

    // Asked before the window is shown, the canvas would be drawn without having been realized
    if( m_ask && m_frame.IsShownOnScreen() )
    {
        m_ask = false;
        m_frame.CallAfter(
                [this]()
                {
                    askToConvert();
                } );
    }

    trackNewFiles();

    // Edits that didn't come through OnModify()
    if( !m_edited && !m_modifiedByLoad && !m_document->ModifiedFiles().empty() )
        DocumentModified();

    if( !edited() && !othersUnsaved() )
        ensureProjectBaseline();

    std::vector<wxString> changed = changedFiles();

    if( !changed.empty() )
    {
        handleChange( changed );
        return;
    }

    m_changeStamp.clear();
    m_readableStamp.clear();
    m_checked.clear();

    if( m_readOnly )
    {
        keepReadOnly();
        return;
    }

    m_choice = CHOICE::NONE;

    if( m_incomplete.empty() && projectDamage().IsEmpty() )
        dismiss();
    else
        showIncomplete();

    if( !m_frame.Kiway().LocalHistory().LastCommitFailed() )
    {
        m_historyNoted = false;
    }
    else if( !m_historyNoted )
    {
        m_historyNoted = true;
        showNote( _( "The local history cannot be written, so earlier states of your files are not kept there. What "
                     "another program's version replaces is put in a copy beside the file." ),
                  wxICON_WARNING );
    }

    autosave();
}


bool LIVE_FILES::readable( const std::vector<wxString>& aChanged, bool aDocumentChanged, bool aProjectChanged,
                           bool aTell )
{
    const auto start = CLOCK::now();

    if( start < m_nextCheck )
        return false;

    wxString reason;

    try
    {
        for( const wxString& path : aChanged )
        {
            std::optional<std::string> content = TRACKED_FILES::ReadFile( path );
            TRACKED_FILES::CheckRead( path, content );

            if( path == ProjectFile() )
                std::ignore = nlohmann::json::parse( content.value_or( std::string() ), nullptr, true, true );
            else if( content && !isRulesFile( path ) )
                checkParentheses( path, *content );
        }

        TRACKED_FILES::READS reads;

        // It may not take part in the check, but does in the load
        if( aProjectChanged )
            std::ignore = TRACKED_FILES::ReadForLoading( ProjectFile() );

        if( aDocumentChanged || aProjectChanged )
            checkComplete( !aDocumentChanged );

        if( aProjectChanged )
        {
            for( LIVE_EDITOR* editor : LIVE_EDITORS::Instance().Others( this ) )
                editor->CheckProjectLoadable();
        }

        m_checked = reads.All();
        return true;
    }
    catch( const IO_ERROR& e )
    {
        reason = e.Problem();
    }
    catch( const std::exception& e )
    {
        reason = wxString::FromUTF8( e.what() );
    }

    // Trying may take long, and shouldn't take up more than a small part of the time
    m_nextCheck = CLOCK::now() + std::max<CLOCK::duration>( 1s, 5 * ( CLOCK::now() - start ) );
    wxLogTrace( traceAutoSave, wxS( "[live] unreadable: %s" ), reason );

    if( aTell && start - m_changeSeen >= UNREADABLE_PATIENCE )
    {
        showState( wxString::Format( _( "%s was changed by another program and cannot be loaded as it is. What you "
                                        "have open is kept, and is not saved over it. (%s)" ),
                                     nameList( aChanged ), reason.BeforeFirst( '\n' ) ),
                   mayKeepMine( aChanged ) ? KEEP_BUTTON : NO_BUTTONS );
    }

    return false;
}


void LIVE_FILES::handleChange( const std::vector<wxString>& aChanged )
{
    const auto                  now = CLOCK::now();
    const wxString              projectFile = m_frame.Prj().GetProjectFullName();
    const std::vector<wxString> files = documentFiles();

    std::string stamp;
    bool        missing = false;
    bool        present = false;            // Of the files that make up the document
    bool        projectMissing = false;
    bool        documentChanged = false;
    bool        projectChanged = false;
    const int   keepButton = mayKeepMine( aChanged ) ? KEEP_BUTTON : NO_BUTTONS;

    for( const wxString& path : aChanged )
    {
        auto       changeTime = TRACKED_FILES::ChangeTime( path );
        const bool ofDocument = contains( files, path );

        stamp += path.utf8_string() + '\n'
                 + ( changeTime ? std::to_string( changeTime->time_since_epoch().count() ) : std::string( "-" ) ) + '\n'
                 + std::to_string( wxFileName::GetSize( path ).GetValue() ) + '\n';

        // Rules and library tables may come and go
        if( ofDocument || path == projectFile )
            ( changeTime ? present : missing ) = true;

        projectMissing |= !changeTime && path == projectFile;
        documentChanged |= ofDocument;
        projectChanged |= path == projectFile;
    }

    if( stamp != m_changeStamp )
    {
        m_changeStamp = stamp;
        m_checked.clear();
        m_changeSeen = now;
        m_nextCheck = now;
        m_nextLoadAttempt = now;
        m_choice = CHOICE::NONE;    // It was made for another version of the files
        return;
    }

    if( now - m_changeSeen < ( missing ? SETTLE_TIME_MISSING : SETTLE_TIME ) )
        return;

    if( gitIsWriting() )
        return;

    // The editor with unsaved edits decides about the project file, and this one follows
    if( projectChanged && !edited() && othersUnsaved() )
    {
        showState( wxString::Format( _( "%s was changed by another program, and another editor of this project has "
                                        "unsaved edits. Choose there which to keep." ),
                                     nameList( aChanged ) ),
                   NO_BUTTONS );
        return;
    }

    const bool isBusy = !projectIdle();

    if( m_choice == CHOICE::KEEP_MINE && !isBusy )
    {
        m_choice = CHOICE::NONE;
        keepMine( aChanged );
        return;
    }

    const bool rootThere = !projectMissing && wxFileName::FileExists( files.front() );

    // Whoever removes or renames a sheet on purpose changes the one it is placed on as well
    if( !isBusy && m_readableStamp != stamp && ( !missing || ( present && rootThere ) ) )
    {
        // Acted on in the next round, when the stamp shows whether anything changed meanwhile
        if( readable( aChanged, documentChanged, projectChanged, !missing ) )
        {
            m_readableStamp = stamp;
            return;
        }

        if( !missing )
            return;
    }

    if( missing && m_readableStamp != stamp && !( m_choice == CHOICE::LOAD_FILES && rootThere ) )
    {
        showState( wxString::Format( _( "%s was removed or renamed by another program. It is still open here, but is "
                                        "no longer saved." ),
                                     nameList( aChanged ) ),
                   keepButton | ( rootThere ? LOAD_BUTTON : NO_BUTTONS ) );
        return;
    }

    // Settings of a read-only project can't be saved, so there is no choice, but they are put away
    const bool        knowsEdits = projectWritable() || TRACKED_FILES::Instance().HasSerialized( projectFile );
    const std::string settings = projectChanged && !isBusy && knowsEdits ? editedProject() : std::string();
    const bool        projectInvolved = !settings.empty() && projectWritable();
    const bool        automatic = Pgm().GetCommonSettings()->m_System.file_auto_reload;
    bool              isEdited = Unsaved() || projectInvolved;
    wxString          blocker = LoadBlocker();

    if( projectChanged )
    {
        for( LIVE_EDITOR* editor : LIVE_EDITORS::Instance().Others( this ) )
        {
            if( blocker.IsEmpty() )
                blocker = editor->LoadBlocker();
        }
    }

    if( isEdited && automatic && !isBusy && !projectInvolved && m_choice == CHOICE::NONE
        && now >= std::max( m_nextLoadAttempt, m_nextSaveAttempt )
        && Pgm().GetCommonSettings()->m_System.file_autosave != FILE_AUTOSAVE::OFF )
    {
        // Edits to files other than those that changed can simply be saved first
        std::vector<wxString> modified = m_document->ModifiedFiles();

        bool apart = std::none_of( modified.begin(), modified.end(),
                                   [&]( const wxString& aPath )
                                   {
                                       return contains( aChanged, aPath );
                                   } );

        if( apart && SaveNow() )
        {
            isEdited = false;

            // Loading the project file can make another editor load its document, so that one has
            // to save its edits as well.  It does in its own turn.
            if( projectChanged && othersUnsaved() )
                return;
        }
    }

    const bool isChosen = m_choice == CHOICE::LOAD_FILES;

    if( !isBusy && blocker.IsEmpty() && ( isChosen || ( automatic && !isEdited && now >= m_nextLoadAttempt ) ) )
    {
        CONTENTS mine;
        wxString where;
        m_choice = CHOICE::NONE;

        // Should one of these fail, it isn't tried over and over
        m_readableStamp.clear();
        m_nextCheck = now + RETRY_FAILED_SAVE;

        if( isEdited )
        {
            try
            {
                mine = m_document->Serialize();
            }
            catch( const IO_ERROR& e )
            {
                showNote( wxString::Format( _( "Nothing was loaded, because your edits could not be kept: %s" ),
                                            e.Problem() ),
                          wxICON_ERROR );
                return;
            }
        }

        if( !settings.empty() )
            mine[projectFile] = settings;

        if( !mine.empty() )
        {
            where = preserve( mine, _( "Unsaved edits, before loading files changed by another program" ),
                              KEEP::FOR_GOOD );

            if( where.IsEmpty() )
                return;
        }

        // A project file with another list of sheets makes the schematic editor load them again
        if( projectChanged )
        {
            for( LIVE_EDITOR* editor : LIVE_EDITORS::Instance().Others( this ) )
            {
                if( editor->Unsaved() && !editor->PreserveEdits() )
                    return;
            }
        }

        m_readableStamp = stamp;
        m_nextCheck = now;

        loadFiles( aChanged, where );
        return;
    }

    if( now < m_nextLoadAttempt )
    {
        showState( wxString::Format( _( "%s was changed by another program, but could not be loaded. What you have "
                                        "open is kept, and is not saved over it. (%s)" ),
                                     nameList( aChanged ), m_loadError ),
                   keepButton | LOAD_BUTTON );
    }
    else if( !isBusy && !blocker.IsEmpty() && ( isChosen || ( automatic && !isEdited ) ) )
    {
        showState( wxString::Format( _( "%s was changed by another program, and is loaded once %s." ),
                                     nameList( aChanged ), blocker ),
                   keepButton );
    }
    else if( isEdited )
    {
        showState( wxString::Format( _( "%s was changed by another program while you have unsaved edits. Nothing is "
                                        "saved or loaded until you choose; the other version goes to the local "
                                        "history." ),
                                     nameList( aChanged ) ),
                   keepButton | LOAD_BUTTON );
    }
    else if( isBusy )
    {
        showState( wxString::Format( _( "%s was changed by another program, and is loaded when the current operation "
                                        "ends without an edit." ),
                                     nameList( aChanged ) ),
                   NO_BUTTONS );
    }
    else
    {
        showState( wxString::Format( _( "%s was changed by another program." ), nameList( aChanged ) ),
                   keepButton | LOAD_BUTTON );
    }
}


wxString LIVE_FILES::preserve( const CONTENTS& aContents, const wxString& aTitle, KEEP aKeep )
{
    wxString       error;
    const wxString where = preserveIn( m_frame.Prj(), &m_frame.Kiway().LocalHistory(), aContents, aTitle, aKeep, error );

    if( where.IsEmpty() )
        showNote( wxString::Format( _( "Nothing was changed: %s" ), error ), wxICON_ERROR );

    return where;
}


bool LIVE_FILES::keepOriginals()
{
    std::vector<wxString> files = m_document->ModifiedFiles();

    if( projectEdited() )
        files.push_back( ProjectFile() );

    std::erase_if( files,
                   [&]( const wxString& aPath )
                   {
                       return m_kept.contains( aPath );
                   } );

    if( files.empty() )
        return true;

    if( preserve( knownContents( files ), _( "As opened, before the first save" ), KEEP::BACKUP ).IsEmpty() )
        return false;

    m_kept.insert( files.begin(), files.end() );
    return true;
}


wxString LIVE_FILES::preserveIn( PROJECT& aProject, LOCAL_HISTORY* aHistory, const CONTENTS& aContents,
                                 const wxString& aTitle, KEEP aKeep, wxString& aError )
{
    std::vector<HISTORY_FILE_DATA> inProject;
    CONTENTS                       beside;
    const wxString                 dir = aProject.GetProjectPath();

    for( const auto& [path, content] : aContents )
    {
        HISTORY_FILE_DATA entry;

        if( content.empty() )
            continue;

        if( !dir.IsEmpty() && path.StartsWith( dir, &entry.relativePath ) )
        {
            entry.content = content;
            inProject.push_back( std::move( entry ) );
        }
        else
        {
            beside[path] = content;
        }
    }

    // The user may do without the history, but one that fails is no reason to give anything up
    if( aKeep == KEEP::IF_WANTED
        && ( !aHistory || dir.IsEmpty() || !Pgm().GetCommonSettings()->AutosaveUsesLocalHistory()
             || ( inProject.empty() && beside.empty() ) ) )
    {
        return wxEmptyString;
    }

    if( inProject.empty() && beside.empty() )
        return _( "the local history" );

    const bool inHistory = !inProject.empty() && aHistory
                           && aHistory->CommitContents( dir, inProject, aTitle, aKeep == KEEP::FOR_GOOD );

    if( !inHistory )
        beside = aContents;

    wxString copies;

    for( const auto& [path, content] : beside )
    {
        if( content.empty() )
            continue;

        wxFileName copy( path );
        wxString   error;

        if( aKeep == KEEP::BACKUP )
        {
            copy.SetFullName( copy.GetFullName() + FILEEXT::BackupFileSuffix );
        }
        else
        {
            copy.SetName( copy.GetName() + wxDateTime::Now().Format( wxS( "-kept-%Y-%m-%d_%H%M%S" ) ) );

            while( copy.FileExists() )
                copy.SetName( copy.GetName() + wxS( "+" ) );
        }

        if( !KIPLATFORM::IO::AtomicWriteFile( copy.GetFullPath(), content.data(), content.size(), &error )
            || TRACKED_FILES::ReadFile( copy.GetFullPath() ) != content )
        {
            aError = wxString::Format( _( "a copy of the original, '%s', could not be written. %s" ),
                                       copy.GetFullPath(), error );
            return wxEmptyString;
        }

        copies = copy.GetFullName();
    }

    return inHistory ? _( "the local history" ) : copies;
}


void LIVE_FILES::recordSaved( const std::vector<wxString>& aFiles, const wxString& aTitle )
{
    if( m_frame.Prj().IsNullProject() )
        return;

    std::vector<HISTORY_FILE_DATA> data;
    const wxString                 dir = m_frame.Prj().GetProjectPath();

    for( const wxString& path : aFiles )
    {
        HISTORY_FILE_DATA entry;
        entry.content = TRACKED_FILES::Instance().KnownContent( path );

        if( !entry.content.empty() && path.StartsWith( dir, &entry.relativePath ) )
            data.push_back( std::move( entry ) );
    }

    m_frame.Kiway().LocalHistory().CommitSavedContents( dir, std::move( data ), aTitle, m_document->HistoryType() );
}


void LIVE_FILES::loadFiles( const std::vector<wxString>& aChanged, const wxString& aWhereEditsAre )
{
    // Another program's write is no reason to take the front from what the user is doing
    KEEP_WINDOWS                 keepWindows;
    TRACKED_FILES&               tracked = TRACKED_FILES::Instance();
    PROJECT&                     project = m_frame.Prj();
    const wxString               projectFile = project.GetProjectFullName();
    std::set<LIBRARY_TABLE_TYPE> tables;
    bool                         rulesChanged = false;

    wxString       error;
    const CONTENTS before = knownContents( aChanged );
    const wxString whereBefore = preserveIn( project, &m_frame.Kiway().LocalHistory(), before,
                                             _( "Before loading files changed by another program" ),
                                             KEEP::IF_WANTED, error );

    if( !error.IsEmpty() )
    {
        m_readableStamp.clear();
        m_nextCheck = CLOCK::now() + RETRY_FAILED_SAVE;
        showNote( wxString::Format( _( "Nothing was loaded: %s" ), error ), wxICON_ERROR );
        return;
    }

    dismiss();

    // Another program may be writing the files again already.  That is loaded in its turn.
    TRACKED_FILES::READS reads;
    reads.Reuse( std::exchange( m_checked, {} ) );

    // The project first: the document takes net classes and its list of sheets from there
    for( const wxString& path : aChanged )
    {
        const wxString name = wxFileName( path ).GetFullName();

        if( path == projectFile )
        {
            // The choice, if there was one, is made: no editor is to ask about unsaved edits again
            const std::vector<LIVE_EDITOR*> others = LIVE_EDITORS::Instance().Others( this );
            LOADING                         loading( this );

            for( LIVE_EDITOR* editor : others )
                editor->BeginLoading();

            m_frame.GetSettingsManager()->ProjectFileReplaced( project );
            ensureProjectBaseline();
            ProjectLoaded();

            for( LIVE_EDITOR* editor : others )
            {
                if( LIVE_EDITORS::Instance().IsOpen( editor ) )
                {
                    editor->ProjectLoaded();
                    editor->EndLoading();
                }
            }

            continue;
        }

        if( name == FILEEXT::SymbolLibraryTableFileName )
            tables.insert( LIBRARY_TABLE_TYPE::SYMBOL );
        else if( name == FILEEXT::FootprintLibraryTableFileName )
            tables.insert( LIBRARY_TABLE_TYPE::FOOTPRINT );
        else if( isRulesFile( path ) )
            rulesChanged = true;
        else
            continue;

        // Read before it is loaded: a write in between is then seen as another change
        tracked.Track( path, TRACKED_FILES::ReadFile( path ) );
    }

    for( LIBRARY_TABLE_TYPE type : tables )
    {
        Pgm().GetLibraryManager().ReloadTables( LIBRARY_TABLE_SCOPE::PROJECT, { type } );

        // That ended a running load of these libraries, which nothing else begins again
        const KIWAY::FACE_T face = type == LIBRARY_TABLE_TYPE::SYMBOL ? KIWAY::FACE_SCH : KIWAY::FACE_PCB;

        if( KIFACE* kiface = m_frame.Kiway().KiFACE( face, false ) )
            kiface->PreloadLibraries( &m_frame.Kiway() );
    }

    if( !tables.empty() )
    {
        // The others wait for the mail that the load sends at its end, as the symbol editor blocks until then
        for( FRAME_T frame : { FRAME_FOOTPRINT_EDITOR, FRAME_FOOTPRINT_VIEWER } )
        {
            std::string payload;
            m_frame.Kiway().ExpressMail( frame, MAIL_RELOAD_LIB, payload );
        }
    }

    // A project file with another list of sheets has reloaded the schematic already
    const std::vector<wxString> left = changedFiles();
    const std::vector<wxString> files = documentFiles();

    bool documentLeft = std::any_of( left.begin(), left.end(),
                                     [&]( const wxString& aPath )
                                     {
                                         return contains( files, aPath );
                                     } );

    if( documentLeft )
    {
        if( !m_document->Reload() )
        {
            KIWAY_PLAYER* player = dynamic_cast<KIWAY_PLAYER*>( &m_frame );

            m_loadError = player ? player->GetOpenError() : wxString();
            m_nextLoadAttempt = CLOCK::now() + RETRY_FAILED_LOAD;

            // The known contents stay as they were, so nothing can be saved over the file
            showNote( wxString::Format( _( "%s could not be loaded. %s" ), nameList( left ), m_loadError ),
                      wxICON_ERROR );

            // Refused before it was begun, or else there is no document left.  It was counted as
            // unmodified for the load.
            if( !m_document->Files().empty() && !aWhereEditsAre.IsEmpty() )
            {
                m_owed = true;
                m_frame.OnModify();
            }

            return;
        }
    }
    else if( rulesChanged )
    {
        m_document->RulesChanged();
    }

    // Given up were the edits of the files loaded, not of a project file that nobody else changed
    if( !aWhereEditsAre.IsEmpty() && projectEdited() )
    {
        m_owed = true;
        m_frame.OnModify();
    }

    recordSaved( aChanged, _( "Loaded files changed by another program" ) );

    wxString message = wxString::Format( _( "Loaded %s: changed by another program." ), nameList( aChanged ) );

    if( !aWhereEditsAre.IsEmpty() )
        message += wxS( " " ) + wxString::Format( _( "Your unsaved edits are in %s." ), aWhereEditsAre );
    else if( !whereBefore.IsEmpty() )
        message += wxS( " " ) + wxString::Format( _( "The state before is in %s." ), whereBefore );

    if( const wxString holder = files.empty() ? wxString() : lockHolder( files.front() ); !holder.IsEmpty() )
        message += wxS( " " ) + wxString::Format( _( "%s has it open as well." ), holder );

    showNote( message, wxICON_INFORMATION );
}


void LIVE_FILES::keepMine( const std::vector<wxString>& aChanged )
{
    TRACKED_FILES&                                 tracked = TRACKED_FILES::Instance();
    const std::vector<wxString>                    files = m_document->Files();
    std::map<wxString, std::optional<std::string>> theirs;
    CONTENTS                                       contents;
    std::vector<wxString>                          notOurs;
    std::vector<wxString>                          overwritten;
    wxString                                       whereSettings;
    const wxString                                 projectFile = ProjectFile();

    for( const wxString& path : aChanged )
    {
        // Rules and library tables have no unsaved state here that could be kept, and a read-only
        // project is somebody else's to write
        if( path == projectFile ? !projectWritable() : !contains( files, path ) )
        {
            notOurs.push_back( path );
            continue;
        }

        overwritten.push_back( path );

        theirs[path] = TRACKED_FILES::ReadFile( path );
        contents[path] = theirs[path].value_or( std::string() );

        try
        {
            TRACKED_FILES::CheckRead( path, theirs[path] );
        }
        catch( const IO_ERROR& e )
        {
            // It can't be kept, so it isn't overwritten.  The question comes up again.
            showNote( wxString::Format( _( "Nothing was saved: %s" ), e.Problem() ), wxICON_ERROR );
            return;
        }
    }

    const wxString blocker = LoadBlocker();

    if( !blocker.IsEmpty() && contains( notOurs, projectFile ) )
    {
        showNote( wxString::Format( _( "The project is read-only here, and its file can be loaded once %s." ),
                                    blocker ),
                  wxICON_WARNING );
        return;
    }

    const wxString where = preserve( contents, _( "Files changed by another program, before overwriting them" ),
                                     KEEP::FOR_GOOD );

    if( where.IsEmpty() )
        return;

    if( contains( notOurs, projectFile ) && tracked.HasSerialized( projectFile ) )
    {
        if( const std::string settings = editedProject(); !settings.empty() )
        {
            whereSettings = preserve( { { projectFile, settings } },
                                      _( "Unsaved edits, before loading files changed by another program" ),
                                      KEEP::FOR_GOOD );

            if( whereSettings.IsEmpty() )
                return;
        }
    }

    if( overwritten.empty() )
    {
        loadFiles( notOurs, whereSettings );
        return;
    }

    // Until it is saved, what is open is nowhere else
    m_owed = true;
    m_projectOwed |= contains( overwritten, projectFile );
    m_frame.OnModify();

    // Just the version put away may be overwritten.  If there is a newer one by now, the save refuses.
    for( const auto& [path, content] : theirs )
    {
        tracked.Track( path, content );
        m_kept.insert( path );
    }

    dismiss();

    if( !notOurs.empty() )
        loadFiles( notOurs, whereSettings );

    if( !SaveNow() )
        return;

    if( !areWritten( overwritten ) )
    {
        m_owed = true;
        m_nextSaveAttempt = CLOCK::now() + RETRY_FAILED_SAVE;
        m_saveError = wxString::Format( _( "%s does not hold your version." ), nameList( overwritten ) );
        showNote( m_saveError, wxICON_ERROR );
        return;
    }

    wxString message = _( "Saved." );

    if( std::any_of( contents.begin(), contents.end(),
                     []( const auto& aEntry )
                     {
                         return !aEntry.second.empty();
                     } ) )
    {
        message += wxS( " " ) + wxString::Format( _( "The version by the other program is in %s." ), where );
    }

    if( !whereSettings.IsEmpty() )
    {
        message += wxS( " " )
                   + wxString::Format( _( "The project is read-only here, so its file was loaded; the settings you "
                                          "had are in %s." ),
                                       whereSettings );
    }

    showNote( message, wxICON_INFORMATION );
}


bool LIVE_FILES::SaveNow()
{
    if( m_readOnly )
        return false;

    // Edits that didn't come through OnModify()
    if( !m_edited && !m_document->ModifiedFiles().empty() )
        DocumentModified();

    if( const wxString path = writeProtected(); !path.IsEmpty() )
    {
        m_saveError = wxString::Format( _( "Your edits could not be saved: '%s' is write-protected." ), path );
        showNote( m_saveError, wxICON_ERROR );
        return false;
    }

    const bool kept = keepOriginals();
    const auto start = CLOCK::now();

    const bool documentSaved = kept && m_document->Save();

    if( documentSaved )
        writeOwedProject();

    m_saveError = documentSaved ? ProjectSaveError( m_frame.Prj() ) : m_document->SaveError();

    if( !documentSaved && m_saveError.IsEmpty() )
        m_saveError = _( "The document could not be saved." );

    if( !m_saveError.IsEmpty() )
    {
        if( documentSaved )
        {
            m_saveError = _( "The document was saved, but the changed project settings were not." ) + wxS( " " )
                          + m_saveError;
        }

        m_owed = true;
        m_nextSaveAttempt = CLOCK::now() + RETRY_FAILED_SAVE;

        // A change by another program is dealt with as such in the next round
        if( !m_incomplete.empty() || !projectDamage().IsEmpty() )
            showIncomplete();
        else if( changedFiles().empty() && !gitIsWriting() )
            showNote( m_saveError + wxS( " " ) + _( "KiCad keeps trying." ), wxICON_ERROR );

        return false;
    }

    auto ms = []( CLOCK::duration aDuration )
              {
                  return (int) std::chrono::duration_cast<std::chrono::milliseconds>( aDuration ).count();
              };

    m_saveTime = CLOCK::now() - start;
    wxLogTrace( traceAutoSave, wxS( "[live] saved in %d ms, %d ms after the first edit" ), ms( m_saveTime ),
                m_edited ? ms( CLOCK::now() - m_firstEdit ) : 0 );

    DocumentSaved();

    std::vector<wxString> saved = m_document->Files();
    saved.push_back( m_frame.Prj().GetProjectFullName() );
    recordSaved( saved, wxS( "Autosave" ) );
    return true;
}


bool LIVE_FILES::mayAutosave() const
{
    if( Pgm().GetCommonSettings()->m_System.file_autosave == FILE_AUTOSAVE::OFF || m_readOnly || !edited() )
        return false;

    // A document never saved or in a legacy format has no file to save to yet, and it is the user
    // who creates it
    if( !formatVersion( m_document->Files().front() ) )
        return false;

    // Work on default settings is not to be taken for the project's state
    if( !projectDamage().IsEmpty() )
        return false;

    // Saving a file checked out from a workspace asks the backend and maybe the user
    if( MDW_CLIENT::Get().ProjectSource() )
        return false;

    // The editors tell about read-only files when they open them
    if( !writeProtected().IsEmpty() )
        return false;

    const std::vector<wxString> modified = m_document->ModifiedFiles();

    // Nothing could be saved as long as all edits are in files that are not to be written
    return modified.empty() || !std::all_of( modified.begin(), modified.end(),
                                             [&]( const wxString& aPath )
                                             {
                                                 return m_incomplete.contains( aPath );
                                             } );
}


wxString LIVE_FILES::writeProtected() const
{
    for( const wxString& path : m_document->ModifiedFiles() )
    {
        if( wxFileName::FileExists( path ) && !wxFileName::IsFileWritable( path ) )
            return path;
    }

    return wxEmptyString;
}


void LIVE_FILES::setReadOnly( bool aReadOnly )
{
    m_readOnly = aReadOnly;
    TRACKED_FILES::Instance().NoteDocument( this, m_document->Files(), ProjectFile(), aReadOnly, m_incomplete );
    m_document->ReadOnlyChanged();
}


void LIVE_FILES::keepReadOnly()
{
    const auto now = CLOCK::now();

    if( busy() || !LoadBlocker().IsEmpty() )
        return;

    // There are more ways to change a document than the editors refuse
    if( edited() )
    {
        // Not over and over, should loading itself bring the edit about
        if( now >= m_nextSaveAttempt )
        {
            m_nextSaveAttempt = now + ( m_document->Reload() ? 2s : RETRY_FAILED_LOAD );
            RefuseEdit();
        }

        return;
    }

    if( std::exchange( m_choice, CHOICE::NONE ) == CHOICE::CONVERT )
    {
        dismiss();
        Convert();
        return;
    }

    // Other messages go first, and the window's title always tells
    WX_INFOBAR* infobar = m_frame.GetInfoBar();

    if( infobar && ( !infobar->IsShown() || infobar->GetMessageType() == WX_INFOBAR::MESSAGE_TYPE::FILE_CONFLICT ) )
        showReadOnly();
}


void LIVE_FILES::showIncomplete()
{
    std::vector<wxString> names;
    wxString              message;

    for( const auto& [path, reason] : m_incomplete )
        names.push_back( path );

    if( const wxString damage = projectDamage(); !damage.IsEmpty() )
    {
        message = wxString::Format( _( "%s could not be loaded, so the project's settings are the defaults and "
                                       "nothing is saved by itself. Once the file is put right, it is loaded "
                                       "again. (%s)" ),
                                    nameList( { ProjectFile() } ), damage );
    }
    else
    {
        message = wxString::Format( _( "%s could not be loaded as it is on disk, so it is not saved. Once the file "
                                       "is put right, it is loaded again. (%s)" ),
                                    nameList( names ), m_incomplete.begin()->second.BeforeFirst( '\n' ) );
    }

    // Other messages go first
    WX_INFOBAR* infobar = m_frame.GetInfoBar();

    if( infobar && ( !infobar->IsShown() || infobar->GetMessageType() == WX_INFOBAR::MESSAGE_TYPE::FILE_CONFLICT ) )
        showState( message, NO_BUTTONS );
}


void LIVE_FILES::showReadOnly()
{
    if( !m_incomplete.empty() || !projectDamage().IsEmpty() )
    {
        showIncomplete();
        return;
    }

    showState( m_document->Files().size() > 1
                       ? _( "Read-only: this schematic is in an older file format. Convert its sheets to edit it." )
                       : _( "Read-only: this file is in an older format. Convert it to edit it." ),
               CONVERT_BUTTON );
}


void LIVE_FILES::RefuseEdit()
{
    wxBell();
    m_shownState.clear();
    showReadOnly();
}


void LIVE_FILES::askToConvert()
{
    if( !m_readOnly )
        return;

    TRACKED_FILES&              tracked = TRACKED_FILES::Instance();
    const std::vector<wxString> files = m_document->Files();
    const wxString              projectFile = m_frame.Prj().GetProjectFullName();
    const bool                  hasProject = !m_frame.Prj().IsNullProject();
    std::optional<bool>         convert = hasProject ? tracked.GetConvert( projectFile ) : std::nullopt;

    if( !convert )
    {
        wxString oldest = files.front();
        int      oldestVersion = m_document->FormatVersion();
        int      newestVersion = 0;

        for( const wxString& path : files )
        {
            const int version = formatVersion( path ).value_or( m_document->FormatVersion() );

            if( version < oldestVersion )
            {
                oldest = path;
                oldestVersion = version;
            }

            newestVersion = std::max( newestVersion, version );
        }

        wxString message = wxString::Format( _( "'%s' is in an older file format (version %d; this KiCad writes %d)." ),
                                             wxFileName( oldest ).GetFullName(), oldestVersion,
                                             m_document->FormatVersion() );

        wxString consequence = newestVersion <= m_document->StableFormatVersion()
                                       ? _( "Once converted, KiCad 10 cannot open it any more." )
                                       : _( "Once converted, older builds of KiCad cannot open it any more." );

        if( files.size() > 1 )
        {
            consequence = wxString::Format( _( "All %d sheets of the schematic are converted together." ),
                                            (int) files.size() )
                          + wxS( " " ) + consequence;
        }

        KIDIALOG dlg( &m_frame, message, _( "Older File Format" ),
                      wxOK | wxCANCEL | wxCANCEL_DEFAULT | wxICON_QUESTION );

        dlg.SetExtendedMessage( consequence + wxS( " " )
                                + _( "The original is kept in the local history, or in a copy beside the file if that "
                                     "is off." )
                                + wxS( "\n\n" )
                                + _( "Opened read-only, nothing is written, and it can still be converted later." ) );
        dlg.SetOKCancelLabels( _( "Convert and Open" ), _( "Open Read-Only" ) );

        convert = dlg.ShowModal() == wxID_OK;
    }

    if( hasProject )
        tracked.NoteConvert( this, projectFile, *convert );

    if( *convert )
        Convert();
}


bool LIVE_FILES::Convert( wxString* aError )
{
    if( !m_readOnly )
        return true;

    const std::vector<wxString> files = m_document->Files();
    wxString                    error;
    wxString                    where;

    if( !changedFiles().empty() || edited() )
    {
        error = _( "The files or the document have just changed. Try again." );
    }
    else
    {
        setReadOnly( false );
        where = ConvertFiles( m_frame.Prj(), &m_frame.Kiway().LocalHistory(), files,
                              [&]()
                              {
                                  return m_document->Save() && ProjectSaveError( m_frame.Prj() ).IsEmpty()
                                         && areWritten( files )
                                         && !OlderFormat( files, m_document->FormatVersion() );
                              },
                              error );
    }

    if( where.IsEmpty() )
    {
        setReadOnly( true );
        showNote( wxString::Format( _( "Not converted: %s" ), error ), wxICON_ERROR );

        if( aError )
            *aError = error;

        return false;
    }

    DocumentSaved();
    m_kept.insert( files.begin(), files.end() );

    std::vector<wxString> saved = files;
    saved.push_back( m_frame.Prj().GetProjectFullName() );
    recordSaved( saved, _( "Converted to the current file format" ) );

    showNote( wxString::Format( _( "Converted to the current file format. The original is in %s." ), where ),
              wxICON_INFORMATION );
    return true;
}


wxString LIVE_FILES::ConvertFiles( PROJECT& aProject, LOCAL_HISTORY* aHistory, const std::vector<wxString>& aFiles,
                                   const std::function<bool()>& aSave, wxString& aError )
{
    TRACKED_FILES& tracked = TRACKED_FILES::Instance();
    const CONTENTS originals = knownContents( aFiles );
    const wxString title = _( "Before converting to the current file format" );

    // What is open was made with default settings
    if( !aProject.IsNullProject() && !tracked.Refusal( aProject.GetProjectFullName() ).IsEmpty() )
    {
        aError = TRACKED_FILES::RefusalMessage( aProject.GetProjectFullName() );
        return wxEmptyString;
    }

    // See first to what could stop it halfway
    for( const wxString& path : aFiles )
    {
        if( !tracked.MayReplace( path ) )
            aError = TRACKED_FILES::RefusalMessage( path );
        else if( wxFileName::FileExists( path ) && !wxFileName::IsFileWritable( path ) )
            aError = wxString::Format( _( "'%s' is write-protected." ), path );
        else
            continue;

        return wxEmptyString;
    }

    const wxString where = preserveIn( aProject, aHistory, originals, title, KEEP::FOR_GOOD, aError );

    if( where.IsEmpty() )
        return wxEmptyString;

    // The project file is converted by the first save of an edited project setting.  Any KiCad can
    // still open it then, so with the history off there is no copy of it yet.
    if( !aProject.IsNullProject() )
    {
        preserveIn( aProject, aHistory, knownContents( { aProject.GetProjectFullName() } ), title, KEEP::IF_WANTED,
                    aError );

        if( !aError.IsEmpty() )
            return wxEmptyString;
    }

    // Without a serialized form a file is written even though nobody edited it
    for( const wxString& path : aFiles )
        tracked.SetSerialized( path, {} );

    if( aSave() )
        return where;

    if( aError.IsEmpty() )
        aError = _( "The document could not be saved." );

    for( const auto& [path, content] : originals )
    {
        wxString error;

        if( content.empty() || tracked.KnownContent( path ) == content )
            continue;

        if( !tracked.Write( path, content, error ) )
        {
            aError += wxS( " " )
                      + wxString::Format( _( "'%s' could not be put back (%s); the original is in %s." ), path, error,
                                          where );
        }
    }

    return wxEmptyString;
}


void LIVE_FILES::autosave()
{
    COMMON_SETTINGS&               common = *Pgm().GetCommonSettings();
    const COMMON_SETTINGS::SYSTEM& settings = common.m_System;
    const auto                     now = CLOCK::now();

    if( now < m_nextSaveAttempt || !mayAutosave() )
        return;

    if( settings.file_autosave == FILE_AUTOSAVE::FOCUS_LOSS )
    {
        if( wxTheApp->IsActive() )
            return;
    }
    else
    {
        const auto delay = std::chrono::duration_cast<CLOCK::duration>(
                std::chrono::duration<double>( settings.file_autosave_delay ) );

        const auto pause = std::max<CLOCK::duration>( INPUT_PAUSE, INPUT_PAUSE_FACTOR * m_saveTime );
        const auto longest = std::max<CLOCK::duration>( { LONGEST_DELAY, delay, LONGEST_DELAY_FACTOR * m_saveTime } );

        // Nobody is held up while working in another program
        TOOL_DISPATCHER* input = m_frame.GetToolDispatcher();
        const bool       paused = !input || !wxTheApp->IsActive()
                                  || std::chrono::milliseconds( ( wxGetLocalTimeMillis()
                                                                  - input->GetLastInputTime() ).GetValue() ) >= pause;

        if( !( now - m_lastEdit >= delay && paused ) && now - m_firstEdit < longest )
            return;
    }

    // A checkout would go on over what is saved in the middle of it
    if( gitIsWriting() )
        return;

    if( !busy() )
    {
        TRACKED_FILES::START_CHECK check(
                [this]()
                {
                    return !gitIsWriting();
                } );

        if( SaveNow() && !common.AutosaveUsesLocalHistory() && !common.m_DoNotShowAgain.autosave_without_history )
        {
            common.m_DoNotShowAgain.autosave_without_history = true;
            showNote( _( "Your edits are now saved to the file as you work, but the local history is off, so earlier "
                         "states are not kept. Both are set in Preferences > Common > Project Backup." ),
                      wxICON_WARNING );
        }
    }
    else if( m_document->CommitOpen() && !m_waitNoted && now - m_firstEdit > COMMIT_PATIENCE )
    {
        m_waitNoted = true;
        showNote( _( "Your edits are not being saved: a program using the API has begun a change and not finished it." ),
                  wxICON_WARNING );
    }
}


bool LIVE_FILES::MaySave( const std::vector<wxString>& aFiles )
{
    std::vector<wxString> changed;

    if( !aFiles.empty() && TRACKED_FILES::Instance().IsReadOnly( aFiles.front() ) )
    {
        RefuseEdit();
        return false;
    }

    for( const wxString& path : aFiles )
    {
        TRACKED_FILES::STATE state = TRACKED_FILES::Instance().Check( path );

        // Saving on purpose is how one gets a removed file back
        if( state == TRACKED_FILES::STATE::MISSING )
        {
            TRACKED_FILES::Instance().Track( path, std::nullopt );
            m_projectOwed |= path == ProjectFile();
        }
        else if( state == TRACKED_FILES::STATE::CHANGED )
        {
            changed.push_back( path );
        }
    }

    if( changed.empty() )
        return keepOriginals();

    showState( wxString::Format( _( "%s was changed by another program and has not been saved over. Choose which "
                                    "version to keep; the other one goes to the local history." ),
                                 nameList( changed ) ),
               KEEP_BUTTON | LOAD_BUTTON );
    return false;
}


void LIVE_FILES::checkComplete( bool aProjectOnly )
{
    if( const wxString missing = m_document->CheckLoadable( aProjectOnly ); !missing.IsEmpty() )
        THROW_IO_ERROR( missing );
}


bool LIVE_FILES::PrepareReload( TRACKED_FILES::READS& aReads, wxString& aError )
{
    // The load is part of a larger one that has seen to it
    if( TRACKED_FILES::Instance().IsReusing() )
        return true;

    CONTENTS checked = std::exchange( m_checked, {} );

    if( checked.empty() )
    {
        try
        {
            wxBusyCursor busy;

            // Sheets that can't be read are for the load to tell about
            m_document->CheckLoadable( false );
            checked = aReads.All();
        }
        catch( const IO_ERROR& e )
        {
            aError = e.What();
            return false;
        }
        catch( const nlohmann::json::exception& e )
        {
            aError = wxString::FromUTF8( e.what() );
            return false;
        }
    }

    aReads.Reuse( std::move( checked ) );
    return true;
}


bool LIVE_FILES::BeforeRevert( wxString& aError )
{
    if( const wxString blocker = LoadBlocker(); !blocker.IsEmpty() )
    {
        aError = wxString::Format( _( "The files can be loaded once %s." ), blocker );
        return false;
    }

    try
    {
        TRACKED_FILES::READS reads;
        checkComplete( false );
        m_checked = reads.All();
    }
    catch( const IO_ERROR& e )
    {
        aError = e.What();
        return false;
    }
    catch( const nlohmann::json::exception& e )
    {
        aError = wxString::FromUTF8( e.what() );
        return false;
    }

    if( PreserveEdits() )
        return true;

    aError = _( "The unsaved edits could not be kept in the local history." );
    return false;
}


bool LIVE_FILES::PreserveEdits()
{
    if( m_document->Files().empty() || m_document->ModifiedFiles().empty() )
        return true;

    try
    {
        return !preserve( m_document->Serialize(), _( "Unsaved edits, before loading the files again" ),
                          KEEP::FOR_GOOD ).IsEmpty();
    }
    catch( const IO_ERROR& e )
    {
        wxLogTrace( traceAutoSave, wxS( "[live] cannot serialize: %s" ), e.What() );
        return false;
    }
}


void LIVE_FILES::SaveBeforeClose()
{
    if( DISCARD_UNSAVED_CHANGES::IsActive() )
        return;

    if( m_document->Files().empty() || !mayAutosave() || busy() || gitIsWriting() || !changedFiles().empty() )
        return;

    TRACKED_FILES::START_CHECK check(
            [this]()
            {
                return !gitIsWriting();
            } );

    SaveNow();
}


LIVE_FILES::CONDITION LIVE_FILES::Condition( const std::vector<wxString>& aFiles, bool aModified )
{
    for( const wxString& path : aFiles )
    {
        TRACKED_FILES::STATE state = TRACKED_FILES::Instance().Check( path );

        if( state == TRACKED_FILES::STATE::CHANGED || state == TRACKED_FILES::STATE::MISSING )
            return aModified ? CONDITION::CONFLICT : CONDITION::FILE_CHANGED;
    }

    return aModified ? CONDITION::MODIFIED : CONDITION::CLEAN;
}


void LIVE_FILES::showState( const wxString& aMessage, int aButtons )
{
    WX_INFOBAR* infobar = m_frame.GetInfoBar();

    // Shown again if some other message took its place
    if( !infobar
        || ( m_shownState == aMessage && infobar->IsShown()
             && infobar->GetMessageType() == WX_INFOBAR::MESSAGE_TYPE::FILE_CONFLICT ) )
    {
        return;
    }

    auto addButton =
            [&]( const wxString& aLabel, CHOICE aChoice )
            {
                wxButton* button = new wxButton( infobar, wxID_ANY, aLabel );

                // Only noted here, and acted on when nothing else is going on
                button->Bind( wxEVT_BUTTON,
                              [this, aChoice]( wxCommandEvent& )
                              {
                                  m_choice = aChoice;

                                  // The button is about to go, and keys would go nowhere without the focus
                                  if( wxWindow* canvas = m_frame.GetToolCanvas() )
                                      canvas->SetFocus();
                              } );
                infobar->AddButton( button );
            };

    infobar->RemoveAllButtons();

    if( aButtons & KEEP_BUTTON )
        addButton( _( "Keep Mine" ), CHOICE::KEEP_MINE );

    if( aButtons & LOAD_BUTTON )
        addButton( _( "Load the File" ), CHOICE::LOAD_FILES );

    if( aButtons & CONVERT_BUTTON )
        addButton( _( "Convert" ), CHOICE::CONVERT );

    m_shownState = aMessage;
    infobar->ShowMessage( aMessage, ( aButtons & CONVERT_BUTTON ) ? wxICON_INFORMATION : wxICON_WARNING,
                          WX_INFOBAR::MESSAGE_TYPE::FILE_CONFLICT );
    wxLogTrace( traceAutoSave, wxS( "[live] state: %s" ), aMessage );
}


void LIVE_FILES::showNote( const wxString& aMessage, int aIcon )
{
    wxLogTrace( traceAutoSave, wxS( "[live] note: %s" ), aMessage );

    WX_INFOBAR* infobar = m_frame.GetInfoBar();

    if( !infobar )
        return;

    m_shownState.clear();
    infobar->RemoveAllButtons();
    infobar->AddCloseButton();

    if( aIcon == wxICON_INFORMATION )
        infobar->ShowMessageFor( aMessage, 15000, aIcon );
    else
        infobar->ShowMessage( aMessage, aIcon, WX_INFOBAR::MESSAGE_TYPE::GENERIC );
}


void LIVE_FILES::dismiss()
{
    if( m_shownState.IsEmpty() )
        return;

    m_shownState.clear();

    WX_INFOBAR* infobar = m_frame.GetInfoBar();

    if( infobar && infobar->GetMessageType() == WX_INFOBAR::MESSAGE_TYPE::FILE_CONFLICT )
        infobar->Dismiss();
}
