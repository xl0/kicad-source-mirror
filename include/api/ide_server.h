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

#ifndef KICAD_IDE_SERVER_H
#define KICAD_IDE_SERVER_H

#include <chrono>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <wx/event.h>
#include <wx/string.h>

#include <json_common.h>
#include <kicommon.h>
#include <rc_run_state.h>

class KINNG_WEBSOCKET_SERVER;


/// How much IDE_SOURCE::IdeDescribe tells
enum class IDE_DETAIL
{
    BRIEF,  ///< One line
    NORMAL, ///< What is sent on every selection change
    FULL    ///< Adds item ids and lifts most limits
};


/// What is selected and highlighted in one editor, in words
struct IDE_DESCRIPTION
{
    wxString text;          ///< Empty when nothing is selected or highlighted
    int      itemCount = 0; ///< Selected items or, without any, highlighted nets
};


/// The violations an editor holds for one document
struct IDE_DIAGNOSTICS
{
    struct ENTRY
    {
        wxString message;
        wxString severity; ///< "Error", "Warning" or "Info"
        wxString code;     ///< The settings key of the check
    };

    wxString           filePath;
    wxString           source; ///< "DRC" or "ERC"
    RC_RUN_STATE       state;
    std::vector<ENTRY> entries; ///< The most severe first
    size_t             omitted; ///< How many more there are
};


/**
 * An open editor, as the IDE server sees it. Called on the main thread only.
 */
class KICOMMON_API IDE_SOURCE
{
public:
    virtual ~IDE_SOURCE() = default;

    /// The file that holds what is shown: the board, or the current sheet
    virtual wxString IdeDocumentPath() = 0;

    virtual IDE_DESCRIPTION IdeDescribe( IDE_DETAIL aDetail ) = 0;

    /**
     * Violations found by the last check. Must not run one.
     *
     * @param aWanted tells by its path whether a file is asked for. The others are left out.
     * @param aLimit is the most entries for one file, as it takes time to describe one.
     */
    virtual std::vector<IDE_DIAGNOSTICS> IdeDiagnostics( const std::function<bool( const wxString& )>& aWanted,
                                                         size_t aLimit ) = 0;

    /// True when the document is being loaded or checked, so that nothing may be read from it
    virtual bool IdeIsBusy() = 0;

    /// True when the user is in this editor's window
    virtual bool IdeIsActive() = 0;

    /// Call IDE_SERVER::Refresh soon
    virtual void IdeRefresh() = 0;
};


/**
 * Serves the IDE protocol of coding agents (Claude Code's "/ide"): an MCP server over WebSocket on the loopback
 * interface, announced by a lockfile in ~/.claude/ide. It tells connected agents what is selected in the editors
 * and answers requests for DRC and ERC results.
 *
 * There is one per process, owned by KICAD_API_SERVER. It follows the settings and the open projects by itself:
 * it runs while the user has it enabled and announces itself while a project is open. Except for the network,
 * all of it runs on the main thread.
 *
 * The setting is api.enable_ide_server; the environment variable KICAD_IDE_SERVER (1 or 0) overrides it.
 */
class KICOMMON_API IDE_SERVER : public wxEvtHandler
{
public:
    IDE_SERVER();
    ~IDE_SERVER();

    bool Running() const { return m_server != nullptr; }

    int Port() const;

    /// True when an agent is connected, i.e. when it makes sense to describe selections
    bool HasClients() const { return !m_clients.empty(); }

    void RegisterSource( IDE_SOURCE* aSource );
    void DeregisterSource( IDE_SOURCE* aSource );

    /// The selection of aSource has changed: note in which editor the user works, and tell the agents. To be
    /// called without agents too, or the first one would not learn what the user did before it came.
    void SelectionChanged( IDE_SOURCE* aSource );

    /// Tell the agents about the current selection of aSource, which is no news of what the user does
    void Refresh( IDE_SOURCE* aSource );

    /**
     * Write a file for agents to read. It is private to the user and lives in a directory of this process that
     * holds the last few and is removed on exit. If KiCad does not live to do that, IDE_FILES::RemoveStale() does,
     * which has to know what aName may end with.
     *
     * @return its path, empty if it could not be written.
     */
    wxString WriteAgentFile( const wxString& aName, const std::string& aContent );

    /// Put a reference to a file in the prompt of every connected agent
    void MentionFile( const wxString& aPath );

private:
    struct SOURCE_STATE
    {
        IDE_SOURCE*     source;
        wxString        documentPath; ///< As of the last change, like the next two; all empty without agents
        IDE_DESCRIPTION normal;
        wxString        brief;
        bool            echo = false; ///< Selected by cross-probing: not what the user did, so not told
    };

    using CLIENT_ID = std::uint64_t;

    std::list<SOURCE_STATE>::iterator findSource( IDE_SOURCE* aSource );

    /// Describe the selection anew, if there is anybody to read it
    void describe( SOURCE_STATE& aState );

    void onIdle( wxIdleEvent& aEvent );

    void start( int aPort );
    void stop();

    void updateLockFile( const std::vector<wxString>& aFolders );

    void onMessage( CLIENT_ID aClient, const std::string& aMessage );

    nlohmann::json callTool( const nlohmann::json& aParams );
    nlohmann::json diagnostics( const wxString& aPath );

    /// @return the selection_changed notification for the current state
    std::string selectionNotification() const;

    void broadcast( const std::string& aMessage );

    std::unique_ptr<KINNG_WEBSOCKET_SERVER> m_server;
    std::string                             m_token;

    std::set<CLIENT_ID> m_clients; ///< Those that completed the handshake

    std::list<SOURCE_STATE>               m_sources; ///< The editor the user works in comes first
    IDE_SOURCE*                           m_lastSource = nullptr; ///< Where the last change was, cross-probing aside
    std::chrono::steady_clock::time_point m_lastChange;
    std::string                           m_lastNotification;

    bool                  m_startFailed = false; ///< Not tried again until the setting changes
    wxString              m_lockFile;            ///< Empty while there is none
    std::vector<wxString> m_lockFolders;         ///< The open projects the lockfile was written for

    wxString             m_filesDir; ///< Empty until needed. Its name begins like that of every instance's.
    std::deque<wxString> m_files;
    int                  m_fileNumber = 0;
};

#endif // KICAD_IDE_SERVER_H
