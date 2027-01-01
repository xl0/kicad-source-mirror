/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <qa_utils/file_utils.h>

#include <board.h>
#include <board_design_settings.h>
#include <local_history.h>
#include <notifications_manager.h>
#include <paths.h>
#include <pcbnew_utils/board_file_utils.h>
#include <pgm_base.h>
#include <project.h>
#include <project/project_file.h>
#include <scoped_set_reset.h>
#include <settings/common_settings.h>
#include <settings/settings_manager.h>
#include <io/kicad/kicad_io_utils.h>
#include <tracked_files.h>

#include <git2.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <memory>
#include <vector>

#include <wx/app.h>
#include <wx/datetime.h>
#include <wx/dir.h>
#include <wx/ffile.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/stdpaths.h>


namespace
{
// single_top handles libgit2 init in production; the QA harness does not, so tests driving
// LOCAL_HISTORY must manage it themselves.
struct LIBGIT2_SCOPE
{
    LIBGIT2_SCOPE() { git_libgit2_init(); }
    ~LIBGIT2_SCOPE() { git_libgit2_shutdown(); }
};


struct SCOPED_PGM_BACKUP_SETTINGS
{
    /**
     * @brief RAII class to ensure the PGM backup setting is set to a
     * known state during the scope.
     *
     * Users can change the backup settings within the scope at will and they will
     * be restored to the original state when the scope ends.
     */
    explicit SCOPED_PGM_BACKUP_SETTINGS() :
            m_backupReset( Pgm().GetCommonSettings()->m_Backup )
    {
        // Zero-init, with some useful defaults.
        static const COMMON_SETTINGS::AUTO_BACKUP s_defaultState = {
            .enabled = true,
            .format = BACKUP_FORMAT::INCREMENTAL,
            .location = BACKUP_LOCATION::PROJECT_DIR,
            .limit_total_size = COMMON_SETTINGS::AUTO_BACKUP::UNLIMITED_SIZE,
        };

        Pgm().GetCommonSettings()->m_Backup = s_defaultState;
    }

    SCOPED_SET_RESET<COMMON_SETTINGS::AUTO_BACKUP> m_backupReset;
};


// Load a project into the settings manager and unload it on destruction, keeping the global
// active-project state isolated even when a test aborts partway through.
struct SCOPED_PROJECT_LOAD
{
    SCOPED_PROJECT_LOAD( SETTINGS_MANAGER& aMgr, const wxString& aProjectFile ) : m_mgr( aMgr )
    {
        m_mgr.LoadProject( aProjectFile.ToStdString() );
    }

    ~SCOPED_PROJECT_LOAD() { m_mgr.UnloadProject( &m_mgr.Prj(), false ); }

    SETTINGS_MANAGER& m_mgr;
};


void writeTextFile( const wxString& aPath, const wxString& aContents )
{
    wxFFile f( aPath, wxT( "wb" ) );
    BOOST_REQUIRE( f.IsOpened() );
    f.Write( aContents );
    f.Close();
}


std::string readTextFile( const wxString& aPath )
{
    wxFFile f( aPath, wxT( "rb" ) );
    BOOST_REQUIRE( f.IsOpened() );

    wxString text;
    BOOST_REQUIRE( f.ReadAll( &text ) );

    return text.ToStdString();
}


std::string historyEntryBytes( const HISTORY_FILE_DATA& aEntry )
{
    if( !aEntry.content.empty() )
        return aEntry.content;

    if( !aEntry.sourcePath.IsEmpty() )
        return readTextFile( aEntry.sourcePath );

    return std::string();
}


// One project seeded on disk and loaded, shared by the snapshot tests.
struct SNAPSHOT_PROJECT
{
    SNAPSHOT_PROJECT( const wxString& aDirPrefix, const wxString& aFileName ) :
            m_tempDir( aDirPrefix ),
            m_proPath( m_tempDir.ChildPathStr( aFileName ) )
    {
        writeTextFile( m_proPath, wxS( "{ \"meta\": { \"version\": 3 } }\n" ) );
        m_project = std::make_unique<SCOPED_PROJECT_LOAD>( m_mgr, m_proPath );
    }

    PROJECT&      Project() { return m_mgr.Prj(); }
    PROJECT_FILE& ProjectFile() { return m_mgr.Prj().GetProjectFile(); }

    SETTINGS_MANAGER                     m_mgr;
    KI_TEST::SCOPED_TEMP_DIR             m_tempDir;
    wxString                             m_proPath;
    std::unique_ptr<SCOPED_PROJECT_LOAD> m_project;
};


void removeLooseObject( const wxString& aGitDir, const wxString& aHash )
{
    const wxString object = aGitDir + wxS( "objects/" ) + aHash.Left( 2 ) + wxS( "/" ) + aHash.Mid( 2 );

    // libgit2 writes objects read-only, which Windows will not delete
    wxFileName( object ).SetPermissions( wxS_DEFAULT );
    BOOST_REQUIRE( wxRemoveFile( object ) );
}


void addViaStackPreset( BOARD_DESIGN_SETTINGS& aSettings, const wxString& aName )
{
    VIA_STACK_PRESET preset;
    preset.m_Name = aName;
    aSettings.m_ViaStackPresets.push_back( preset );
}


// Snapshot the project and return the bytes recorded for the .kicad_pro.
std::string snapshotProjectBytes( PROJECT& aProject )
{
    std::vector<HISTORY_FILE_DATA> fileData;
    aProject.SaveToHistory( aProject.GetProjectPath(), fileData );

    auto it = std::find_if( fileData.begin(), fileData.end(),
                            []( const HISTORY_FILE_DATA& aEntry )
                            {
                                return aEntry.relativePath.EndsWith( wxS( ".kicad_pro" ) );
                            } );

    BOOST_REQUIRE( it != fileData.end() );

    return historyEntryBytes( *it );
}
}  // namespace


BOOST_AUTO_TEST_SUITE( PcbHistoryAutosave )


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23737
 *
 * After importing a non-KiCad board, BOARD::SaveToHistory could be invoked from the autosave
 * timer while the board's project pointer was transiently null (between unloading the previous
 * project and linking the new one). The function then dereferenced GetProject() and crashed
 * with EXCEPTION_ACCESS_VIOLATION_READ. SaveToHistory must tolerate a null project and bail
 * out cleanly without crashing.
 */
BOOST_AUTO_TEST_CASE( SaveToHistoryWithNullProjectDoesNotCrash )
{
    BOARD                          board;
    std::vector<HISTORY_FILE_DATA> fileData;

    BOOST_REQUIRE( board.GetProject() == nullptr );

    BOOST_CHECK_NO_THROW( board.SaveToHistory( wxS( "/tmp/anywhere" ), fileData ) );
    BOOST_CHECK( fileData.empty() );
}


/**
 * SaveToHistory with a real project but no board filename should not produce any file data
 * (the board is unsaved). It must also not crash.
 */
BOOST_AUTO_TEST_CASE( SaveToHistoryUnsavedBoardProducesNothing )
{
    SETTINGS_MANAGER mgr;

    wxString tempDir = wxStandardPaths::Get().GetTempDir();
    wxString projectPath = tempDir + wxFileName::GetPathSeparator() + wxS( "pcb_autosave.kicad_pro" );

    mgr.LoadProject( projectPath.ToStdString() );

    BOARD board;
    board.SetProject( &mgr.Prj() );

    std::vector<HISTORY_FILE_DATA> fileData;

    BOOST_REQUIRE( board.GetFileName().IsEmpty() );
    BOOST_CHECK_NO_THROW( board.SaveToHistory( mgr.Prj().GetProjectPath(), fileData ) );
    BOOST_CHECK( fileData.empty() );

    // Detach project before BOARD destruction so design settings ownership unwinds cleanly
    board.ClearProject();
    mgr.UnloadProject( &mgr.Prj(), false );
}


/**
 * When pcbnew runs standalone with no project loaded, saving a board can land anywhere
 * on the filesystem. CommitFullProjectSnapshot used to recursively walk that directory
 * and call git_status_file on every entry. If the user saved into /tmp (or any directory
 * with millions of files), pcbnew would peg a CPU for hours. Verify that LOCAL_HISTORY
 * refuses to do any work for a directory that is not a real KiCad project.
 */
BOOST_AUTO_TEST_CASE( NoSnapshotWithoutProjectFile )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR notAProject( wxS( "kicad_qa_no_project" ) );
    const wxString& path = notAProject.PathStr();

    // Drop a board file in but no .kicad_pro - this mirrors saving a board to /tmp
    // from standalone pcbnew.
    wxString boardPath = path + wxFileName::GetPathSeparator() + wxS( "stray.kicad_pcb" );
    writeTextFile( boardPath, wxS( "(kicad_pcb (version 20240108))\n" ) );

    LOCAL_HISTORY history;

    BOOST_CHECK( !history.Init( path ) );
    BOOST_CHECK( !history.CommitFullProjectSnapshot( path, wxS( "PCB Save" ) ) );
    BOOST_CHECK( !history.TagSave( path, wxS( "pcb" ) ) );

    // No .history directory should have been created.
    wxString historyDir = path + wxFileName::GetPathSeparator() + wxS( ".history" );
    BOOST_CHECK( !wxDirExists( historyDir ) );
}


/**
 * CommitFullProjectSnapshot collects files recursively. CommitSnapshot's legacy
 * path derives the project root from aFiles[0], so when the first file ends up
 * in a subdirectory the project root would be misidentified. CommitFullProjectSnapshot
 * must commit using the explicitly supplied project path regardless of what the
 * recursive walk happens to return first.
 */
