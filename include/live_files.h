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

#ifndef LIVE_FILES_H
#define LIVE_FILES_H

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <wx/string.h>

#include <live_editors.h>
#include <tracked_files.h>

class EDA_BASE_FRAME;
class LOCAL_HISTORY;
class PROJECT;


/// What LIVE_FILES needs of an editor and its document.  Paths are absolute.
class LIVE_DOCUMENT
{
public:
    virtual ~LIVE_DOCUMENT() = default;

    /// The files the document is made of, the main one first; empty while it has none.
    virtual std::vector<wxString> Files() const = 0;

    /// Those of Files() that hold unsaved edits.
    virtual std::vector<wxString> ModifiedFiles() const = 0;

    /// The files that loading could not take in as they are, each with the reason.
    virtual TRACKED_FILES::REFUSED Incomplete() const { return {}; }

    /// True while an operation is going on that a save or a reload would disturb.
    virtual bool Busy() const = 0;

    /// See LIVE_EDITOR::LoadBlocker().  Dialogs of the editor are asked by LIVE_FILES.
    virtual wxString LoadBlocker() const = 0;

    /// True while an API client has changes staged that it may still drop.
    virtual bool CommitOpen() const = 0;

    /// The version of the file format that Save() writes.
    virtual int FormatVersion() const = 0;

    /// The version that KiCad 10, the latest stable release, writes and can still open.
    virtual int StableFormatVersion() const = 0;

    /// The document became read-only or editable: show it in the window's title.
    virtual void ReadOnlyChanged() = 0;

    /// Count what loading has repaired as unmodified.
    virtual void ClearModified() = 0;

    /// What a save would write to each of Files().
    virtual std::map<wxString, std::string> Serialize() = 0;

    /**
     * Try to load the document from its files, all of them, without touching the open one.
     *
     * @param aProjectOnly tells that just the project file changed, so that there is something to
     *                     try only if that makes the document be loaded again.
     * @return what could not be loaded of it, or empty.
     * @throw IO_ERROR if nothing could.
     */
    virtual wxString CheckLoadable( bool aProjectOnly ) = 0;

    /// Load the document again, keeping the view and the selection where possible.
    virtual bool Reload() = 0;

    /// Save edits and project settings to their files without asking or telling anything.  Goes
    /// through all of Files(), and TRACKED_FILES skips the unedited ones.  The result is about
    /// Files() only, see LIVE_FILES::ProjectSaveError() for the project.
    virtual bool Save() = 0;

    /// Why Save() failed, where the document itself is the reason, or empty.
    virtual wxString SaveError() const { return wxEmptyString; }

    /// Bring the project settings the editor holds into the project file object, as a save does.
    virtual void SyncProject() {}

    /// Whether the custom design rules are this editor's to follow.
    virtual bool UsesRules() const { return false; }

    /// The custom design rules file was changed on its own.
    virtual void RulesChanged() {}

    /// The kind of document, for tags in the local history.
    virtual wxString HistoryType() const = 0;
};


/**
 * Keeps an open document and its files on disk the same, without merging.
 *
 * - The editor's edits are saved by themselves, see COMMON_SETTINGS::SYSTEM::file_autosave.
 * - A file changed by another program is loaded if there are no unsaved edits and nothing is
 *   going on in any editor of the project.  All files changed together are taken in together, once
 *   they have stopped changing and every one of them can be read.  It waits as long as something
 *   is open that would be lost, such as an edited fields table or the simulator.
 * - If both changed, nothing is written or loaded until the user has chosen a side in the
 *   infobar, which blocks neither editing nor the API.  The other side is put in the local
 *   history first, or in a copy beside the file if there is no local history.
 * - Before a file is written for the first time since it was loaded, what it held is kept too.
 * - A document with a file in an older format is read-only until it is converted, all its files
 *   together.  The user is asked when opening it and can still convert it later.  Editing is
 *   refused, and an edit that gets past the refusals is taken back by loading the files again.
 * - A file that could not be loaded as it is on disk is never written, until it is loaded well.
 *
 * Overwriting an unseen change is prevented one level below, by TRACKED_FILES.  The files are
 * polled: unlike a watcher that sees every kind of replacement on every kind of file system.
 */
class LIVE_FILES : public LIVE_EDITOR
{
public:
    /// The state of a document as told to API clients.
    enum class CONDITION
    {
        CLEAN,
        MODIFIED,       ///< Unsaved edits
        FILE_CHANGED,   ///< No unsaved edits, but a file on disk is newer and not loaded yet
        CONFLICT        ///< Unsaved edits, and a file on disk was changed or removed
    };

    /// @param aProjectClean is IsProjectClean() before the frame added its settings to the project.
    LIVE_FILES( EDA_BASE_FRAME& aFrame, std::unique_ptr<LIVE_DOCUMENT> aDocument, bool aProjectClean );
    ~LIVE_FILES() override;

    /// @return false if the project file object holds changes that are not in its file.
    static bool IsProjectClean( PROJECT& aProject );

