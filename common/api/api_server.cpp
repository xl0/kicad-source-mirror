/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Jon Evans <jon@craftyjon.com>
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

#include <algorithm>
#include <functional>
#include <mutex>

#include <fmt/format.h>
#include <wx/app.h>
#include <wx/datetime.h>
#include <wx/event.h>
#include <wx/evtloop.h>
#include <wx/modalhook.h>
#include <wx/msgdlg.h>
#include <wx/stdpaths.h>

#include <advanced_config.h>
#include <api/api_capabilities.h>
#include <api/api_change_scope.h>
#include <api/api_handler.h>
#include <api/api_task_scheduler.h>
#include <api/api_utils.h> // traceApi
#include <api/api_server.h>
#include <api/ide_server.h>
#include <kiid.h>
#include <kinng.h>
#include <paths.h>
#include <pgm_base.h>
#include <settings/common_settings.h>
#include <string_utils.h>

#include <api/common/envelope.pb.h>

#ifdef __UNIX__
#include <cerrno>
#include <cstring>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using kiapi::common::ApiRequest, kiapi::common::ApiResponse, kiapi::common::ApiStatusCode;


static void setResponseHeader( ApiResponse& aResponse, const std::string& aToken,
                               const kiapi::common::API_CAPABILITY_SET& aActiveCapabilities )
{
    kiapi::common::ApiResponseHeader* header = aResponse.mutable_header();
    header->set_kicad_token( aToken );

    for( kiapi::common::capabilities::ApiCapability capability : aActiveCapabilities )
        header->add_active_capabilities( capability );
}


wxString KICAD_API_SERVER::s_logFileName = "api.log";


wxDEFINE_EVENT( API_REQUEST_EVENT, KICAD_API_REQUEST_EVENT );


/// The modal dialogs that are open, the last one on top.  The listener thread reads them while the main thread is in one
static std::mutex                                      s_dialogsMutex;
static std::vector<std::pair<wxDialog*, std::string>> s_dialogs;


class DIALOG_WATCH : public wxModalDialogHook
{
public:
    DIALOG_WATCH() { Register(); }

protected:
    int Enter( wxDialog* aDialog ) override
    {
        wxString text = wxString::Format( wxS( "the dialog '%s' is open in KiCad and waits for the person" ), aDialog->GetTitle() );

        if( const auto* message = dynamic_cast<const wxMessageDialogBase*>( aDialog ) )
            text += wxS( ". It says: " ) + message->GetMessage() + wxS( "\n" ) + message->GetExtendedMessage();

        std::lock_guard<std::mutex> lock( s_dialogsMutex );
        s_dialogs.emplace_back( aDialog, text.Trim().utf8_string() );
        return wxID_NONE;
    }

    void Exit( wxDialog* aDialog ) override
    {
        std::lock_guard<std::mutex> lock( s_dialogsMutex );
        std::erase_if( s_dialogs,
                       [&]( const auto& aOpen )
                       {
                           return aOpen.first == aDialog;
                       } );
    }
};


std::string KICAD_API_SERVER::OpenDialog()
{
    std::lock_guard<std::mutex> lock( s_dialogsMutex );
    return s_dialogs.empty() ? std::string() : s_dialogs.back().second;
}


KICAD_API_SERVER::KICAD_API_SERVER( bool aAutoStart ) :
        wxEvtHandler(),
        m_token( KIID().AsStdString() ),
        m_readyToReply( false )
{
    if( !aAutoStart )
        return;

    m_ideServer = std::make_shared<IDE_SERVER>();
    m_dialogWatch = std::make_unique<DIALOG_WATCH>();

    if( !Pgm().GetCommonSettings()->m_Api.enable_server )
    {
        wxLogTrace( traceApi, "Server: disabled by user preferences." );
        return;
    }

    Start();
}


KICAD_API_SERVER::~KICAD_API_SERVER()
{
    Stop();
}