BOOST_AUTO_TEST_CASE( CommitFullProjectSnapshotHandlesSubdirectories )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_subdirs" ) );
    const wxString& path = project.PathStr();

    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "subdirs.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "subdirs.kicad_pcb" ),
                   wxS( "(kicad_pcb (version 20240108))\n" ) );

    // Create a subdirectory whose contents will likely be collected before files at the
    // project root, exercising the subdirectory-first iteration order.
    wxString subDir = path + wxFileName::GetPathSeparator() + wxS( "libs" );
    BOOST_REQUIRE( wxFileName::Mkdir( subDir, 0777, wxPATH_MKDIR_FULL ) );
    writeTextFile( subDir + wxFileName::GetPathSeparator() + wxS( "fp.kicad_mod" ),
                   wxS( "(footprint test)\n" ) );

    LOCAL_HISTORY history;
    BOOST_REQUIRE( history.CommitFullProjectSnapshot( path, wxS( "Initial" ) ) );

    // History must have been created at the project root, not at the subdirectory.
    wxString historyDir = path + wxFileName::GetPathSeparator() + wxS( ".history" );
    BOOST_CHECK( wxDirExists( historyDir ) );
    BOOST_CHECK( !wxDirExists( subDir + wxFileName::GetPathSeparator() + wxS( ".history" ) ) );

    wxString headBefore = history.GetHeadHash( path );
    BOOST_REQUIRE( !headBefore.IsEmpty() );

    // Mutate a file in the subdirectory to ensure the next snapshot has work to do.
    writeTextFile( subDir + wxFileName::GetPathSeparator() + wxS( "fp.kicad_mod" ),
                   wxS( "(footprint test (modified))\n" ) );

    // CommitFullProjectSnapshot must commit using the project root, not derive a wrong
    // root from the first file in the recursive collection.
    // Production passes the project path with its trailing separator
    BOOST_CHECK( history.CommitFullProjectSnapshot( path + wxFileName::GetPathSeparator(), wxS( "PCB Save" ) ) );

    git_repository* repo = nullptr;
    git_object*     nested = nullptr;
    BOOST_REQUIRE_EQUAL( git_repository_open( &repo, historyDir.utf8_str() ), 0 );
    BOOST_CHECK_EQUAL( git_revparse_single( &nested, repo, "HEAD:libs/fp.kicad_mod" ), 0 );
    BOOST_CHECK_EQUAL( git_revparse_single( &nested, repo, "HEAD:fp.kicad_mod" ), GIT_ENOTFOUND );
    git_object_free( nested );
    git_repository_free( repo );

    wxString headAfter = history.GetHeadHash( path );
    BOOST_REQUIRE( !headAfter.IsEmpty() );
    BOOST_CHECK( headBefore != headAfter );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24016
BOOST_AUTO_TEST_CASE( RestoreCommitPreservesZipBackupsDirectory )
{
    LIBGIT2_SCOPE libgit;

    // LOCAL_HISTORY early-exits when backups are disabled.
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR tempProject( wxS( "kicad_qa_issue24016" ) );
    const wxString& projectPath = tempProject.PathStr();

    wxString boardPath =
            projectPath + wxFileName::GetPathSeparator() + wxS( "issue24016.kicad_pcb" );
    writeTextFile( boardPath, wxS( "(kicad_pcb (version 20240108))\n" ) );

    // LOCAL_HISTORY refuses to operate on directories without a project file, so seed
    // the fixture with a minimal one to mirror a real KiCad project layout.
    wxString projectFile =
            projectPath + wxFileName::GetPathSeparator() + wxS( "issue24016.kicad_pro" );
    writeTextFile( projectFile, wxS( "{}\n" ) );

    LOCAL_HISTORY history;
    BOOST_REQUIRE( history.CommitFullProjectSnapshot( projectPath, wxS( "Initial" ) ) );

    wxString headHash = history.GetHeadHash( projectPath );
    BOOST_REQUIRE( !headHash.IsEmpty() );

    // Mirror SETTINGS_MANAGER::BackupProject output: a sibling "<name>-backups" directory
    // containing one or more .zip archives.
    wxString backupsDir =
            projectPath + wxFileName::GetPathSeparator() + wxS( "issue24016-backups" );
    BOOST_REQUIRE( wxFileName::Mkdir( backupsDir, 0777, wxPATH_MKDIR_FULL ) );

    wxString zipPath = backupsDir + wxFileName::GetPathSeparator()
                       + wxS( "issue24016-2026-04-22_120000.zip" );
    writeTextFile( zipPath, wxS( "pretend-zip-contents" ) );

    writeTextFile( boardPath, wxS( "(kicad_pcb (version 20240108) (dirty yes))\n" ) );

    BOOST_REQUIRE( history.RestoreCommit( projectPath, headHash, nullptr ) );

    BOOST_CHECK_MESSAGE( wxDirExists( backupsDir ),
                         "zip backups directory must survive RestoreCommit" );
    BOOST_CHECK_MESSAGE( wxFileExists( zipPath ),
                         ".zip archive inside the backups directory must survive RestoreCommit" );
}


/**
 * Regression test: a user reported that opening a project containing a nested project and
 * accepting "restore previous version" deleted the entire nested project. The data-loss path
 * was that LOCAL_HISTORY treated the nested project's files as ordinary subtree contents,
 * captured them in the parent's snapshot, then on restore proposed them for deletion and
 * (because backupCurrentFiles renamed whole top-level entries) wiped the nested directory.
 *
 * The fix: collectProjectFiles() and findFilesToDelete() must skip subtrees that contain
 * their own .kicad_pro file, and the restore confirmation dialog must enter the
 * non-destructive "Keep All Files" path automatically when a nested project is at risk.
 *
 * This test exercises the simple reported scenario - nested project as a top-level subdir.
 */
BOOST_AUTO_TEST_CASE( RestoreCommitPreservesNestedProject )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR tempProject( wxS( "kicad_qa_nested_project" ) );
    const wxString& projectPath = tempProject.PathStr();

    // Parent project (projectA): minimal .kicad_pro plus a board file.
    wxString parentPro = projectPath + wxFileName::GetPathSeparator() + wxS( "projectA.kicad_pro" );
    wxString parentPcb = projectPath + wxFileName::GetPathSeparator() + wxS( "projectA.kicad_pcb" );
    writeTextFile( parentPro, wxS( "{}\n" ) );
    writeTextFile( parentPcb, wxS( "(kicad_pcb (version 20240108))\n" ) );

    LOCAL_HISTORY history;
    BOOST_REQUIRE( history.CommitFullProjectSnapshot( projectPath, wxS( "Initial" ) ) );

    wxString headHash = history.GetHeadHash( projectPath );
    BOOST_REQUIRE( !headHash.IsEmpty() );

    // Now drop a nested project under projectA/. The user's scenario was that this nested
    // project was added AFTER the parent's snapshot was committed - so its files are not in
    // the restored commit, and a naive restore would propose them for deletion.
    wxString nestedDir = projectPath + wxFileName::GetPathSeparator() + wxS( "projectB" );
    BOOST_REQUIRE( wxFileName::Mkdir( nestedDir, 0777, wxPATH_MKDIR_FULL ) );

    wxString nestedPro = nestedDir + wxFileName::GetPathSeparator() + wxS( "projectB.kicad_pro" );
    wxString nestedPcb = nestedDir + wxFileName::GetPathSeparator() + wxS( "projectB.kicad_pcb" );
    wxString nestedSch = nestedDir + wxFileName::GetPathSeparator() + wxS( "projectB.kicad_sch" );
    writeTextFile( nestedPro, wxS( "{ \"nested\": true }\n" ) );
    writeTextFile( nestedPcb, wxS( "(kicad_pcb (version 20240108) (nested yes))\n" ) );
    writeTextFile( nestedSch, wxS( "(kicad_sch (version 20240108))\n" ) );

    // Modify the parent board so the restore actually has work to do.
    writeTextFile( parentPcb, wxS( "(kicad_pcb (version 20240108) (dirty yes))\n" ) );

    BOOST_REQUIRE( history.RestoreCommit( projectPath, headHash, nullptr ) );

    // The nested project's directory and every one of its files MUST survive the restore.
    BOOST_CHECK_MESSAGE( wxDirExists( nestedDir ),
                         "nested project directory must survive RestoreCommit" );
    BOOST_CHECK_MESSAGE( wxFileExists( nestedPro ),
                         "nested .kicad_pro must survive RestoreCommit" );
    BOOST_CHECK_MESSAGE( wxFileExists( nestedPcb ),
                         "nested .kicad_pcb must survive RestoreCommit" );
    BOOST_CHECK_MESSAGE( wxFileExists( nestedSch ),
                         "nested .kicad_sch must survive RestoreCommit" );

    // Parent project files were correctly restored.
    BOOST_CHECK( wxFileExists( parentPro ) );
    BOOST_CHECK( wxFileExists( parentPcb ) );
}


/**
 * The retained backup directory must be timestamped (Windows-safe, no colons) and survive
 * the success path of RestoreCommit so the user can recover any displaced file. Replaces
 * the old behavior where _restore_backup/ was unconditionally rmdir'd on success.
 */