    /// Change a project setting without the user having asked for it, so that it doesn't count as an edit.
    static void ApplyProjectDefault( PROJECT& aProject, const std::function<void()>& aChange );

    /// Brackets a load of the document, whatever way it ends.
    class LOADING
    {
    public:
        explicit LOADING( LIVE_FILES* aFiles );
        ~LOADING();

    private:
        LIVE_FILES*          m_files;
        TRACKED_FILES::READS m_reads;
    };

    bool IsLoading() const { return m_loading > 0; }

    /// Load the document again without asking, keeping the view.
    bool ReloadDocument() { return m_document->Reload(); }

    /// Keep unsaved edits, for a client's request to load the files again.
    /// @return false if that failed or the files can't be loaded, so that the document has to stay.
    bool BeforeRevert( wxString& aError );

    /**
     * To be asked before a load gives up what is open: reads the files to their end, and the load gets just that.
     *
     * @param aReads has to exist until the load has ended.
     * @return false if the document can't be loaded, so that the open one has to stay.
     */
    bool PrepareReload( TRACKED_FILES::READS& aReads, wxString& aError );

    /// The load has succeeded: the document is what the files hold now.  Read-only if one of them
    /// is in an older format.
    void DocumentLoaded();

    /// The user opened the document: once its window is shown, ask whether to convert it if it is in
    /// an older format, unless that was answered for another document of the project already.
    void AskToConvert() { m_ask = true; }

    void DocumentModified();

    void DocumentSaved();

    /// The design rules file was written by this process.
    void RulesChanged() { m_document->RulesChanged(); }

    bool IsReadOnly() const { return m_readOnly; }

    /// Tell the user why an edit or a save didn't happen, and offer to convert.
    void RefuseEdit();

    /// Make a read-only document editable by converting its files.  Tells the user the outcome.
    /// @return false if that failed; the files are as they were then.
    bool Convert( wxString* aError = nullptr );

    /**
     * To be asked before a save the user started.  Shows the reason and returns false if the main
     * file, the first of @p aFiles, is read-only, another program changed one of them, or what
     * they hold could not be kept.
     */
    bool MaySave( const std::vector<wxString>& aFiles );

    /**
     * Save unsaved edits now, without asking.
     *
     * @return false if that failed for the document or for edited project settings, see SaveError().
     */
    bool SaveNow();

    /// Why the last SaveNow() failed, and whether the document itself was saved.
    const wxString& SaveError() const { return m_saveError; }

    /**
     * For a document without a window; with one, the user was asked.
     *
     * @return the reason not to save a project: it was open in another KiCad when it was opened, or
     *         an earlier session left changes to a file with this extension that nobody has decided
     *         on.  Otherwise an empty string.
     */
    static wxString RefuseWindowlessSave( const PROJECT& aProject, LOCAL_HISTORY* aHistory,
                                          const wxString& aExtension );

    /// @return why edited settings of the project are not in its file after a save, or an empty string.
    static wxString ProjectSaveError( PROJECT& aProject );

    /// Save pending edits before the editor closes, if they would be saved by themselves later.
    void SaveBeforeClose();

    // LIVE_EDITOR
    wxString ProjectFile() const override;
    void     Tick() override;
    bool     Idle() const override { return m_loading == 0 && !busy(); }
    wxString LoadBlocker() const override;
    bool     Unsaved() const override { return !m_readOnly && edited(); }
    bool     PreserveEdits() override;
    void     CheckProjectLoadable() override { checkComplete( true ); }
    void     SyncProject() override { m_document->SyncProject(); }
    void     BeginLoading() override;
    void     EndLoading() override { m_loading--; }
    void     ProjectLoaded() override;

    static CONDITION Condition( const std::vector<wxString>& aFiles, bool aModified );

    /**
     * Whether any of these tracked files is, as last read or written, in an older format than
     * version @p aVersion.  Only files named .kicad_sch and .kicad_pcb count: those of the legacy
     * formats are never written, since a save makes new ones.
     */
    static bool OlderFormat( const std::vector<wxString>& aFiles, int aVersion );

    /**
     * Write the files of a document in the current format, all of them or none.  They are put in
     * the local history first, or in copies beside them.
     *
     * @param aHistory may be null.
     * @param aFiles are the document's files, no longer read-only in TRACKED_FILES.
     * @param aSave saves the document.
     * @param aError is why it failed.
     * @return where the originals are, or an empty string if it failed.
     */
    static wxString ConvertFiles( PROJECT& aProject, LOCAL_HISTORY* aHistory, const std::vector<wxString>& aFiles,
                                  const std::function<bool()>& aSave, wxString& aError );

    /**
     * Start tracking the files a document was just loaded from, with the bytes that were read then
     * if a TRACKED_FILES::READS has recorded them.
     *
     * @param aSerialized is for each file what a save of the document would write now.
     * @param aIncomplete are those of them that could not be loaded.
     */
    static void TrackLoaded( const std::map<wxString, std::string>& aSerialized,
                             const TRACKED_FILES::REFUSED&          aIncomplete = {} );

private:
    using CLOCK = std::chrono::steady_clock;
    using CONTENTS = TRACKED_FILES::CONTENTS;

