/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Jon Evans <jon@craftyjon.com>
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

#ifndef KICAD_API_SERVER_H
#define KICAD_API_SERVER_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <wx/event.h>
#include <wx/filename.h>
#include <wx/timer.h>

#include <kicommon.h>
#include <api/common/types/base_types.pb.h>

namespace kiapi::common
{
class ApiRequest;
}

class API_HANDLER;
class IDE_SERVER;
class KINNG_REQUEST_SERVER;
class wxEvtHandler;
class wxModalDialogHook;

/// Event carrying an incoming API request from the listener thread to the main thread.
class KICOMMON_API KICAD_API_REQUEST_EVENT : public wxCommandEvent
{
public:
    KICAD_API_REQUEST_EVENT( wxEventType aEventType = wxEVT_NULL ) :
            wxCommandEvent( aEventType )
    {}

    wxEvent* Clone() const override { return new KICAD_API_REQUEST_EVENT( *this ); }

    wxEventCategory GetEventCategory() const override { return wxEVT_CATEGORY_THREAD; }
};

wxDECLARE_EVENT( API_REQUEST_EVENT, KICAD_API_REQUEST_EVENT );

class KICOMMON_API KICAD_API_SERVER : public wxEvtHandler
{
public:
    KICAD_API_SERVER( bool aAutoStart = true );

    ~KICAD_API_SERVER();

    void Start();

    void Stop();

    bool Running() const;

    /**
     * Adds a new request handler to the server.  Each handler maintains its own list of API
     * messages that it knows how to handle, and the server will pass every incoming message to all
     * handlers in succession until one of them handles it.
     *
     * The caller is responsible for the lifetime of the handler and must call DeregisterHandler
     * before the pointer is freed.
     *
     * @param aHandler is a pointer (non-owned) to API_HANDLER
     */
    void RegisterHandler( API_HANDLER* aHandler );

    void DeregisterHandler( API_HANDLER* aHandler );

    void SetReadyToReply( bool aReady = true )
    {
        m_readyToReply.store( aReady, std::memory_order_release );
    }

    /**
     * Handle queued requests now, for long main-thread operations (API tasks) that would
     * otherwise leave them in the wx pending queue until they finish.  Main thread only.
     */
    void ServeQueuedRequests();

    /// The server listens there or, if another process does, not at all
    void SetSocketPath( const wxString& aSocketPath )
    {
        m_socketPathOverride = aSocketPath;
    }

    std::string SocketPath() const;

    /// @return title and text of the modal dialog that KiCad has open, as a clause; empty if there is none.  From any thread.
    static std::string OpenDialog();

    /// Identifies the connection of the request being handled.  A client that connects anew has another.
    std::uint32_t CurrentConnection() const;

    /// How many clients are connected now
    int ConnectionCount() const;

    /// @return true if a document of the registered handlers has, or may have, unsaved changes
    bool MayHaveUnsavedChanges() const;

    const std::string& Token() const { return m_token; }

    /**
     * The server that coding agents connect to.  It has its own setting and runs whether or not
     * this server does.  Null in a headless API server.
     */
    std::shared_ptr<IDE_SERVER> IdeServer() const { return m_ideServer; }

    /**
     * Return the default API socket path (without the ipc:// scheme).
     */
    static wxFileName StandardSocketPath();

    /**
     * Return the default API socket URL (including the ipc:// scheme).
     */
    static std::string StandardSocketUrl();

    /**
     * Calls onNetSettingsChanged() on every registered handler, so that editors can update
     * state derived from project net settings after they are changed via the API.
     * Must be called from the main thread.
     */
    void NotifyNetSettingsChanged();

    /**
     * Notifies the host application that a document was saved to a new path.
     * Must be called from the main thread.
     */
    void NotifyDocumentRenamed( kiapi::common::types::DocumentType aType, const wxString& aOldPath,
                                const wxString& aNewPath );

    /**
     * Installs a callback to be invoked by NotifyDocumentRenamed.
     */
    void SetRenameListener( std::function<void( kiapi::common::types::DocumentType,
                                                const wxString&, const wxString& )> aListener )
    {
        m_renameListener = std::move( aListener );
    }

private:

    /**
     * Callback that executes on the server thread and generates an event that will be handled by
     * the wxWidgets event loop to process an incoming request.  Temporarily takes ownership of the
     * request pointer so that it can be passed through the event system.
     *
     * @param aRequest is a pointer to a string containing bytes that came in over the wire
     */
    void onApiRequest( std::string* aRequest );

    /**
     * Event handler that receives the event on the main thread sent by onApiRequest
     * @param aEvent will contain a pointer to an incoming API request string in the client data
     */
    void handleApiEvent( wxCommandEvent& aEvent );

    void handleApiRequestString( std::string& aRequestString );

    /// @return true if an edit is to wait a little, as the person is at work with the mouse: the next click would meet a
    ///         program that does not answer.  Until half a second after it came at most, or after the first of those that
    ///         kept it waiting did, and then not again for a while.
    bool waitsForHand( const kiapi::common::ApiRequest& aRequest );

    void log( const std::string& aOutput );

    /// Tell the handlers about closed connections, again later if one of them cannot deal with it now
    void reportClosedConnections();

    std::vector<std::uint32_t> m_closedConnections; ///< Not dealt with by all handlers yet

    std::unique_ptr<wxTimer> m_closedConnectionsTimer;

    std::string*                          m_waitingRequest = nullptr;   ///< See waitsForHand(); null if none waits
    std::unique_ptr<wxTimer>              m_waitingTimer;
    std::chrono::steady_clock::time_point m_waitUntil;                  ///< At the latest; when it ended if none waits

    std::unique_ptr<wxModalDialogHook> m_dialogWatch;

    std::unique_ptr<KINNG_REQUEST_SERVER> m_server;

    std::shared_ptr<IDE_SERVER> m_ideServer;

    std::set<API_HANDLER*> m_handlers;

    std::string m_token;

    std::atomic<bool> m_readyToReply;

    std::function<void( kiapi::common::types::DocumentType, const wxString&, const wxString& )> m_renameListener;

    wxString m_socketPathOverride;

    static wxString s_logFileName;

    wxFileName m_logFilePath;
};

#endif //KICAD_API_SERVER_H