BOOST_AUTO_TEST_CASE( RestoreCommitRetainsTimestampedBackup )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR tempProject( wxS( "kicad_qa_retained_backup" ) );
    const wxString& projectPath = tempProject.PathStr();

    wxString boardPath = projectPath + wxFileName::GetPathSeparator() + wxS( "rb.kicad_pcb" );
    wxString projectFile = projectPath + wxFileName::GetPathSeparator() + wxS( "rb.kicad_pro" );
    writeTextFile( projectFile, wxS( "{}\n" ) );
    writeTextFile( boardPath, wxS( "(kicad_pcb (version 20240108))\n" ) );

    LOCAL_HISTORY history;
    BOOST_REQUIRE( history.CommitFullProjectSnapshot( projectPath, wxS( "Initial" ) ) );

    wxString headHash = history.GetHeadHash( projectPath );
    BOOST_REQUIRE( !headHash.IsEmpty() );

    // Mutate the board so restore has work to do (and produces a backup).
    writeTextFile( boardPath, wxS( "(kicad_pcb (version 20240108) (dirty yes))\n" ) );

    BOOST_REQUIRE( history.RestoreCommit( projectPath, headHash, nullptr ) );

    // Backups land at a SIBLING path (aProjectPath + "_restore_backup_<ts>"), so look in
    // the parent directory of the project. Same convention as the legacy "_restore_backup".
    wxString parentDir = wxFileName( projectPath ).GetPath();
    wxString leafPrefix = wxFileName( projectPath ).GetFullName() + wxS( "_restore_backup_" );

    wxDir dir( parentDir );
    BOOST_REQUIRE( dir.IsOpened() );

    wxString retainedBackup;
    bool     foundLegacyBackup = false;

    wxString name;
    for( bool cont = dir.GetFirst( &name, wxEmptyString, wxDIR_DIRS ); cont;
         cont = dir.GetNext( &name ) )
    {
        if( name.StartsWith( leafPrefix ) )
        {
            retainedBackup = parentDir + wxFileName::GetPathSeparator() + name;

            // No colons - Windows path-safe.
            BOOST_CHECK_MESSAGE( name.Find( ':' ) == wxNOT_FOUND,
                                 "retained backup directory name must not contain ':' "
                                 "(Windows-illegal in path components)" );
        }
        else if( name == wxFileName( projectPath ).GetFullName() + wxS( "_restore_backup" ) )
        {
            foundLegacyBackup = true;
        }
    }

    BOOST_CHECK_MESSAGE(
            !retainedBackup.IsEmpty(),
            "RestoreCommit must retain a timestamped _restore_backup_<ts>/ sibling directory" );
    BOOST_CHECK_MESSAGE(
            !foundLegacyBackup,
            "RestoreCommit must not leave the legacy non-timestamped _restore_backup/ behind" );

    // Clean up the retained backup so the test does not leak files into /tmp.
    if( !retainedBackup.IsEmpty() && wxDirExists( retainedBackup ) )
        wxFileName::Rmdir( retainedBackup, wxPATH_RMDIR_RECURSIVE );
}


/**
 * Snapshots must only commit KiCad managed files and user files in the project dir stay out.
 */
BOOST_AUTO_TEST_CASE( CommitFullProjectSnapshotExcludesNonKiCadFiles )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_privacy" ) );
    const wxString& path = project.PathStr();

    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pcb" ),
                   wxS( "(kicad_pcb (version 20240108))\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_sch" ),
                   wxS( "(kicad_sch (version 20240108))\n" ) );

    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "passwords.txt" ), wxS( "secret\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "datasheet.pdf" ), wxS( "fake pdf bytes\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "notes.md" ), wxS( "personal notes\n" ) );

    wxString subDir = path + wxFileName::GetPathSeparator() + wxS( "docs" );
    BOOST_REQUIRE( wxFileName::Mkdir( subDir, 0777, wxPATH_MKDIR_FULL ) );
    writeTextFile( subDir + wxFileName::GetPathSeparator() + wxS( "manual.txt" ), wxS( "irrelevant\n" ) );

    LOCAL_HISTORY history;
    BOOST_REQUIRE( history.CommitFullProjectSnapshot( path, wxS( "Close" ) ) );

    wxString        hist = path + wxFileName::GetPathSeparator() + wxS( ".history" );
    git_repository* repo = nullptr;
    BOOST_REQUIRE_EQUAL( git_repository_open( &repo, hist.mb_str().data() ), 0 );

    git_oid head_oid;
    BOOST_REQUIRE_EQUAL( git_reference_name_to_id( &head_oid, repo, "HEAD" ), 0 );

    git_commit* head = nullptr;
    BOOST_REQUIRE_EQUAL( git_commit_lookup( &head, repo, &head_oid ), 0 );

    git_tree* tree = nullptr;
    BOOST_REQUIRE_EQUAL( git_commit_tree( &tree, head ), 0 );

    std::vector<std::string> committedPaths;
    git_tree_walk(
            tree, GIT_TREEWALK_PRE,
            []( const char* root, const git_tree_entry* entry, void* payload ) -> int
            {
                auto* paths = static_cast<std::vector<std::string>*>( payload );

                if( git_tree_entry_type( entry ) == GIT_OBJECT_BLOB )
                    paths->push_back( std::string( root ) + git_tree_entry_name( entry ) );

                return 0;
            },
            &committedPaths );

    git_tree_free( tree );
    git_commit_free( head );
    git_repository_free( repo );

    auto contains = [&]( const std::string& s )
    {
        return std::find( committedPaths.begin(), committedPaths.end(), s ) != committedPaths.end();
    };

    BOOST_CHECK_MESSAGE( contains( "p.kicad_pro" ), "kicad_pro must be committed" );
    BOOST_CHECK_MESSAGE( contains( "p.kicad_pcb" ), "kicad_pcb must be committed" );
    BOOST_CHECK_MESSAGE( contains( "p.kicad_sch" ), "kicad_sch must be committed" );

    BOOST_CHECK_MESSAGE( !contains( "passwords.txt" ), "passwords.txt must NOT appear in history" );
    BOOST_CHECK_MESSAGE( !contains( "datasheet.pdf" ), "datasheet.pdf must NOT appear in history" );
    BOOST_CHECK_MESSAGE( !contains( "notes.md" ), "notes.md must NOT appear in history" );
    BOOST_CHECK_MESSAGE( !contains( "docs/manual.txt" ), "subdirectory user content must NOT appear in history" );
}


/**
 * Idle autosave on a fresh project (saver output == disk) must not create an untagged
 * HEAD.  Real edits (saver output != disk) must commit.
 */
BOOST_AUTO_TEST_CASE( FirstAutosaveSkipsCommitWhenStagedMatchesDisk )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_first_idle_autosave" ) );
    const wxString& path = project.PathStr();

    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pcb" ),
                   wxS( "(kicad_pcb (version 20240108))\n" ) );

    LOCAL_HISTORY history;

    // Mutating this between calls simulates the user editing the in-memory document.
    std::string inMemoryContent = "(kicad_pcb (version 20240108))\n";
    BOOST_REQUIRE_EQUAL( readTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pcb" ) ),
                         inMemoryContent );

    auto saver = [&inMemoryContent]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
    {
        HISTORY_FILE_DATA entry;
        entry.relativePath = wxS( "p.kicad_pcb" );
        entry.content = inMemoryContent;
        aFileData.push_back( std::move( entry ) );
    };

    history.RegisterSaver( &history, saver );

    // Saver output matches disk, must skip (autosave path: empty tagFileType).
    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString ) );
    history.WaitForPendingSave();

    wxString histDir = path + wxFileName::GetPathSeparator() + wxS( ".history" );
    BOOST_CHECK( wxDirExists( histDir ) );

    wxString head = history.GetHeadHash( path );
    BOOST_CHECK_MESSAGE( head.IsEmpty(), "no untagged HEAD should exist after an idle first save" );

    // Real edit, must commit.
    inMemoryContent = "(kicad_pcb (version 20240108) (edited yes))\n";

    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString ) );
    history.WaitForPendingSave();

    head = history.GetHeadHash( path );
    BOOST_CHECK_MESSAGE( !head.IsEmpty(), "in-memory edits diverging from disk must produce a commit" );

    history.UnregisterSaver( &history );
}


/**
 * A saver tied to a document's lifetime token must be skipped, and dropped, once the document is
 * destroyed.  The autosave timer is shared across editor frames, so a saver that outlives its
 * BOARD/SCHEMATIC would serialize freed memory -- the autosave-saver use-after-free behind the
 * crashes in EDA_BASE_FRAME::doAutoSave (Sentry KICAD-159V PCB, KICAD-17F5 SCH).
 */
BOOST_AUTO_TEST_CASE( SaverSkippedAfterOwningDocumentDestroyed )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_saver_lifetime" ) );
    const wxString&  path = project.PathStr();
    const wxString   sep = wxFileName::GetPathSeparator();

    writeTextFile( path + sep + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + sep + wxS( "p.kicad_pcb" ), wxS( "(kicad_pcb (version 20240108))\n" ) );

    LOCAL_HISTORY history;

    // The saver only touches this heap counter, so it stays safe to invoke after the board is gone;
    // gating it on the board's token is the behaviour under test.
    auto                   runCount = std::make_shared<int>( 0 );
    std::unique_ptr<BOARD> board = std::make_unique<BOARD>();

    history.RegisterSaver( board.get(),
            [runCount]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
            {
                ++( *runCount );

                HISTORY_FILE_DATA entry;
                entry.relativePath = wxS( "p.kicad_pcb" );
                entry.content = "(kicad_pcb (version 20240108) (edited yes))\n";
                aFileData.push_back( std::move( entry ) );
            },
            board->GetHistoryLifetimeToken() );

    // Positive control: while the board is alive the saver runs.
    history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString );
    history.WaitForPendingSave();
    BOOST_CHECK_EQUAL( *runCount, 1 );

    // Destroy the document; its expired token must make both runners skip and drop the saver.
    board.reset();

    history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString );
    history.WaitForPendingSave();
    BOOST_CHECK_MESSAGE( *runCount == 1, "commit runner invoked a saver whose board was destroyed" );

    history.RunRegisteredSaversAsAutosaveFiles( path );
    BOOST_CHECK_MESSAGE( *runCount == 1, "autosave-file runner invoked a saver whose board was destroyed" );
}


/**
 * Manual save on a fresh project (saver output == disk) must still commit, so the user's
 * first explicit save shows up in the history dialog.  Counterpart to
 * FirstAutosaveSkipsCommitWhenStagedMatchesDisk.
 */
BOOST_AUTO_TEST_CASE( FirstManualSaveAlwaysCommitsOnFreshProject )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_first_manual_save" ) );
    const wxString& path = project.PathStr();

    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pcb" ),
                   wxS( "(kicad_pcb (version 20240108))\n" ) );

    LOCAL_HISTORY history;

    std::string inMemoryContent = "(kicad_pcb (version 20240108))\n";

    auto saver = [&inMemoryContent]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
    {
        HISTORY_FILE_DATA entry;
        entry.relativePath = wxS( "p.kicad_pcb" );
        entry.content = inMemoryContent;
        aFileData.push_back( std::move( entry ) );
    };

    history.RegisterSaver( &history, saver );

    // Manual save (non-empty tagFileType) on fresh project: commit even when staged matches disk.
    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Manual Save" ), wxS( "pcb" ) ) );

    wxString head = history.GetHeadHash( path );
    BOOST_CHECK_MESSAGE( !head.IsEmpty(), "manual save on a fresh project must commit even when staged matches disk" );

    history.UnregisterSaver( &history );
}