    enum class CHOICE
    {
        NONE,
        KEEP_MINE,
        LOAD_FILES,
        CONVERT
    };

    enum class KEEP
    {
        IF_WANTED,      ///< In the local history or, if that fails, a new copy.  Nowhere if it is off
        BACKUP,         ///< In the local history, else in a -bak file, which replaces an earlier one
        FOR_GOOD        ///< Marked in the local history so that it isn't pruned, else in a new copy
    };

    /// Why the project file isn't loaded, see TRACKED_FILES::Refusal(), or empty.
    wxString projectDamage() const;
    bool     mayKeepMine( const std::vector<wxString>& aChanged ) const;

    std::vector<wxString> documentFiles() const;
    std::vector<wxString> projectFiles() const;
    std::vector<wxString> changedFiles();
    void                  trackNewFiles();
    void                  syncEditors();    ///< LIVE_DOCUMENT::SyncProject() of every open editor
    void                  ensureProjectBaseline();

    void handleChange( const std::vector<wxString>& aChanged );
    bool readable( const std::vector<wxString>& aChanged, bool aDocumentChanged, bool aProjectChanged, bool aTell );
    void checkComplete( bool aProjectOnly );
    void loadFiles( const std::vector<wxString>& aChanged, const wxString& aWhereEditsAre );
    void keepMine( const std::vector<wxString>& aChanged );
    void autosave();
    void askToConvert();
    void keepReadOnly();
    void showReadOnly();
    void showIncomplete();

    void     setReadOnly( bool aReadOnly );
    bool     mayAutosave() const;
    wxString writeProtected() const;
    bool     busy() const;
    bool     projectIdle() const;
    bool     othersUnsaved() const;
    bool     edited() const;
    bool     projectWritable() const;
    bool     projectEdited();
    void     writeOwedProject();
    bool     gitIsWriting();

    /// @return what a save would write to the project file, or empty if that is not edited.
    std::string editedProject();
    bool     keepOriginals();
    wxString preserve( const CONTENTS& aContents, const wxString& aTitle, KEEP aKeep );
    void     recordSaved( const std::vector<wxString>& aFiles, const wxString& aTitle );

    /// @return where the contents are, or an empty string and a reason in @p aError.
    static wxString preserveIn( PROJECT& aProject, LOCAL_HISTORY* aHistory, const CONTENTS& aContents,
                                const wxString& aTitle, KEEP aKeep, wxString& aError );

    enum BUTTONS
    {
        NO_BUTTONS = 0,
        KEEP_BUTTON = 1,
        LOAD_BUTTON = 2,
        CONVERT_BUTTON = 4
    };

    void showState( const wxString& aMessage, int aButtons );
    void showNote( const wxString& aMessage, int aIcon );
    void dismiss();

    EDA_BASE_FRAME&                m_frame;
    std::unique_ptr<LIVE_DOCUMENT> m_document;
    std::set<wxString>             m_tracked;            ///< Document files tracked for this editor
    TRACKED_FILES::REFUSED         m_incomplete;         ///< Not loaded as they are on disk
    std::set<wxString>             m_kept;               ///< Files whose content at the load is kept

    int               m_loading = 0;
    bool              m_projectClean;                    ///< When the load started

    bool              m_edited = false;                  ///< Edited since the last load or save
    bool              m_owed = false;                    ///< To be saved whatever the document says: a save failed, or settings are left after a load
    bool              m_projectOwed = false;             ///< The project file is not ours, but is to be
    bool              m_modifiedByLoad = false;          ///< Loading repaired something
    bool              m_readOnly = false;                ///< In an older format and not converted
    bool              m_ask = false;                     ///< Whether to convert is to be asked
    bool              m_waitNoted = false;               ///< Told that an API commit holds up saving
    bool              m_historyNoted = false;            ///< Told that the local history fails
    CLOCK::time_point m_firstEdit;
    CLOCK::time_point m_lastEdit;
    CLOCK::duration   m_saveTime{};                      ///< How long the last save took
    wxString          m_saveError;
    CLOCK::time_point m_nextSaveAttempt;

    std::string       m_changeStamp;                     ///< Names, sizes and times of the changed files
    CLOCK::time_point m_changeSeen;
    CLOCK::time_point m_nextCheck;
    std::string       m_readableStamp;                   ///< The m_changeStamp found to be loadable
    CONTENTS          m_checked;                         ///< What the files held then, for the load
    wxString          m_loadError;                       ///< Why loading that failed even so
    CLOCK::time_point m_nextLoadAttempt;
    CHOICE            m_choice = CHOICE::NONE;
    wxString          m_shownState;

    std::optional<CLOCK::time_point> m_gitLockSeen;
};

#endif // LIVE_FILES_H