wxFileName KICAD_API_SERVER::StandardSocketPath()
{
    wxFileName socket;

#ifdef __WXMAC__
    socket.AssignDir( wxS( "/tmp" ) );
#else
    socket.AssignDir( wxStandardPaths::Get().GetTempDir() );
#endif

    socket.AppendDir( wxS( "kicad" ) );
    socket.SetFullName( wxS( "api.sock" ) );

    return socket;
}


std::string KICAD_API_SERVER::StandardSocketUrl()
{
    return fmt::format( "ipc://{}", StandardSocketPath().GetFullPath().ToUTF8().data() );
}


void KICAD_API_SERVER::Start()
{
    if( Running() )
        return;

    wxFileName socket;

    if( m_socketPathOverride.IsEmpty() )
    {
        socket = StandardSocketPath();
    }
    else
    {
        socket.Assign( m_socketPathOverride );

        if( !socket.IsAbsolute() )
            socket.MakeAbsolute();
    }

    if( !PATHS::EnsurePathExists( socket.GetPath() ) )
    {
        wxLogTrace( traceApi, wxString::Format( "Server: socket path %s could not be created",
                                                socket.GetPath() ) );
        return;
    }

#ifndef __WINDOWS__
    // We use non-abstract sockets because macOS and some other non-Linux platforms don't support
    // abstract sockets, which means there might be an old socket to unlink.  In order to try to
    // recover this, we lock a file (which will be unlocked on process exit) and if we get the lock,
    // we know the old socket is orphaned and can be removed.
    wxFileName lockFilePath( socket.GetPath(), wxS( "api.lock" ) );

    int lockFile = open( lockFilePath.GetFullPath().c_str(), O_RDONLY | O_CREAT, 0600 );

    if( lockFile >= 0 && flock( lockFile, LOCK_EX | LOCK_NB ) == 0 )
    {
        if( socket.Exists() && m_socketPathOverride.IsEmpty() )
        {
            wxLogTrace( traceApi, wxString::Format( "Server: cleaning up stale socket path %s",
                                                    socket.GetFullPath() ) );
            wxRemoveFile( socket.GetFullPath() );
        }
    }
#endif

#ifndef __WINDOWS__
    // Whoever gave the path waits there and nowhere else.  The lock above says nothing of it, as any KiCad holds that.
    if( !m_socketPathOverride.IsEmpty() && socket.Exists() )
    {
        const std::string path = socket.GetFullPath().utf8_string();
        sockaddr_un       address = {};
        const int         probe = ::socket( AF_UNIX, SOCK_STREAM, 0 );

        address.sun_family = AF_UNIX;
        strncpy( address.sun_path, path.c_str(), sizeof( address.sun_path ) - 1 );

        const bool orphaned = probe >= 0 && connect( probe, reinterpret_cast<sockaddr*>( &address ), sizeof( address ) ) != 0
                              && errno == ECONNREFUSED;

        if( probe >= 0 )
            close( probe );

        if( !orphaned )
        {
            wxLogTrace( traceApi, wxString::Format( "Server: socket path %s is in use", socket.GetFullPath() ) );
            return;
        }

        wxRemoveFile( socket.GetFullPath() );
    }
#endif

    if( socket.Exists() )
    {
        socket.SetFullName( wxString::Format( wxS( "api-%lu.sock" ), ::wxGetProcessId() ) );

        if( socket.Exists() )
        {
            wxLogTrace( traceApi, wxString::Format( "Server: PID socket path %s already exists!",
                                                    socket.GetFullPath() ) );
            return;
        }
    }

    m_server = std::make_unique<KINNG_REQUEST_SERVER>(
            fmt::format( "ipc://{}", socket.GetFullPath().ToStdString() ) );
    m_server->SetCallback( [&]( std::string* aRequest ) { onApiRequest( aRequest ); } );
    m_server->SetConnectionClosedCallback(
            [this]( std::uint32_t aConnection )
            {
                // To the main thread, behind the last request that came over the connection
                CallAfter(
                        [this, aConnection]()
                        {
                            m_closedConnections.push_back( aConnection );
                            reportClosedConnections();
                        } );
            } );

    if( !m_server->Start() )
    {
        wxLogTrace( traceApi, "Server: failed to start KINNG listener thread" );
        m_server.reset( nullptr );
        return;
    }

    m_logFilePath.AssignDir( PATHS::GetLogsPath() );
    m_logFilePath.SetName( s_logFileName );

    if( ADVANCED_CFG::GetCfg().m_EnableAPILogging )
    {
        PATHS::EnsurePathExists( PATHS::GetLogsPath() );
        log( fmt::format( "--- KiCad API server started at {} ---\n", SocketPath() ) );
    }

    wxLogTrace( traceApi, wxString::Format( "Server: listening at %s", SocketPath() ) );
    Bind( API_REQUEST_EVENT, &KICAD_API_SERVER::handleApiEvent, this );
}


