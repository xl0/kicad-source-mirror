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
 * WITHOUT ANY WARRANTY, without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <boost/test/unit_test.hpp>
#include <qa_utils/git_test_fixture.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <base_units.h>
#include <dialogs/git/git_status_entries.h>
#include <dialogs/git/git_transfer.h>
#include <eda_base_frame.h>
#include <git/kicad_git_common.h>
#include <kiway.h>
#include <pgm_base.h>
#include <project.h>
#include <settings/settings_manager.h>

#include <wx/app.h>
#include <wx/modalhook.h>

#include <chrono>
#include <functional>
#include <future>
#include <thread>


namespace
{
boost::test_tools::assertion_result canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


class TEST_FRAME : public EDA_BASE_FRAME
{
public:
    TEST_FRAME( KIWAY* aKiway ) :
            EDA_BASE_FRAME( nullptr, FRAME_T_COUNT, wxS( "Test" ), wxDefaultPosition, wxSize( 400, 300 ),
                            wxDEFAULT_FRAME_STYLE | wxFRAME_NO_TASKBAR, wxS( "TestFrame" ), aKiway, unityScale )
    {
    }

    wxWindow* GetToolCanvas() const override { return nullptr; }
};


/// Accepts every message box without showing it, and runs a function at the first one
class ACCEPT_DIALOGS : public wxModalDialogHook
{
public:
    ACCEPT_DIALOGS( std::function<void()> aOnFirst ) :
            m_onFirst( std::move( aOnFirst ) )
    {
        Register();
    }

    int m_count = 0;

protected:
    int Enter( wxDialog* ) override
    {
        if( ++m_count == 1 )
            m_onFirst();

        return wxID_OK;
    }

private:
    std::function<void()> m_onFirst;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( GitSwitchProject, KI_TEST::GIT_TEST_FIXTURE,
                          *boost::unit_test::precondition( canRunDisplayTests ) )


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25923
BOOST_AUTO_TEST_CASE( WaitsForAStatusRead )
{
    KIGIT::GitRepositoryPtr repo = KI_TEST::InitGitRepository( TempPath() );
    KI_TEST::WriteGitFile( TempPath(), wxS( "test.kicad_pro" ),
                           R"({ "meta": { "filename": "test.kicad_pro", "version": 3 } })" );
    KI_TEST::CommitGitFile( repo.get(), wxS( "test.kicad_pro" ), wxS( "project" ) );
    BOOST_REQUIRE( KIGIT_COMMON( repo.get() ).CreateBranch( wxS( "topic" ) ) );

    SETTINGS_MANAGER& mgr = Pgm().GetSettingsManager();
    BOOST_REQUIRE( mgr.LoadProject( TempPath() + wxS( "/test.kicad_pro" ) ) );
    BOOST_REQUIRE( mgr.Prj().AttachGitRepository() );

    std::shared_ptr<KIGIT_COMMON> common = mgr.Prj().GetGitCommon();
    std::future<void>             reader;

    // Hold the lock as the status read does that starts when the window behind the confirmation is active again
    ACCEPT_DIALOGS dialogs(
            [&]()
            {
                std::promise<void> locked;

                reader = std::async( std::launch::async,
                                     [&]()
                                     {
                                         KIGIT::ACTION_LOCK lock = common->LockActionLocal();
                                         locked.set_value();
                                         std::this_thread::sleep_for( std::chrono::milliseconds( 300 ) );
                                     } );
                locked.get_future().wait();
            } );

    KIWAY       kiway( KFCTL_STANDALONE );
    TEST_FRAME* frame = new TEST_FRAME( &kiway );
    KIGIT_QUERY query;
    bool        finished = false;
    const auto  deadline = std::chrono::steady_clock::now() + std::chrono::seconds( 20 );

    SwitchProjectToBranch( frame, frame, wxS( "topic" ), query,
                           [&finished]()
                           {
                               finished = true;
                           } );

    while( !finished && std::chrono::steady_clock::now() < deadline )
    {
        wxTheApp->ProcessPendingEvents();
        std::this_thread::sleep_for( std::chrono::milliseconds( 1 ) );
    }

    BOOST_CHECK( finished );

    // The confirmation alone, without the message that another operation is in progress
    BOOST_CHECK_EQUAL( dialogs.m_count, 1 );
    BOOST_CHECK_EQUAL( common->GetCurrentBranchName(), wxS( "topic" ) );

    reader = {};
    delete frame;
    mgr.LoadProject( wxEmptyString );
}


BOOST_AUTO_TEST_SUITE_END()