// Whoever overwrites something because it is in the history has to know when it is not.
// https://gitlab.com/kicad/code/kicad/-/work_items/26358
BOOST_AUTO_TEST_CASE( FailureToRecordIsReported )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_history_fails" ) );
    const wxString           path = project.PathStr() + wxFileName::GetPathSeparator();
    const HISTORY_FILE_DATA  board{ .relativePath = wxS( "p.kicad_pcb" ), .content = "(kicad_pcb)\n" };

    writeTextFile( path + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxS( "p.kicad_pcb" ), wxS( "(kicad_pcb)\n" ) );
    writeTextFile( path + wxS( ".history" ), wxS( "in the way of the directory\n" ) );

    LOCAL_HISTORY history;

    history.RegisterSaver( &history,
                           [&]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                           {
                               aFileData.push_back( board );
                           } );

    BOOST_CHECK( !history.RunRegisteredSaversAndCommit( path, wxS( "PCB Save" ), wxS( "pcb" ) ) );
    BOOST_CHECK( history.LastCommitFailed() );
    BOOST_CHECK( !history.CommitContents( path, { board }, wxS( "Put away" ), true ) );

    BOOST_REQUIRE( wxRemoveFile( path + wxS( ".history" ) ) );
    BOOST_CHECK( history.RunRegisteredSaversAndCommit( path, wxS( "PCB Save" ), wxS( "pcb" ) ) );
    BOOST_CHECK( !history.LastCommitFailed() );
    BOOST_CHECK( history.CommitContents( path, { board }, wxS( "Put away" ), true ) );

    // A repository that can't be written, as when it belongs to somebody else
    BOOST_REQUIRE( wxRenameFile( path + wxS( ".history/.git/objects" ), path + wxS( ".history/.git/gone" ) ) );
    writeTextFile( path + wxS( ".history/.git/objects" ), wxS( "in the way\n" ) );
    BOOST_CHECK( !history.RunRegisteredSaversAndCommit( path, wxS( "PCB Save" ), wxS( "pcb" ) ) );
    BOOST_CHECK( !history.CommitContents( path, { board }, wxS( "Put away" ), true ) );

    history.CommitSavedContents( path, { board }, wxS( "Autosave" ), wxS( "pcb" ) );
    history.WaitForPendingSave();
    BOOST_CHECK( history.LastCommitFailed() );

    history.UnregisterSaver( &history );
}


// With backups enabled but the format set to Zip, autosave uses legacy recovery files, so the
// incremental git-commit path must be a no-op rather than extending a history the user switched
// off (issue 24773).
BOOST_AUTO_TEST_CASE( ZipFormatSkipsIncrementalAutosave )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.format = BACKUP_FORMAT::ZIP;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_zip_skips_incremental" ) );
    const wxString& path = project.PathStr();

    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxFileName::GetPathSeparator() + wxS( "p.kicad_pcb" ),
                   wxS( "(kicad_pcb (version 20240108))\n" ) );

    LOCAL_HISTORY history;

    auto saver = []( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
    {
        HISTORY_FILE_DATA entry;
        entry.relativePath = wxS( "p.kicad_pcb" );
        entry.content = "(kicad_pcb (version 20240108) (edited yes))\n";
        aFileData.push_back( std::move( entry ) );
    };

    history.RegisterSaver( &history, saver );

    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString ) );
    history.WaitForPendingSave();

    BOOST_CHECK_MESSAGE( history.GetHeadHash( path ).IsEmpty(),
                         "zip backup format must not create incremental autosave commits" );

    history.UnregisterSaver( &history );
}


