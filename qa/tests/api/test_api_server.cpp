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

#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <boost/test/unit_test.hpp>

#include <google/protobuf/empty.pb.h>
#include <wx/app.h>
#include <wx/apptrait.h>
#include <wx/evtloop.h>

#include <api/api_handler.h>
#include <api/api_server.h>
#include <api/common/commands/base_commands.pb.h>
#include <api/common/envelope.pb.h>
#include <kinng.h>
#include <qa_utils/file_utils.h>

using namespace std::chrono_literals;
using CLOCK = std::chrono::steady_clock;


namespace
{

/// Pings are edits to it
class HAND_AND_EDITS : public API_HANDLER
{
public:
    HAND_AND_EDITS()
    {
        registerHandler<kiapi::common::commands::Ping, google::protobuf::Empty>( &HAND_AND_EDITS::handlePing );
    }

    bool MayTakeTime( const std::string& aTypeName ) const override { return true; }
    bool IsHandAtWork() const override { return m_handAtWork; }

    bool                      m_handAtWork = true;
    std::chrono::milliseconds m_editTakes = 0ms;
    int                       m_edits = 0;

private:
    HANDLER_RESULT<google::protobuf::Empty> handlePing( const HANDLER_CONTEXT<kiapi::common::commands::Ping>& aCtx )
    {
        m_edits++;
        std::this_thread::sleep_for( m_editTakes );
        m_handAtWork = true;
        return google::protobuf::Empty();
    }
};


struct SERVER_FIXTURE
{
    SERVER_FIXTURE() :
            m_tempDir( "kicad_qa_api_server" ),
            m_server( false ),
            m_loop( wxTheApp->GetTraits()->CreateEventLoop() ),
            m_activator( m_loop.get() )
    {
        const wxString path( ( m_tempDir.Path() / "api.sock" ).string() );

        m_server.SetSocketPath( path );
        m_server.RegisterHandler( &m_handler );
        m_server.SetReadyToReply();
        m_server.Start();
        BOOST_REQUIRE( m_server.Running() );
    }

    ~SERVER_FIXTURE() { m_server.DeregisterHandler( &m_handler ); }

    /// @return how long the answer took, from a client of its own
    std::future<std::chrono::milliseconds> Edit( std::chrono::milliseconds aAfter = 0ms )
    {
        return std::async( std::launch::async,
                           [url = m_server.SocketPath(), aAfter]()
                           {
                               std::this_thread::sleep_for( aAfter );

                               kiapi::common::ApiRequest request;
                               request.mutable_message()->PackFrom( kiapi::common::commands::Ping() );

                               KINNG_REQUEST_CLIENT client( url );
                               client.SetReconnect( 10, 10 );   // The server may not listen yet; else it dials again up to 1 s later
                               client.Start();

                               const auto start = CLOCK::now();
                               client.RequestSync( request.SerializeAsString(), 8000 );
                               return std::chrono::duration_cast<std::chrono::milliseconds>( CLOCK::now() - start );
                           } );
    }

    void RunFor( std::chrono::milliseconds aTime )
    {
        for( const auto end = CLOCK::now() + aTime; CLOCK::now() < end; )
        {
            m_loop->DispatchTimeout( 10 );
            wxTheApp->ProcessPendingEvents();
        }
    }

    KI_TEST::SCOPED_TEMP_DIR         m_tempDir;
    HAND_AND_EDITS                   m_handler;
    KICAD_API_SERVER                 m_server;
    std::unique_ptr<wxEventLoopBase> m_loop;
    wxEventLoopActivator             m_activator;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( ApiServer, SERVER_FIXTURE )

BOOST_AUTO_TEST_CASE( StoppedWhileAnEditWaits )
{
    auto edit = Edit();

    RunFor( 300ms );
    m_server.Stop();
    RunFor( 300ms );

    BOOST_CHECK_EQUAL( m_handler.m_edits, 0 );
}

BOOST_AUTO_TEST_CASE( EditWaitsHalfASecondAtMost )
{
    auto edit = Edit();

    RunFor( 2000ms );
    BOOST_REQUIRE( edit.wait_for( 0ms ) == std::future_status::ready );

    const std::chrono::milliseconds time = edit.get();
    BOOST_CHECK_GE( time.count(), 400 );
    BOOST_CHECK_LE( time.count(), 1200 );
    BOOST_TEST_MESSAGE( "waited " << time.count() << " ms" );
}

BOOST_AUTO_TEST_CASE( TimeBehindOthersCounts )
{
    // The first goes in at once and takes a second, in which the next one comes and the hand begins to work
    m_handler.m_handAtWork = false;
    m_handler.m_editTakes = 1000ms;

    auto first = Edit();
    auto second = Edit( 300ms );

    RunFor( 1200ms );
    BOOST_CHECK_EQUAL( m_handler.m_edits, 2 );
}

BOOST_AUTO_TEST_CASE( HandHasItsTurnAmongManyEdits )
{
    m_handler.m_handAtWork = false;
    m_handler.m_editTakes = 1000ms;

    std::vector<std::future<std::chrono::milliseconds>> edits;

    for( int ii = 0; ii < 5; ++ii )
        edits.push_back( Edit() );

    // Three go in one after the other, the fourth waits
    RunFor( 3300ms );
    BOOST_CHECK_EQUAL( m_handler.m_edits, 3 );

    RunFor( 500ms );
    BOOST_CHECK_GE( m_handler.m_edits, 4 );
}

BOOST_AUTO_TEST_SUITE_END()