void KICAD_API_SERVER::Stop()
{
    if( !Running() )
        return;

    wxLogTrace( traceApi, "Stopping server" );
    Unbind( API_REQUEST_EVENT, &KICAD_API_SERVER::handleApiEvent, this );

    // What waits belongs to the server
    if( m_waitingTimer )
        m_waitingTimer->Stop();

    m_waitingRequest = nullptr;

    m_server->Stop();
    m_server.reset( nullptr );
}


bool KICAD_API_SERVER::Running() const
{
    return m_server && m_server->Running();
}


void KICAD_API_SERVER::RegisterHandler( API_HANDLER* aHandler )
{
    wxCHECK( aHandler, /* void */ );

    aHandler->setApiServer( this );
    m_handlers.insert( aHandler );
}


void KICAD_API_SERVER::DeregisterHandler( API_HANDLER* aHandler )
{
    if( aHandler )
        aHandler->setApiServer( nullptr );

    m_handlers.erase( aHandler );
}


void KICAD_API_SERVER::NotifyNetSettingsChanged()
{
    for( API_HANDLER* handler : m_handlers )
        handler->onNetSettingsChanged();
}


void KICAD_API_SERVER::NotifyDocumentRenamed( kiapi::common::types::DocumentType aType,
                                              const wxString& aOldPath, const wxString& aNewPath )
{
    if( m_renameListener )
        m_renameListener( aType, aOldPath, aNewPath );
}


std::string KICAD_API_SERVER::SocketPath() const
{
    return m_server ? m_server->SocketPath() : "";
}


void KICAD_API_SERVER::ServeQueuedRequests()
{
    wxEventLoopBase* loop = wxEventLoopBase::GetActive();

    // Inside a yield wx may put events off instead of handling them, and the queue would never empty
    if( loop && loop->IsYielding() )
        return;

    for( ;; )
    {
        {
            wxCriticalSectionLocker lock( m_pendingEventsLock );

            if( !m_pendingEvents || m_pendingEvents->IsEmpty() )
                return;
        }

        ProcessPendingEvents(); // handles one event
    }
}


std::uint32_t KICAD_API_SERVER::CurrentConnection() const
{
    return m_server ? m_server->CurrentConnection() : 0;
}


int KICAD_API_SERVER::ConnectionCount() const
{
    return m_server ? m_server->ConnectionCount() : 0;
}


bool KICAD_API_SERVER::MayHaveUnsavedChanges() const
{
    return std::any_of( m_handlers.begin(), m_handlers.end(),
                        []( API_HANDLER* aHandler )
                        {
                            return aHandler->mayHaveUnsavedChanges();
                        } );
}


void KICAD_API_SERVER::reportClosedConnections()
{
    if( m_closedConnections.empty() )
        return;

    if( !API_TASK_SCHEDULER::Instance().AnyTaskRunning() )
    {
        std::erase_if( m_closedConnections,
                       [this]( std::uint32_t aConnection )
                       {
                           bool done = true;

                           for( API_HANDLER* handler : m_handlers )
                               done &= handler->onConnectionClosed( aConnection );

                           return done;
                       } );
    }

    if( m_closedConnections.empty() )
        return;

    if( !m_closedConnectionsTimer )
    {
        m_closedConnectionsTimer = std::make_unique<wxTimer>( this );
        Bind( wxEVT_TIMER,
              [this]( wxTimerEvent& )
              {
                  reportClosedConnections();
              },
              m_closedConnectionsTimer->GetId() );
    }

    m_closedConnectionsTimer->StartOnce( 500 );
}


