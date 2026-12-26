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

#include <kinng_websocket.h>

#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include <nng/nng.h>
#include <nng/transport/ws/websocket.h>


/// A client that sends a message larger than this, or leaves this many unread, is disconnected
static constexpr std::size_t MAX_MESSAGE_BYTES = 16 * 1024 * 1024;
static constexpr std::size_t MAX_UNSENT_MESSAGES = 1000;


/**
 * Cuts a stream of bytes into JSON objects and arrays. nng delivers a WebSocket connection as such a stream, in
 * which the boundaries between messages are lost, so they are found again from the brackets.
 */
class JSON_SPLITTER
{
public:
    /// Look at every byte once, however many pieces a message comes in
    void Add( const char* aData, std::size_t aSize, const std::function<void( const std::string& )>& aOnJson )
    {
        std::size_t start = 0;

        for( std::size_t i = 0; i < aSize; ++i )
        {
            const char c = aData[i];

            if( m_escaped )
            {
                m_escaped = false;
            }
            else if( m_inString )
            {
                m_escaped = c == '\\';
                m_inString = c != '"';
            }
            else if( c == '"' )
            {
                m_inString = true;
            }
            else if( c == '{' || c == '[' )
            {
                ++m_depth;
            }
            else if( ( c == '}' || c == ']' ) && m_depth > 0 && --m_depth == 0 )
            {
                m_partial.append( aData + start, i + 1 - start );
                start = i + 1;
                aOnJson( m_partial );
                m_partial.clear();
            }
        }

        m_partial.append( aData + start, aSize - start );
    }

    /// Bytes not yet forming a complete message
    std::size_t Pending() const { return m_partial.size(); }

private:
    std::string m_partial;
    std::size_t m_depth = 0;
    bool        m_inString = false;
    bool        m_escaped = false; ///< The next byte follows a backslash in a string
};


struct KINNG_WEBSOCKET_SERVER::IMPL
{
    enum class EVENT_TYPE
    {
        ACCEPTED,
        RECEIVED,
        SENT,
        SEND,   ///< Send() was called
        STOP
    };

    struct EVENT
    {
        EVENT_TYPE  type;
        CLIENT_ID   client = 0;
        std::string message;
    };

    /// What an nng operation posts when it completes
    struct COMPLETION
    {
        IMPL*      impl;
        EVENT_TYPE type;
        CLIENT_ID  client;
    };

    struct CLIENT
    {
        nng_stream*             stream = nullptr;
        nng_aio*                rxAio = nullptr;
        nng_aio*                txAio = nullptr;
        COMPLETION              rxDone;
        COMPLETION              txDone;
        std::vector<char>       rxBuffer = std::vector<char>( 65536 );
        JSON_SPLITTER           received;
        std::deque<std::string> unsent;       ///< The front one is being sent
    };

    std::string   subprotocol;
    std::string   authHeader;
    std::string   authToken;
    std::string   lastError;
    int           port = 0;
    ON_MESSAGE    onMessage;
    ON_DISCONNECT onDisconnect;

    std::thread             thread;
    std::mutex              mutex;    ///< Guards events, the only state shared between threads while running
    std::condition_variable wakeup;
    std::deque<EVENT>       events;

    // Owned by the thread while it runs
    nng_stream_listener*                         listener = nullptr;
    nng_aio*                                     acceptAio = nullptr;
    COMPLETION                                   acceptDone;
    std::map<CLIENT_ID, std::unique_ptr<CLIENT>> clients;
    CLIENT_ID                                    lastClient = 0;

    void post( EVENT aEvent )
    {
        {
            std::lock_guard<std::mutex> lock( mutex );
            events.push_back( std::move( aEvent ) );
        }

        wakeup.notify_one();
    }

    static void onComplete( void* aArg )
    {
        COMPLETION* done = static_cast<COMPLETION*>( aArg );
        done->impl->post( { done->type, done->client, {} } );
    }