// The Zip backup format must reliably write legacy recovery files on autosave so a crash does
// not lose work between manual saves (issue 24773).
BOOST_AUTO_TEST_CASE( ZipFormatWritesRecoveryFiles )
{
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.format = BACKUP_FORMAT::ZIP;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_zip_recovery_files" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();

    writeTextFile( path + sep + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );

    SETTINGS_MANAGER&   mgr = Pgm().GetSettingsManager();
    SCOPED_PROJECT_LOAD loadedProject( mgr, path + sep + wxS( "p.kicad_pro" ) );

    LOCAL_HISTORY history;

    auto saver = []( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
    {
        HISTORY_FILE_DATA entry;
        entry.relativePath = wxS( "p.kicad_pcb" );
        entry.content = "(kicad_pcb (version 20240108) (edited yes))\n";
        aFileData.push_back( std::move( entry ) );
    };

    history.RegisterSaver( &history, saver );

    BOOST_REQUIRE( history.RunRegisteredSaversAsAutosaveFiles( path ) );

    wxString autosavePath = path + sep + wxS( "_autosave-p.kicad_pcb" );
    BOOST_CHECK_MESSAGE( wxFileExists( autosavePath ),
                         "zip backup format must write autosave recovery files" );

    history.UnregisterSaver( &history );
}


// A content-identical autosave with a newer mtime (cloud-sync touch) must not be flagged
// stale, or recovery prompts fire on every open with nothing to restore (issue 24126).
BOOST_AUTO_TEST_CASE( CloudSyncTouchedAutosaveFalselyFlaggedStale )
{
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_cloudsync_autosave" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();

    // FindStaleAutosaveFiles resolves the autosave root through the active project, so it must
    // be loaded; the .kicad_pro must exist on disk first for LoadProject to succeed.
    writeTextFile( path + sep + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );

    SETTINGS_MANAGER&   mgr = Pgm().GetSettingsManager();
    SCOPED_PROJECT_LOAD loadedProject( mgr, path + sep + wxS( "p.kicad_pro" ) );

    const wxString sourcePath = path + sep + wxS( "p.kicad_pcb" );
    const wxString autosavePath = path + sep + wxS( "_autosave-p.kicad_pcb" );
    const wxString boardContent = wxS( "(kicad_pcb (version 20240108))\n" );

    // Byte-identical source and "_autosave-" companion, mirroring a clean save.
    writeTextFile( sourcePath, boardContent );
    writeTextFile( autosavePath, boardContent );

    LOCAL_HISTORY history;

    // Cloud-sync touch gives the identical autosave a strictly newer mtime.
    wxDateTime srcMtime = wxFileName( sourcePath ).GetModificationTime();
    wxDateTime newerMtime = srcMtime + wxTimeSpan::Seconds( 60 );
    BOOST_REQUIRE( wxFileName( autosavePath ).SetTimes( &newerMtime, &newerMtime, nullptr ) );

    std::vector<wxString> exts{ wxS( "kicad_pcb" ) };
    auto                  stale = history.FindStaleAutosaveFiles( path, exts );

    BOOST_CHECK_MESSAGE( stale.empty(),
                         "Content-identical autosave with newer mtime was flagged stale, "
                         "triggering a spurious recovery prompt (issue 24126)" );

    // Nor after a save, which makes them differ
    writeTextFile( sourcePath, wxS( "(kicad_pcb (version 20240108) (edited yes))\n" ) );
    history.RemoveAutosaveFiles( path, { sourcePath } );
    BOOST_CHECK( !wxFileExists( autosavePath ) );
}


// One from long before what the document is now would be offered at each opening
BOOST_AUTO_TEST_CASE( OutdatedAutosavesAreNotOffered )
{
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_outdated_autosave" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();

    writeTextFile( path + sep + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );

    SETTINGS_MANAGER&   mgr = Pgm().GetSettingsManager();
    SCOPED_PROJECT_LOAD loadedProject( mgr, path + sep + wxS( "p.kicad_pro" ) );

    const wxString              sourcePath = path + sep + wxS( "p.kicad_pcb" );
    const wxString              autosavePath = path + sep + wxS( "_autosave-p.kicad_pcb" );
    const std::vector<wxString> exts{ wxS( "kicad_pcb" ) };

    LOCAL_HISTORY history;

    auto offered = [&]( const wxString& aAutosaved, const wxTimeSpan& aAge )
                   {
                       writeTextFile( autosavePath, aAutosaved );

                       wxDateTime time = wxFileName( sourcePath ).GetModificationTime() - aAge;
                       BOOST_REQUIRE( wxFileName( autosavePath ).SetTimes( &time, &time, nullptr ) );

                       return history.FindStaleAutosaveFiles( path, exts ).size() == 1;
                   };

    writeTextFile( sourcePath, wxS( "(kicad_pcb (version 20240108))\n" ) );

    BOOST_CHECK( offered( wxS( "(kicad_pcb (version 20240108) (edited yes))\n" ), wxTimeSpan::Days( 20 ) ) );
    BOOST_CHECK( offered( wxS( "(kicad_pcb (version 20250108) (edited yes))\n" ), wxTimeSpan() ) );
    BOOST_CHECK( !offered( wxS( "(kicad_pcb (version 20240108) (edited yes))\n" ), wxTimeSpan::Days( 40 ) ) );
    BOOST_CHECK( !offered( wxS( "(kicad_pcb (version 20170108) (edited yes))\n" ), wxTimeSpan() ) );
    BOOST_CHECK( wxFileExists( autosavePath ) );
}


// Counterpart to the above: an autosave whose content genuinely differs (a real unsaved edit)
// must still be flagged stale so recovery continues to fire.
BOOST_AUTO_TEST_CASE( DivergentAutosaveStillFlaggedStale )
{
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_divergent_autosave" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();

    writeTextFile( path + sep + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );

    SETTINGS_MANAGER&   mgr = Pgm().GetSettingsManager();
    SCOPED_PROJECT_LOAD loadedProject( mgr, path + sep + wxS( "p.kicad_pro" ) );

    const wxString sourcePath = path + sep + wxS( "p.kicad_pcb" );
    const wxString autosavePath = path + sep + wxS( "_autosave-p.kicad_pcb" );

    // Autosave content diverges from the source, a genuine unsaved edit to recover.
    writeTextFile( sourcePath, wxS( "(kicad_pcb (version 20240108))\n" ) );
    writeTextFile( autosavePath, wxS( "(kicad_pcb (version 20240108) (edited yes))\n" ) );

    LOCAL_HISTORY history;

    wxDateTime srcMtime = wxFileName( sourcePath ).GetModificationTime();
    wxDateTime newerMtime = srcMtime + wxTimeSpan::Seconds( 60 );
    BOOST_REQUIRE( wxFileName( autosavePath ).SetTimes( &newerMtime, &newerMtime, nullptr ) );

    std::vector<wxString> exts{ wxS( "kicad_pcb" ) };
    auto                  stale = history.FindStaleAutosaveFiles( path, exts );

    BOOST_CHECK_MESSAGE( stale.size() == 1,
                         "Genuinely divergent autosave must still be flagged stale for recovery" );
}


// An unattended open refuses while there is something to decide on, before its project is the open one
BOOST_AUTO_TEST_CASE( UndecidedAutosavesOfAProjectThatIsNotOpen )
{
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_undecided_autosave" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();
    const wxString  sourcePath = path + sep + wxS( "p.kicad_pcb" );
    const wxString  autosavePath = path + sep + wxS( "_autosave-p.kicad_pcb" );

    writeTextFile( sourcePath, wxS( "(kicad_pcb (version 20240108))\n" ) );
    writeTextFile( autosavePath, wxS( "(kicad_pcb (version 20240108) (edited yes))\n" ) );

    wxDateTime newerMtime = wxFileName( sourcePath ).GetModificationTime() + wxTimeSpan::Seconds( 60 );
    BOOST_REQUIRE( wxFileName( autosavePath ).SetTimes( &newerMtime, &newerMtime, nullptr ) );

    LOCAL_HISTORY history;

    BOOST_CHECK( history.UndecidedAutosaves( path, wxS( "kicad_pcb" ) ).Contains( autosavePath ) );
    BOOST_CHECK( history.UndecidedAutosaves( path, wxS( "kicad_sch" ) ).IsEmpty() );

    // The folder of another project's autosaves isn't known, and must not be mistaken for this one's
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::USER_DIR;
    BOOST_CHECK( history.UndecidedAutosaves( path, wxS( "kicad_pcb" ) ).IsEmpty() );
}


// Saving or reverting a document must cost no other file its autosave, which may be all there is
// of unsaved work in it.
BOOST_AUTO_TEST_CASE( OnlyTheGivenFilesAutosavesAreRemoved )
{
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_revert_autosave" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();

    writeTextFile( path + sep + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );

    SETTINGS_MANAGER&   mgr = Pgm().GetSettingsManager();
    SCOPED_PROJECT_LOAD loadedProject( mgr, path + sep + wxS( "p.kicad_pro" ) );

    const wxString sourcePath = path + sep + wxS( "p.kicad_pcb" );
    const wxString autosavePath = path + sep + wxS( "_autosave-p.kicad_pcb" );
    const wxString others[] = { path + sep + wxS( "_autosave-p.kicad_sch" ),
                                path + sep + wxS( "_autosave-other.kicad_pcb" ),
                                path + sep + wxS( "p.recovered.2026-01-01_000000.kicad_pcb" ) };

    writeTextFile( sourcePath, wxS( "(kicad_pcb)\n" ) );

    for( const wxString& other : others )
        writeTextFile( other, wxS( "(edited yes)\n" ) );

    LOCAL_HISTORY history;

    history.RegisterSaver( &history,
                           []( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                           {
                               aFileData.push_back( { .relativePath = wxS( "p.kicad_pcb" ),
                                                      .content = "(kicad_pcb (edited yes))\n" } );
                           } );
    BOOST_REQUIRE( history.RunRegisteredSaversAsAutosaveFiles( path ) );
    history.UnregisterSaver( &history );

    history.RemoveAutosaveFiles( path, {} );
    BOOST_CHECK( wxFileExists( autosavePath ) );

    history.RemoveAutosaveFiles( path, { sourcePath } );
    BOOST_CHECK( !wxFileExists( autosavePath ) );

    for( const wxString& other : others )
        BOOST_CHECK_MESSAGE( wxFileExists( other ), other );
}


// What a crashed session left stays until the user has decided on it, also if another program has
// written the document since, and whatever is saved or autosaved meanwhile.
BOOST_AUTO_TEST_CASE( AutosavesOfAnEarlierSessionAreKept )
{
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;
    Pgm().GetCommonSettings()->m_Backup.format = BACKUP_FORMAT::ZIP;
    Pgm().GetCommonSettings()->m_Backup.location = BACKUP_LOCATION::PROJECT_DIR;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_earlier_autosave" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();

    writeTextFile( path + sep + wxS( "p.kicad_pro" ), wxS( "{}\n" ) );

    SETTINGS_MANAGER&   mgr = Pgm().GetSettingsManager();
    SCOPED_PROJECT_LOAD loadedProject( mgr, path + sep + wxS( "p.kicad_pro" ) );

    const wxString              sourcePath = path + sep + wxS( "p.kicad_pcb" );
    const wxString              autosavePath = path + sep + wxS( "_autosave-p.kicad_pcb" );
    const std::string           onDisk = "(kicad_pcb (theirs))\n";
    const std::vector<wxString> exts{ wxS( "kicad_pcb" ) };
    std::string                 content = onDisk;

    writeTextFile( sourcePath, wxString::FromUTF8( onDisk ) );
    writeTextFile( autosavePath, wxS( "(kicad_pcb (crashed))\n" ) );

    wxDateTime older = wxFileName( sourcePath ).GetModificationTime() - wxTimeSpan::Seconds( 60 );
    BOOST_REQUIRE( wxFileName( autosavePath ).SetTimes( &older, &older, nullptr ) );

    TRACKED_FILES::Instance().Track( sourcePath, onDisk, onDisk );

    LOCAL_HISTORY history;

    BOOST_CHECK_EQUAL( history.FindStaleAutosaveFiles( path, exts ).size(), 1 );
    BOOST_CHECK( !history.UndecidedAutosaves( path, wxS( "kicad_pcb" ) ).IsEmpty() );

    history.RemoveAutosaveFiles( path, { sourcePath } );
    BOOST_CHECK_EQUAL( readTextFile( autosavePath ), "(kicad_pcb (crashed))\n" );

    history.RegisterSaver( &history,
                           [&content]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                           {
                               aFileData.push_back( { .relativePath = wxS( "p.kicad_pcb" ), .content = content } );
                           } );

    // Another editor's autosave leaves the unedited board alone
    history.RunRegisteredSaversAsAutosaveFiles( path );
    BOOST_CHECK_EQUAL( readTextFile( autosavePath ), "(kicad_pcb (crashed))\n" );

    content = "(kicad_pcb (edited))\n";
    BOOST_REQUIRE( history.RunRegisteredSaversAsAutosaveFiles( path ) );
    BOOST_CHECK_EQUAL( readTextFile( autosavePath ), content );

    const wxString kept = path + sep + wxS( "p.recovered." ) + older.Format( wxS( "%Y-%m-%d_%H%M%S" ) )
                          + wxS( ".kicad_pcb" );

    BOOST_REQUIRE_MESSAGE( wxFileExists( kept ), kept );
    BOOST_CHECK_EQUAL( readTextFile( kept ), "(kicad_pcb (crashed))\n" );

    // The edit is undone
    content = onDisk;
    history.RunRegisteredSaversAsAutosaveFiles( path );
    BOOST_CHECK( !wxFileExists( autosavePath ) );
    BOOST_CHECK( wxFileExists( kept ) );

    history.UnregisterSaver( &history );
    TRACKED_FILES::Instance().Untrack( sourcePath );
}


BOOST_AUTO_TEST_CASE( EnforceSizeLimitKeepsUnstagedFilesInNextSnapshot )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_trim_partial_save" ) );
    const wxString& path = project.PathStr();
    const wxString  sep = wxFileName::GetPathSeparator();

    writeTextFile( path + sep + wxS( "trim.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + sep + wxS( "trim.kicad_pcb" ), wxS( "(kicad_pcb (version 20240108))\n" ) );
    writeTextFile( path + sep + wxS( "trim.kicad_sch" ), wxS( "(kicad_sch (version 20240108))\n" ) );

    LOCAL_HISTORY history;
    BOOST_REQUIRE( history.CommitFullProjectSnapshot( path, wxS( "Initial" ) ) );

    writeTextFile( path + sep + wxS( "trim.kicad_pcb" ), wxS( "(kicad_pcb (version 20240108) (net 1))\n" ) );
    BOOST_REQUIRE( history.CommitFullProjectSnapshot( path, wxS( "Second" ) ) );

    BOOST_REQUIRE( history.EnforceSizeLimit( path, 1 ) );

    writeTextFile( path + sep + wxS( "trim.kicad_sch" ), wxS( "(kicad_sch (version 20240108) (mod))\n" ) );
    BOOST_REQUIRE( history.CommitSnapshot( { path + sep + wxS( "trim.kicad_sch" ) }, wxS( "Sch Save" ) ) );

    wxString        historyDir = path + sep + wxS( ".history" );
    git_repository* repo = nullptr;
    BOOST_REQUIRE( git_repository_open( &repo, historyDir.mb_str().data() ) == 0 );

    git_oid     headOid;
    git_commit* head = nullptr;
    git_tree*   tree = nullptr;
    BOOST_REQUIRE( git_reference_name_to_id( &headOid, repo, "HEAD" ) == 0 );
    BOOST_REQUIRE( git_commit_lookup( &head, repo, &headOid ) == 0 );
    BOOST_REQUIRE( git_commit_tree( &tree, head ) == 0 );

    BOOST_CHECK_MESSAGE( git_tree_entry_byname( tree, "trim.kicad_sch" ),
                         "schematic missing from snapshot after trim" );
    BOOST_CHECK_MESSAGE( git_tree_entry_byname( tree, "trim.kicad_pcb" ), "board dropped from snapshot after trim" );
    BOOST_CHECK_MESSAGE( git_tree_entry_byname( tree, "trim.kicad_pro" ),
                         "project file dropped from snapshot after trim" );

    git_tree_free( tree );
    git_commit_free( head );
    git_repository_free( repo );
}


// A snapshot must serialize the live project settings, not copy the stale file from disk.
BOOST_AUTO_TEST_CASE( ProjectSnapshotCarriesUnsavedSettings )
{
    SNAPSHOT_PROJECT tc( wxS( "kicad_qa_pro_snapshot" ), wxS( "snap.kicad_pro" ) );
    BOOST_REQUIRE( tc.m_mgr.SaveProject() );

    BOARD_DESIGN_SETTINGS bds( &tc.ProjectFile(), "board.design_settings" );
    addViaStackPreset( bds, wxS( "History Preset" ) );

    std::string bytes = snapshotProjectBytes( tc.Project() );

    BOOST_CHECK_MESSAGE( bytes.find( "History Preset" ) != std::string::npos,
                         "project file snapshot must carry the unsaved via stack preset" );
}


// The snapshot flush must not swallow the next real save.
BOOST_AUTO_TEST_CASE( ProjectSaveStillWritesAfterSnapshot )
{
    SNAPSHOT_PROJECT tc( wxS( "kicad_qa_pro_snapshot_save" ), wxS( "snapsave.kicad_pro" ) );
    BOOST_REQUIRE( tc.m_mgr.SaveProject() );

    PROJECT_FILE&         projectFile = tc.ProjectFile();
    BOARD_DESIGN_SETTINGS bds( &projectFile, "board.design_settings" );
    addViaStackPreset( bds, wxS( "History Preset" ) );

    projectFile.m_TextVars[wxS( "HISTORY_VAR" )] = wxS( "kept" );

    snapshotProjectBytes( tc.Project() );

    BOOST_CHECK_MESSAGE( projectFile.SaveToFile( tc.m_tempDir.PathStr() ),
                         "a real save after the snapshot must still write the file" );

    std::string onDisk = readTextFile( tc.m_proPath );

    BOOST_CHECK_MESSAGE( onDisk.find( "History Preset" ) != std::string::npos,
                         "the via stack preset must reach the file after the snapshot" );
    BOOST_CHECK_MESSAGE( onDisk.find( "HISTORY_VAR" ) != std::string::npos,
                         "the text variable must reach the file after the snapshot" );
}


// A snapshot of a clean project must not make the next save rewrite an unchanged file (#24402).
BOOST_AUTO_TEST_CASE( ProjectSnapshotDoesNotDirtyACleanProject )
{
    SNAPSHOT_PROJECT tc( wxS( "kicad_qa_pro_snapshot_clean" ), wxS( "snapclean.kicad_pro" ) );

    PROJECT_FILE&         projectFile = tc.ProjectFile();
    BOARD_DESIGN_SETTINGS bds( &projectFile, "board.design_settings" );

    BOOST_REQUIRE( tc.m_mgr.SaveProject() );

    std::string before = readTextFile( tc.m_proPath );

    snapshotProjectBytes( tc.Project() );

    BOOST_CHECK_MESSAGE( !projectFile.SaveToFile( tc.m_tempDir.PathStr() ),
                         "an unchanged project must not be rewritten after a snapshot" );
    BOOST_CHECK_EQUAL( before, readTextFile( tc.m_proPath ) );
}


// History compares read the rules and library tables from the snapshot, so it must track them
BOOST_AUTO_TEST_CASE( ProjectSnapshotTracksRulesAndLibTables )
{
    LIBGIT2_SCOPE              libgit;
    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    SNAPSHOT_PROJECT tc( wxS( "kicad_qa_pro_snapshot_files" ), wxS( "files.kicad_pro" ) );
    const wxString   rules = tc.m_tempDir.ChildPathStr( wxS( "files.kicad_dru" ) );
    const wxString   path = tc.Project().GetProjectPath();

    writeTextFile( rules, wxS( "(version 1)\n" ) );
    writeTextFile( tc.m_tempDir.ChildPathStr( wxS( "fp-lib-table" ) ), wxS( "(fp_lib_table)\n" ) );

    LOCAL_HISTORY history;
    history.RegisterProjectSaver( &tc.Project() );

    auto headHas = [&]( const char* aName )
    {
        git_repository* repo = nullptr;
        BOOST_REQUIRE( git_repository_open( &repo, ( path + wxS( ".history" ) ).mb_str().data() ) == 0 );

        git_oid     headOid;
        git_commit* head = nullptr;
        git_tree*   tree = nullptr;
        BOOST_REQUIRE( git_reference_name_to_id( &headOid, repo, "HEAD" ) == 0 );
        BOOST_REQUIRE( git_commit_lookup( &head, repo, &headOid ) == 0 );
        BOOST_REQUIRE( git_commit_tree( &tree, head ) == 0 );

        const bool found = git_tree_entry_byname( tree, aName ) != nullptr;

        git_tree_free( tree );
        git_commit_free( head );
        git_repository_free( repo );
        return found;
    };

    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Save" ), wxS( "pcb" ) ) );
    BOOST_CHECK( headHas( "files.kicad_dru" ) );
    BOOST_CHECK( headHas( "fp-lib-table" ) );

    BOOST_REQUIRE( wxRemoveFile( rules ) );
    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Save" ), wxS( "pcb" ) ) );
    BOOST_CHECK( !headHas( "files.kicad_dru" ) );

    history.UnregisterSaver( &tc.Project() );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26358
BOOST_AUTO_TEST_CASE( UnusableHistoryIsReportedUntilABackupSucceeds )
{
    LIBGIT2_SCOPE              libgit2;
    SCOPED_PGM_BACKUP_SETTINGS backupSettings;
    SNAPSHOT_PROJECT           project( wxS( "history_report" ), wxS( "report.kicad_pro" ) );

    const wxString projectPath = project.Project().GetProjectPath();
    const wxString key = wxS( "local-history:" ) + projectPath;
    const wxString store = wxFileName( PATHS::GetUserCachePath(), wxS( "notifications.json" ) ).GetFullPath();

    // The QA process shares the user's notification file, so put it back afterwards
    struct FILE_RESTORE
    {
        explicit FILE_RESTORE( const wxString& aPath ) :
                m_path( aPath ),
                m_existed( wxFileExists( aPath ) )
        {
            if( m_existed )
                wxCopyFile( m_path, m_backup );
        }

        ~FILE_RESTORE()
        {
            if( m_existed )
                wxRenameFile( m_backup, m_path, true );
            else if( wxFileExists( m_path ) )
                wxRemoveFile( m_path );
        }

        wxString m_path;
        wxString m_backup = m_path + wxS( ".qa" );
        bool     m_existed;
    } restoreStore( store );

    auto isReported = [&]()
    {
        wxAppConsole::GetInstance()->ProcessPendingEvents();

        if( !wxFileExists( store ) )
            return false;

        nlohmann::json saved = nlohmann::json::parse( readTextFile( store ) );

        return std::any_of( saved.begin(), saved.end(),
                            [&]( const nlohmann::json& aEntry )
                            {
                                return aEntry.at( "key" ) == std::string( key.utf8_str() );
                            } );
    };

    LOCAL_HISTORY history;
    history.RegisterProjectSaver( &project.Project() );

    // A gitdir link to nowhere makes libgit2 refuse the repository
    const wxString gitLink = projectPath + wxS( ".history/.git" );
    BOOST_REQUIRE( wxFileName::Mkdir( projectPath + wxS( ".history" ), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) );
    writeTextFile( gitLink, wxS( "gitdir: missing\n" ) );

    history.RunRegisteredSaversAndCommit( projectPath, wxS( "PCB Save" ), wxS( "pcb" ) );
    BOOST_CHECK( isReported() );

    // A lasting fault stays dismissed
    Pgm().GetNotificationsManager().Remove( key );
    history.RunRegisteredSaversAndCommit( projectPath, wxS( "PCB Save" ), wxS( "pcb" ) );
    BOOST_CHECK( !isReported() );

    Pgm().GetNotificationsManager().CreateOrUpdate( key, wxS( "stale" ), wxEmptyString );
    BOOST_REQUIRE( wxRemoveFile( gitLink ) );

    history.RunRegisteredSaversAndCommit( projectPath, wxS( "PCB Save" ), wxS( "pcb" ) );
    BOOST_CHECK( !isReported() );
}


// A history whose HEAD commit object is gone must be refused, not dereferenced
BOOST_AUTO_TEST_CASE( MissingHeadCommitIsRefused )
{
    LIBGIT2_SCOPE              libgit2;
    SCOPED_PGM_BACKUP_SETTINGS backupSettings;
    SNAPSHOT_PROJECT           project( wxS( "history_headless" ), wxS( "headless.kicad_pro" ) );

    const wxString projectPath = project.Project().GetProjectPath();
    LOCAL_HISTORY  history;

    BOOST_REQUIRE( history.CommitFullProjectSnapshot( projectPath, wxS( "Initial" ) ) );

    const wxString hash = history.GetHeadHash( projectPath );

    removeLooseObject( projectPath + wxS( ".history/.git/" ), hash );

    writeTextFile( project.m_proPath, wxS( "{ \"meta\": { \"version\": 3 }, \"changed\": true }\n" ) );

    BOOST_CHECK( !history.HeadNewerThanLastSave( projectPath ) );
    BOOST_CHECK( !history.CommitFullProjectSnapshot( projectPath, wxS( "Close" ) ) );
}


// A file that opens but cannot be read must fail that snapshot, not throw out of the save
BOOST_AUTO_TEST_CASE( UnreadableSourceFailsTheSnapshotQuietly )
{
    LIBGIT2_SCOPE              libgit2;
    SCOPED_PGM_BACKUP_SETTINGS backupSettings;
    SNAPSHOT_PROJECT           project( wxS( "history_unreadable" ), wxS( "unreadable.kicad_pro" ) );

    const wxString projectPath = project.Project().GetProjectPath();
    LOCAL_HISTORY  history;
    int            owner = 0;

    // A directory is the portable stand-in for a drive that fails mid-read
    history.RegisterSaver( &owner,
                           [&]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                           {
                               HISTORY_FILE_DATA entry;
                               entry.relativePath = wxS( "unreadable.kicad_pcb" );
                               entry.sourcePath = projectPath;
                               aFileData.push_back( entry );
                           } );

    BOOST_CHECK_NO_THROW( history.RunRegisteredSaversAndCommit( projectPath, wxS( "PCB Save" ), wxS( "pcb" ) ) );
}


// A lost blob in an older snapshot must not take down the next one
BOOST_AUTO_TEST_CASE( MissingBlobDoesNotStopTheNextSnapshot )
{
    LIBGIT2_SCOPE              libgit2;
    SCOPED_PGM_BACKUP_SETTINGS backupSettings;
    SNAPSHOT_PROJECT           project( wxS( "history_blobless" ), wxS( "blobless.kicad_pro" ) );

    const wxString projectPath = project.Project().GetProjectPath();
    LOCAL_HISTORY  history;

    BOOST_REQUIRE( history.CommitFullProjectSnapshot( projectPath, wxS( "Initial" ) ) );

    git_repository* repo = nullptr;
    git_object*     blob = nullptr;
    const wxString  gitDir = projectPath + wxS( ".history/.git/" );

    BOOST_REQUIRE_EQUAL( git_repository_open( &repo, gitDir.utf8_str() ), 0 );
    BOOST_REQUIRE_EQUAL( git_revparse_single( &blob, repo, "HEAD:blobless.kicad_pro" ), 0 );

    const wxString hash = wxString::FromUTF8( git_oid_tostr_s( git_object_id( blob ) ) );
    git_object_free( blob );
    git_repository_free( repo );

    // Without the index the file can be staged again, so only the diff meets the lost blob
    removeLooseObject( gitDir, hash );
    BOOST_REQUIRE( wxRemoveFile( gitDir + wxS( "index" ) ) );
    writeTextFile( project.m_proPath, wxS( "{ \"meta\": { \"version\": 3 }, \"changed\": true }\n" ) );

    BOOST_CHECK( history.CommitFullProjectSnapshot( projectPath, wxS( "Close" ) ) );
}


// A lost branch ref must not restart the history and orphan the tagged snapshots
BOOST_AUTO_TEST_CASE( LostBranchIsNotRestarted )
{
    LIBGIT2_SCOPE              libgit2;
    SCOPED_PGM_BACKUP_SETTINGS backupSettings;
    SNAPSHOT_PROJECT           project( wxS( "history_branchless" ), wxS( "branchless.kicad_pro" ) );

    const wxString projectPath = project.Project().GetProjectPath();
    LOCAL_HISTORY  history;

    BOOST_REQUIRE( history.CommitFullProjectSnapshot( projectPath, wxS( "Initial" ) ) );
    BOOST_REQUIRE( history.TagSave( projectPath, wxS( "project" ) ) );

    git_repository* repo = nullptr;
    git_reference*  head = nullptr;
    const wxString  gitDir = projectPath + wxS( ".history/.git/" );

    BOOST_REQUIRE_EQUAL( git_repository_open( &repo, gitDir.utf8_str() ), 0 );
    BOOST_REQUIRE_EQUAL( git_reference_lookup( &head, repo, "HEAD" ), 0 );

    const wxString branch = gitDir + wxString::FromUTF8( git_reference_symbolic_target( head ) );
    git_reference_free( head );
    git_repository_free( repo );

    BOOST_REQUIRE( wxRemoveFile( branch ) );

    BOOST_CHECK( !history.CommitFullProjectSnapshot( projectPath, wxS( "Close" ) ) );
    BOOST_CHECK( !history.CommitDuplicateOfLastSave( projectPath, wxS( "project" ), wxS( "Discard" ) ) );
    BOOST_REQUIRE( wxRemoveFile( gitDir + wxS( "refs/tags/Save_project_1" ) ) );
    BOOST_REQUIRE( wxRemoveFile( gitDir + wxS( "refs/tags/Last_Save_project" ) ) );
    BOOST_CHECK( !history.CommitFullProjectSnapshot( projectPath, wxS( "Close" ) ) );
}


BOOST_AUTO_TEST_CASE( ReusedAddressReplacesExpiredSaver )
{
    LIBGIT2_SCOPE              libgit2;
    SCOPED_PGM_BACKUP_SETTINGS backupSettings;
    SNAPSHOT_PROJECT           project( wxS( "history_reuse" ), wxS( "reuse.kicad_pro" ) );
    LOCAL_HISTORY              history;
    int                        document = 0;
    bool                       ran = false;

    std::shared_ptr<int> first = std::make_shared<int>( 0 );
    history.RegisterSaver( &document, []( const wxString&, std::vector<HISTORY_FILE_DATA>& ) {}, first );
    first.reset();

    std::shared_ptr<int> second = std::make_shared<int>( 0 );
    history.RegisterSaver(
            &document,
            [&]( const wxString&, std::vector<HISTORY_FILE_DATA>& )
            {
                ran = true;
            },
            second );

    history.RunRegisteredSaversAndCommit( project.Project().GetProjectPath(), wxS( "Autosave" ) );
    history.WaitForPendingSave();

    BOOST_CHECK( ran );
}


// Edits dropped for another program's version are only in the history.  That is the version on
// disk by then, so opening the project again must not offer to restore them over it.
BOOST_AUTO_TEST_CASE( PreservedEditsAreKeptAndNotOfferedForRecovery )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_preserve" ) );
    const wxString           path = project.PathStr() + wxFileName::GetPathSeparator();
    const wxString           board = path + wxS( "keep.kicad_pcb" );
    const wxString           relative = wxS( "keep.kicad_pcb" );

    writeTextFile( path + wxS( "keep.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( board, wxS( "(kicad_pcb (theirs))\n" ) );

    LOCAL_HISTORY           history;
    const HISTORY_FILE_DATA mine{ .relativePath = relative, .content = "(kicad_pcb (mine))\n" };
    const HISTORY_FILE_DATA theirs{ .relativePath = relative, .content = "(kicad_pcb (theirs))\n" };

    BOOST_REQUIRE( history.CommitContents( path, { mine }, wxS( "Unsaved edits" ), true ) );
    const wxString kept = history.GetHeadHash( path );

    // As after a crash right then
    BOOST_CHECK( !history.HeadNewerThanLastSave( path ) );

    history.CommitSavedContents( path, { theirs }, wxS( "Loaded" ), wxS( "pcb" ) );
    history.WaitForPendingSave();

    BOOST_CHECK( history.GetHeadHash( path ) != kept );
    BOOST_CHECK( !history.HeadNewerThanLastSave( path ) );
    BOOST_CHECK_EQUAL( readTextFile( board ), "(kicad_pcb (theirs))\n" );

    // Trimming to nearly nothing must leave the only copy there is
    git_repository* repo = nullptr;
    git_reference*  tag = nullptr;

    BOOST_REQUIRE( history.EnforceSizeLimit( path, 1 ) );
    BOOST_REQUIRE_EQUAL( git_repository_open( &repo, ( path + wxS( ".history" ) ).utf8_string().c_str() ), 0 );
    BOOST_REQUIRE_EQUAL( git_reference_lookup( &tag, repo, "refs/tags/Save_kept_1" ), 0 );

    const wxString trimmed = wxString::FromUTF8( git_oid_tostr_s( git_reference_target( tag ) ) );

    git_reference_free( tag );
    git_repository_free( repo );

    BOOST_REQUIRE( history.RestoreCommit( path, trimmed, nullptr ) );
    BOOST_CHECK_EQUAL( readTextFile( board ), "(kicad_pcb (mine))\n" );
}


// Loading can normalize a document, which then differs from its file without having been edited.
// That is no unsaved work, and a snapshot has to hold what the file does.
BOOST_AUTO_TEST_CASE( UneditedDocumentIsNotOfferedForRecovery )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_normalized" ) );
    const wxString           path = project.PathStr() + wxFileName::GetPathSeparator();
    const wxString           sheet = path + wxS( "a.kicad_sch" );
    const std::string        onDisk = "(kicad_sch (first) (second))\n";
    std::string              normalized = "(kicad_sch (second) (first))\n";
    HISTORY_FILE_DATA        entry{ .relativePath = wxS( "a.kicad_sch" ), .content = normalized };

    entry.prettify = true;
    KICAD_FORMAT::Prettify( normalized, entry.formatMode );

    writeTextFile( path + wxS( "a.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( sheet, wxString::FromUTF8( onDisk ) );
    TRACKED_FILES::Instance().Track( sheet, onDisk, normalized );

    LOCAL_HISTORY history;
    history.RegisterSaver( &history,
                           [&entry]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                           {
                               aFileData.push_back( entry );
                           } );

    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Save" ), wxS( "sch" ) ) );
    BOOST_CHECK( !history.HeadNewerThanLastSave( path ) );
    BOOST_REQUIRE( history.RestoreCommit( path, history.GetHeadHash( path ), nullptr ) );
    BOOST_CHECK_EQUAL( readTextFile( sheet ), onDisk );

    history.UnregisterSaver( &history );
    TRACKED_FILES::Instance().Untrack( sheet );
}


// The history has one line of snapshots for all documents of a project.  Saving the schematic must
// not pass off the board's unsaved state, in the snapshot below, as saved.
BOOST_AUTO_TEST_CASE( SavingOneDocumentLeavesTheOthersRecoveryAlone )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_other_unsaved" ) );
    const wxString           path = project.PathStr() + wxFileName::GetPathSeparator();

    writeTextFile( path + wxS( "a.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxS( "a.kicad_pcb" ), wxS( "(kicad_pcb (saved))\n" ) );
    writeTextFile( path + wxS( "a.kicad_sch" ), wxS( "(kicad_sch (saved))\n" ) );

    LOCAL_HISTORY           history;
    const HISTORY_FILE_DATA board{ .relativePath = wxS( "a.kicad_pcb" ), .content = "(kicad_pcb (unsaved))\n" };
    const HISTORY_FILE_DATA schematic{ .relativePath = wxS( "a.kicad_sch" ), .content = "(kicad_sch (saved))\n" };

    history.RegisterSaver( &history,
                           [&board]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                           {
                               aFileData.push_back( board );
                           } );
    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString ) );
    history.UnregisterSaver( &history );

    history.CommitSavedContents( path, { schematic }, wxS( "Autosave" ), wxS( "sch" ) );
    history.WaitForPendingSave();
    BOOST_CHECK( history.HeadNewerThanLastSave( path ) );

    writeTextFile( path + wxS( "a.kicad_pcb" ), wxS( "(kicad_pcb (unsaved))\n" ) );
    history.CommitSavedContents( path, { board }, wxS( "Autosave" ), wxS( "pcb" ) );
    history.WaitForPendingSave();
    BOOST_CHECK( !history.HeadNewerThanLastSave( path ) );

    // The schematic is saved once more while the snapshot of a board save is made, and then KiCad
    // crashes: what the history lacks is newer than it
    const HISTORY_FILE_DATA next{ .relativePath = wxS( "a.kicad_pcb" ), .content = "(kicad_pcb (next))\n" };

    writeTextFile( path + wxS( "a.kicad_pcb" ), wxS( "(kicad_pcb (next))\n" ) );
    writeTextFile( path + wxS( "a.kicad_sch" ), wxS( "(kicad_sch (next))\n" ) );
    history.CommitSavedContents( path, { next }, wxS( "Autosave" ), wxS( "pcb" ) );
    history.WaitForPendingSave();
    BOOST_CHECK( !history.HeadNewerThanLastSave( path ) );
}


// Every file that was ever in a snapshot stays in the next ones.  One that no sheet uses any more is no unsaved work, but
// whatever is or may be used is still offered after a crash.
BOOST_AUTO_TEST_CASE( FileOfRemovedSheetIsNotOfferedForRecovery )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    const auto schematic =
            []( const std::vector<std::string>& aSheets, const std::string& aText )
            {
                std::string content = "(kicad_sch\n\t(text \"" + aText + "\")\n";

                for( const std::string& sheet : aSheets )
                    content += "\t(sheet (property \"Sheetfile\" \"" + sheet + "\"))\n";

                return content + ")\n";
            };

    using FILES = std::map<wxString, std::string>;

    const wxString pro = wxS( "a.kicad_pro" ), pcb = wxS( "a.kicad_pcb" ), root = wxS( "a.kicad_sch" );
    const wxString used = wxS( "sub/used.kicad_sch" ), dead = wxS( "dead.kicad_sch" ), deep = wxS( "deep.kicad_sch" );

    // All is on disk as in the newest snapshot, but for the file of the sheet that was removed
    const FILES saved = { { pro, "{}\n" },
                          { pcb, "(kicad_pcb (saved))\n" },
                          { root, schematic( { "sub/used.kicad_sch" }, "a \\\" ) quote" ) },
                          { used, schematic( { "../deep.kicad_sch" }, "used" ) } };

    // HEAD's files, those on disk, and whether KiCad asks
    const auto asks =
            [&]( const FILES& aSnapshot, const FILES& aDisk )
            {
                KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_removed_sheet" ) );
                const wxString           path = project.PathStr() + wxFileName::GetPathSeparator();
                LOCAL_HISTORY            history;

                wxFileName::Mkdir( path + wxS( "sub" ) );

                for( const auto& [name, content] : aDisk )
                    writeTextFile( path + name, wxString::FromUTF8( content ) );

                // Without a project on disk there is no history
                if( !aDisk.contains( pro ) )
                    writeTextFile( path + wxS( "other.kicad_pro" ), wxS( "{}\n" ) );

                history.RegisterSaver( &history,
                                       [&]( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                                       {
                                           for( const auto& [name, content] : aSnapshot )
                                               aFileData.push_back( { .relativePath = name, .content = content } );
                                       } );
                BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString ) );
                history.WaitForPendingSave();
                history.UnregisterSaver( &history );
                BOOST_CHECK_EQUAL( history.HeadNewerThanLastSave( path ), !history.UnsavedFiles( path ).empty() );

                return history.HeadNewerThanLastSave( path );
            };

    const auto with =
            []( FILES aFiles, const FILES& aOthers )
            {
                for( const auto& [name, content] : aOthers )
                    aFiles[name] = content;

                return aFiles;
            };

    const auto without =
            []( FILES aFiles, const wxString& aName )
            {
                aFiles.erase( aName );
                return aFiles;
            };

    FILES plain = with( saved, { { used, schematic( {}, "used" ) } } );
    FILES snapshot = with( plain, { { dead, schematic( {}, "dead" ) } } );

    BOOST_TEST_CONTEXT( "the removed sheet's file is gone, or still there with other contents" )
    {
        BOOST_CHECK( !asks( snapshot, plain ) );
        BOOST_CHECK( !asks( snapshot, with( plain, { { dead, schematic( {}, "older" ) } } ) ) );
    }

    BOOST_TEST_CONTEXT( "top-level sheets are those of the project file" )
    {
        const FILES top = { { pro, R"({"schematic": {"top_level_sheets": [{"filename": "a.kicad_sch"}, {"filename": "dead.kicad_sch"}]}})" } };
        BOOST_CHECK( asks( with( snapshot, top ), with( plain, top ) ) );
    }

    BOOST_TEST_CONTEXT( "a real change beside it" )
    {
        BOOST_CHECK( asks( with( snapshot, { { pcb, "(kicad_pcb (unsaved))\n" } } ), plain ) );
        BOOST_CHECK( asks( with( snapshot, { { used, schematic( {}, "unsaved" ) } } ), plain ) );
        BOOST_CHECK( asks( with( snapshot, { { pro, "{\"a\": 1}\n" } } ), plain ) );
    }

    BOOST_TEST_CONTEXT( "a new sheet that was never written" )
    {
        BOOST_CHECK( asks( with( plain, { { root, schematic( { "sub/used.kicad_sch", "new.kicad_sch" }, "a" ) },
                                          { wxS( "new.kicad_sch" ), schematic( {}, "new" ) } } ),
                           plain ) );
    }

    BOOST_TEST_CONTEXT( "a file that is gone while its sheet is used" )
    {
        BOOST_CHECK( asks( snapshot, without( plain, used ) ) );
        BOOST_CHECK( asks( snapshot, without( plain, root ) ) );
        BOOST_CHECK( asks( snapshot, without( plain, pcb ) ) );
    }

    BOOST_TEST_CONTEXT( "a sheet below another" )
    {
        const FILES below = { { used, schematic( { "deep.kicad_sch" }, "used" ) } };
        BOOST_CHECK( asks( with( with( snapshot, below ), { { deep, schematic( {}, "deep" ) } } ), with( plain, below ) ) );
    }

    BOOST_TEST_CONTEXT( "what can't be told for sure may use any file" )
    {
        // A path that leaves the directory, a variable, a used sheet that the snapshot lacks, damaged files
        BOOST_CHECK( asks( with( saved, { { dead, schematic( {}, "dead" ) }, { deep, schematic( {}, "deep" ) } } ),
                           with( saved, { { deep, schematic( {}, "deep" ) } } ) ) );

        for( const std::string& content : { schematic( { "${DIR}/b.kicad_sch" }, "a" ), schematic( { "lacking.kicad_sch" }, "a" ),
                                            schematic( {}, "a" ) + ")", std::string( "(kicad_sch (text \"a" ),
                                            std::string( "(kicad_sch (text" ),
                                            std::string( "(kicad_sch (sheet (property \"File\" \"dead.kicad_sch\")))\n" ), std::string( "<<<<<<< mine\n" ) } )
        {
            BOOST_CHECK_MESSAGE( asks( with( snapshot, { { root, content } } ), with( plain, { { root, content } } ) ), content );
        }

        for( const std::string& content : { "{", "[]", R"({"schematic": {"top_level_sheets": [1]}})",
                                            R"({"schematic": {"top_level_sheets": "a.kicad_sch"}})" } )
        {
            BOOST_CHECK_MESSAGE( asks( with( snapshot, { { pro, content } } ), with( plain, { { pro, content } } ) ), content );
        }

        BOOST_CHECK( asks( without( snapshot, pro ), plain ) );
    }
}


// What the question tells of each file
BOOST_AUTO_TEST_CASE( UnsavedFilesSayByHowMuchTheyDiffer )
{
    LIBGIT2_SCOPE libgit;

    SCOPED_PGM_BACKUP_SETTINGS restorePgmBackup;

    KI_TEST::SCOPED_TEMP_DIR project( wxS( "kicad_qa_unsaved_files" ) );
    const wxString           path = project.PathStr() + wxFileName::GetPathSeparator();
    LOCAL_HISTORY            history;

    writeTextFile( path + wxS( "a.kicad_pro" ), wxS( "{}\n" ) );
    writeTextFile( path + wxS( "a.kicad_pcb" ), wxS( "(kicad_pcb\n(old)\n)\n" ) );

    history.RegisterSaver( &history,
                           []( const wxString&, std::vector<HISTORY_FILE_DATA>& aFileData )
                           {
                               aFileData.push_back( { .relativePath = wxS( "a.kicad_pcb" ), .content = "(kicad_pcb\n(new)\n(more)\n)\n" } );
                               aFileData.push_back( { .relativePath = wxS( "a.kicad_sch" ), .content = "(kicad_sch)\n" } );
                           } );
    BOOST_REQUIRE( history.RunRegisteredSaversAndCommit( path, wxS( "Autosave" ), wxEmptyString ) );
    history.WaitForPendingSave();
    history.UnregisterSaver( &history );

    const std::vector<LOCAL_HISTORY_UNSAVED_FILE> files = history.UnsavedFiles( path );

    BOOST_REQUIRE_EQUAL( files.size(), 2 );
    BOOST_CHECK_EQUAL( files[0].relativePath, wxS( "a.kicad_pcb" ) );
    BOOST_CHECK_EQUAL( files[0].linesMore, 2 );
    BOOST_CHECK_EQUAL( files[0].linesLess, 1 );
    BOOST_CHECK( files[0].saved.IsValid() && files[0].taken.IsValid() );
    BOOST_CHECK_EQUAL( files[1].relativePath, wxS( "a.kicad_sch" ) );
    BOOST_CHECK( !files[1].saved.IsValid() );
}


BOOST_AUTO_TEST_SUITE_END()