void KICAD_API_SERVER::onApiRequest( std::string* aRequest )
{
    if( !m_readyToReply.load( std::memory_order_acquire ) )
    {
        ApiResponse notHandled;
        notHandled.mutable_status()->set_status( ApiStatusCode::AS_NOT_READY );
        const std::string dialog = OpenDialog();
        notHandled.mutable_status()->set_error_message( "KiCad is not ready to reply" + ( dialog.empty() ? "" : ": " + dialog ) );
        m_server->Reply( notHandled.SerializeAsString() );
        log( "Got incoming request but was not yet ready to reply." );
        return;
    }

    KICAD_API_REQUEST_EVENT* evt = new KICAD_API_REQUEST_EVENT( API_REQUEST_EVENT );

    // We don't actually need write access to this string, but client data is non-const
    evt->SetClientData( static_cast<void*>( aRequest ) );

    // Takes ownership and frees the wxCommandEvent
    QueueEvent( evt );
}


void KICAD_API_SERVER::handleApiEvent( wxCommandEvent& aEvent )
{
    // Before the next client meets what a closed one left behind.  Without a window no timer runs either.
    reportClosedConnections();

    std::string& requestString = *static_cast<std::string*>( aEvent.GetClientData() );
    handleApiRequestString( requestString );
}


bool KICAD_API_SERVER::waitsForHand( const ApiRequest& aRequest )
{
    using namespace std::chrono_literals;

    const auto  now = std::chrono::steady_clock::now();
    auto        until = m_waitUntil;
    std::string type;

    if( !m_waitingRequest && now - m_waitUntil > 3s )
    {
        // Clients without a pause between them would leave the hand no turn
        const auto since = m_server->RequestsSince();
        until = ( now - since < 3s ? since : now ) + 500ms;
    }

    if( now < until && google::protobuf::Any::ParseAnyTypeUrl( aRequest.message().type_url(), &type )
        && std::ranges::any_of( m_handlers,
                                [&]( const API_HANDLER* aHandler )
                                {
                                    return aHandler->CanHandle( type ) && aHandler->MayTakeTime( type );
                                } )
        && std::ranges::any_of( m_handlers, &API_HANDLER::IsHandAtWork ) )
    {
        m_waitUntil = until;
        return true;
    }

    if( m_waitingRequest )
    {
        m_waitingRequest = nullptr;
        m_waitUntil = now;
    }

    return false;
}


