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

#ifndef KICAD_KINNG_WEBSOCKET_H
#define KICAD_KINNG_WEBSOCKET_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>


/**
 * A WebSocket server on 127.0.0.1, on a port the system chooses, for protocols that exchange one JSON object or
 * array per text message (e.g. MCP).
 *
 * One private thread owns every connection. The callbacks run on that thread; everything public may be called
 * from any other thread and never blocks on the network, except that Stop() joins the thread.
 */
class KINNG_WEBSOCKET_SERVER
{
public:
    using CLIENT_ID = std::uint64_t;

    /// aMessage is one complete JSON value, not validated beyond its brackets
    using ON_MESSAGE = std::function<void( CLIENT_ID aClient, const std::string& aMessage )>;
    using ON_DISCONNECT = std::function<void( CLIENT_ID aClient )>;

    /**
     * @param aSubprotocol is the WebSocket subprotocol a client must request.
     * @param aAuthHeader is the HTTP request header in which a client must send aAuthToken. nng gives access to
     *                    headers only after the upgrade, so a client without it is accepted and closed at once,
     *                    before anything is read from it or sent to it.
     */
    KINNG_WEBSOCKET_SERVER( const std::string& aSubprotocol, const std::string& aAuthHeader,
                            const std::string& aAuthToken );

    ~KINNG_WEBSOCKET_SERVER();

    void SetCallbacks( ON_MESSAGE aOnMessage, ON_DISCONNECT aOnDisconnect );

    /**
     * @param aPort is the port to listen on if it is free.  Otherwise, and with 0, it is any free one, see Port()
     * @return false, with the reason in LastError(), if the server could not listen
     */
    bool Start( int aPort = 0 );

    /// Close every connection. No callback runs after it returns. Must not be called from a callback.
    void Stop();

    /// The port listened on, 0 when not running
    int Port() const;

    const std::string& LastError() const;

    /// Queue a message; one to a client that has gone is dropped
    void Send( CLIENT_ID aClient, std::string aMessage );

private:
    struct IMPL;

    std::unique_ptr<IMPL> m_impl;
};

#endif // KICAD_KINNG_WEBSOCKET_H