    bool listen( int aPort )
    {
        const std::string url = "ws://127.0.0.1:" + std::to_string( aPort ) + "/";
        int               rv = nng_stream_listener_alloc( &listener, url.c_str() );

        if( rv == 0 )
            rv = nng_stream_listener_set_string( listener, NNG_OPT_WS_PROTOCOL, subprotocol.c_str() );

        if( rv == 0 )
            rv = nng_stream_listener_set_bool( listener, NNG_OPT_WS_SEND_TEXT, true );

        if( rv == 0 )
            rv = nng_stream_listener_set_bool( listener, NNG_OPT_WS_RECV_TEXT, true );

        // Unlimited: nng would otherwise send a long message as several
        if( rv == 0 )
            rv = nng_stream_listener_set_size( listener, NNG_OPT_WS_SENDMAXFRAME, 0 );

        if( rv == 0 )
            rv = nng_stream_listener_set_size( listener, NNG_OPT_WS_RECVMAXFRAME, MAX_MESSAGE_BYTES );

        if( rv == 0 )
            rv = nng_stream_listener_listen( listener );

        if( rv == 0 )
            rv = nng_stream_listener_get_int( listener, NNG_OPT_TCP_BOUND_PORT, &port );

        if( rv == 0 )
        {
            acceptDone = { this, EVENT_TYPE::ACCEPTED, 0 };
            rv = nng_aio_alloc( &acceptAio, onComplete, &acceptDone );
        }

        if( rv != 0 )
        {
            lastError = nng_strerror( rv );
            port = 0;

            if( listener )
                nng_stream_listener_free( listener );

            listener = nullptr;
        }

        return rv == 0;
    }

    bool isAuthorized( nng_stream* aStream ) const
    {
        const std::string option = NNG_OPT_WS_REQUEST_HEADER + authHeader;
        char*             value = nullptr;

        if( nng_stream_get_string( aStream, option.c_str(), &value ) != 0 )
            return false;

        const bool match = authToken == value;
        nng_strfree( value );
        return match;
    }

    void receive( CLIENT& aClient )
    {
        nng_iov iov = { aClient.rxBuffer.data(), aClient.rxBuffer.size() };
        nng_aio_set_iov( aClient.rxAio, 1, &iov );
        nng_stream_recv( aClient.stream, aClient.rxAio );
    }

    void sendFront( CLIENT& aClient )
    {
        std::string& message = aClient.unsent.front();
        nng_iov      iov = { message.data(), message.size() };
        nng_aio_set_iov( aClient.txAio, 1, &iov );
        nng_stream_send( aClient.stream, aClient.txAio );
    }

    void accept()
    {
        if( nng_aio_result( acceptAio ) == 0 )
        {
            nng_stream* stream = static_cast<nng_stream*>( nng_aio_get_output( acceptAio, 0 ) );

            if( isAuthorized( stream ) )
            {
                std::unique_ptr<CLIENT> client = std::make_unique<CLIENT>();
                const CLIENT_ID         id = ++lastClient;

                client->stream = stream;
                client->rxDone = { this, EVENT_TYPE::RECEIVED, id };
                client->txDone = { this, EVENT_TYPE::SENT, id };
                nng_aio_alloc( &client->rxAio, onComplete, &client->rxDone );
                nng_aio_alloc( &client->txAio, onComplete, &client->txDone );
                receive( *client );
                clients[id] = std::move( client );
            }
            else
            {
                nng_stream_close( stream );
                nng_stream_free( stream );
            }
        }

        nng_stream_listener_accept( listener, acceptAio );
    }

    void drop( CLIENT_ID aId )
    {
        CLIENT& client = *clients.at( aId );

        nng_stream_close( client.stream );

        // Waits for the callbacks, so that none refers to the client any more
        nng_aio_free( client.rxAio );
        nng_aio_free( client.txAio );
        nng_stream_free( client.stream );
        clients.erase( aId );

        onDisconnect( aId );
    }