void KICAD_API_SERVER::handleApiRequestString( std::string& aRequestString )
{
    ApiRequest request;

    if( !request.ParseFromString( aRequestString ) )
    {
        ApiResponse error;
        setResponseHeader( error, m_token, {} );
        error.mutable_status()->set_status( ApiStatusCode::AS_BAD_REQUEST );
        error.mutable_status()->set_error_message( "request could not be parsed" );
        m_server->Reply( error.SerializeAsString() );

        if( ADVANCED_CFG::GetCfg().m_EnableAPILogging )
            log( "Response (ERROR): " + error.Utf8DebugString() );

        return;
    }

    if( waitsForHand( request ) )
    {
        if( !m_waitingTimer )
        {
            m_waitingTimer = std::make_unique<wxTimer>( this );
            Bind( wxEVT_TIMER,
                  [this]( wxTimerEvent& )
                  {
                      handleApiRequestString( *m_waitingRequest );
                  },
                  m_waitingTimer->GetId() );
        }

        // It is ours until it is answered, and no other comes before
        m_waitingRequest = &aRequestString;
        m_waitingTimer->StartOnce( 50 );
        return;
    }

    if( ADVANCED_CFG::GetCfg().m_EnableAPILogging )
        log( "Request: " + request.Utf8DebugString() );

    const kiapi::common::API_CAPABILITY_SET activeCapabilities =
            kiapi::common::ResolveApiCapabilities( request.header() );

    if( !request.header().kicad_token().empty() &&
        request.header().kicad_token().compare( m_token ) != 0 )
    {
        ApiResponse error;
        setResponseHeader( error, m_token, activeCapabilities );
        error.mutable_status()->set_status( ApiStatusCode::AS_TOKEN_MISMATCH );
        error.mutable_status()->set_error_message(
                "the provided kicad_token did not match this KiCad instance's token" );
        m_server->Reply( error.SerializeAsString() );

        if( ADVANCED_CFG::GetCfg().m_EnableAPILogging )
            log( "Response (ERROR): " + error.Utf8DebugString() );

        return;
    }

    // Only allow-listed API requests can be handled while a task is running; anything else
    // is assumed to possible mess with state that the task might be depending on not changing.
    if( request.has_message() && API_TASK_SCHEDULER::Instance().AnyTaskRunning() )
    {
        std::string requestType;

        if( google::protobuf::Any::ParseAnyTypeUrl( request.message().type_url(), &requestType ) )
        {
            bool typeHandled = false;
            bool allowedDuringTask = false;

            for( API_HANDLER* handler : m_handlers )
            {
                if( handler->CanHandle( requestType ) )
                {
                    typeHandled = true;
                    allowedDuringTask = handler->AllowsDuringTask( requestType );
                    break;
                }
            }

            if( typeHandled && !allowedDuringTask )
            {
                ApiResponse error;
                setResponseHeader( error, m_token, activeCapabilities );
                error.mutable_status()->set_status( ApiStatusCode::AS_BUSY );
                error.mutable_status()->set_error_message(
                        "a task is running; only task status and result queries are available until it completes" );
                m_server->Reply( error.SerializeAsString() );

                if( ADVANCED_CFG::GetCfg().m_EnableAPILogging )
                    log( "Response (ERROR): " + error.Utf8DebugString() );

                return;
            }
        }
    }

    API_RESULT result;
    bool notifyNetSettings = false;

    for( API_HANDLER* handler : m_handlers )
    {
        result = handler->Handle( request );
        notifyNetSettings |= handler->clearNetSettingsNotification();

        if( result.has_value() )
            break;
        else if( result.error().status() != ApiStatusCode::AS_UNHANDLED )
            break;
    }

    if( notifyNetSettings )
    {
        // Still the client's work, not the user's
        API_CHANGE_SCOPE changeScope( niluuid, request.header().client_name() );
        NotifyNetSettingsChanged();

        const auto keeper = std::ranges::max_element( m_handlers, {}, &API_HANDLER::CanKeepNetSettings );

        if( keeper != m_handlers.end() && ( *keeper )->CanKeepNetSettings() > 0 )
            ( *keeper )->KeepNetSettings();
    }

    // Note: at the point we call Reply(), we no longer own requestString.

    if( result.has_value() )
    {
        setResponseHeader( *result, m_token, activeCapabilities );
        m_server->Reply( result->SerializeAsString() );

        if( ADVANCED_CFG::GetCfg().m_EnableAPILogging )
            log( "Response: " + result->Utf8DebugString() );
    }
    else
    {
        ApiResponse error;
        error.mutable_status()->CopyFrom( result.error() );
        setResponseHeader( error, m_token, activeCapabilities );

        if( result.error().status() == ApiStatusCode::AS_UNHANDLED )
        {
            std::string type;

            if( !google::protobuf::Any::ParseAnyTypeUrl( request.message().type_url(), &type ) )
                type = "<unparseable Any>";

            std::string msg = fmt::format( "no handler available for request of type {}", type );
            error.mutable_status()->set_error_message( msg );
        }

        m_server->Reply( error.SerializeAsString() );

        if( ADVANCED_CFG::GetCfg().m_EnableAPILogging )
            log( "Response (ERROR): " + error.Utf8DebugString() );
    }
}


void KICAD_API_SERVER::log( const std::string& aOutput )
{
    FILE* fp = wxFopen( m_logFilePath.GetFullPath(), wxT( "a" ) );

    if( !fp )
        return;

    wxString out;
    wxDateTime now = wxDateTime::Now();

    fprintf( fp, "%s", TO_UTF8( out.Format( wxS( "%s: %s" ),
                                            now.FormatISOCombined(), aOutput ) ) );
    fclose( fp );
}