    void handle( EVENT& aEvent )
    {
        if( aEvent.type == EVENT_TYPE::ACCEPTED )
        {
            accept();
            return;
        }

        auto it = clients.find( aEvent.client );

        if( it == clients.end() )
            return;

        CLIENT& client = *it->second;

        switch( aEvent.type )
        {
        case EVENT_TYPE::RECEIVED:
        {
            if( nng_aio_result( client.rxAio ) != 0 )
            {
                drop( aEvent.client );
                return;
            }

            client.received.Add( client.rxBuffer.data(), nng_aio_count( client.rxAio ),
                                 [&]( const std::string& aMessage )
                                 {
                                     onMessage( aEvent.client, aMessage );
                                 } );

            if( client.received.Pending() > MAX_MESSAGE_BYTES )
                drop( aEvent.client );
            else
                receive( client );

            break;
        }

        case EVENT_TYPE::SENT:
            if( nng_aio_result( client.txAio ) != 0 )
            {
                drop( aEvent.client );
                return;
            }

            client.unsent.pop_front();

            if( !client.unsent.empty() )
                sendFront( client );

            break;

        case EVENT_TYPE::SEND:
            client.unsent.push_back( std::move( aEvent.message ) );

            if( client.unsent.size() == 1 )
                sendFront( client );
            else if( client.unsent.size() > MAX_UNSENT_MESSAGES )
                drop( aEvent.client );

            break;

        default:
            break;
        }
    }

    void run()
    {
        nng_stream_listener_accept( listener, acceptAio );

        for( ;; )
        {
            EVENT event;

            {
                std::unique_lock<std::mutex> lock( mutex );
                wakeup.wait( lock, [&]() { return !events.empty(); } );
                event = std::move( events.front() );
                events.pop_front();
            }

            if( event.type == EVENT_TYPE::STOP )
                break;

            handle( event );
        }

        nng_stream_listener_close( listener );
        nng_aio_stop( acceptAio );

        while( !clients.empty() )
            drop( clients.begin()->first );

        {
            std::lock_guard<std::mutex> lock( mutex );

            // A connection accepted after the last event handled
            for( const EVENT& event : events )
            {
                if( event.type == EVENT_TYPE::ACCEPTED && nng_aio_result( acceptAio ) == 0 )
                    nng_stream_free( static_cast<nng_stream*>( nng_aio_get_output( acceptAio, 0 ) ) );
            }

            events.clear();
        }

        nng_aio_free( acceptAio );
        nng_stream_listener_free( listener );
        acceptAio = nullptr;
        listener = nullptr;
    }
};


KINNG_WEBSOCKET_SERVER::KINNG_WEBSOCKET_SERVER( const std::string& aSubprotocol, const std::string& aAuthHeader,
                                                const std::string& aAuthToken ) :
        m_impl( std::make_unique<IMPL>() )
{
    m_impl->subprotocol = aSubprotocol;
    m_impl->authHeader = aAuthHeader;
    m_impl->authToken = aAuthToken;
}


KINNG_WEBSOCKET_SERVER::~KINNG_WEBSOCKET_SERVER()
{
    Stop();
}


void KINNG_WEBSOCKET_SERVER::SetCallbacks( ON_MESSAGE aOnMessage, ON_DISCONNECT aOnDisconnect )
{
    m_impl->onMessage = std::move( aOnMessage );
    m_impl->onDisconnect = std::move( aOnDisconnect );
}


bool KINNG_WEBSOCKET_SERVER::Start( int aPort )
{
    if( m_impl->thread.joinable() )
        return true;

    if( !m_impl->listen( aPort ) && ( aPort == 0 || !m_impl->listen( 0 ) ) )
        return false;

    m_impl->thread = std::thread( [this]() { m_impl->run(); } );
    return true;
}


void KINNG_WEBSOCKET_SERVER::Stop()
{
    if( !m_impl->thread.joinable() )
        return;

    m_impl->post( { IMPL::EVENT_TYPE::STOP, 0, {} } );
    m_impl->thread.join();
    m_impl->port = 0;
}


int KINNG_WEBSOCKET_SERVER::Port() const
{
    return m_impl->port;
}


const std::string& KINNG_WEBSOCKET_SERVER::LastError() const
{
    return m_impl->lastError;
}


void KINNG_WEBSOCKET_SERVER::Send( CLIENT_ID aClient, std::string aMessage )
{
    m_impl->post( { IMPL::EVENT_TYPE::SEND, aClient, std::move( aMessage ) } );
}
