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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/gpl-3.0.html
 * or you may search the http://www.gnu.org website for the version 3 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <board.h>
#include <footprint.h>
#include <lib_id.h>
#include <netlist_reader/board_netlist_updater.h>
#include <netlist_reader/pcb_netlist.h>
#include <project.h>
#include <reporter.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>


namespace
{

LIB_ID makeFpid( const wxString& aFull )
{
    LIB_ID id;
    BOOST_REQUIRE_EQUAL( id.Parse( aFull ), -1 );
    return id;
}

KIID_PATH pathOf( const KIID& aUuid )
{
    KIID_PATH path;
    path.push_back( aUuid );
    return path;
}

struct UPDATER_FIXTURE
{
    UPDATER_FIXTURE()
    {
        m_settingsManager.LoadProject( "" );
        m_board = std::make_unique<BOARD>();
        m_board->SetProject( &m_settingsManager.Prj() );

        m_toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        m_toolMgr.RegisterTool( new KI_TEST::DUMMY_TOOL() );
    }

    FOOTPRINT* addBoardFootprint( const wxString& aRef, const wxString& aFpid )
    {
        FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
        fp->SetReference( aRef );
        fp->SetFPID( makeFpid( aFpid ) );
        m_board->Add( fp );
        return fp;
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    TOOL_MANAGER           m_toolMgr;
};

} // namespace


BOOST_AUTO_TEST_SUITE( BoardNetlistUpdaterFpidChange )


// https://gitlab.com/kicad/code/kicad/-/issues/24960
// The schematic assigned a different footprint to R1. With replace footprints off the
// updater must keep the matched board footprint instead of adding a second R1.
BOOST_FIXTURE_TEST_CASE( RelinkKeepsFootprintOnFpidChange, UPDATER_FIXTURE )
{
    FOOTPRINT* fp = addBoardFootprint( wxS( "R1" ), wxS( "TestLib:R_0603" ) );

    KIID    kiid;
    NETLIST netlist;
    netlist.AddComponent( new COMPONENT( makeFpid( wxS( "TestLib:R_0805" ) ), wxS( "R1" ), wxS( "R1" ), KIID_PATH(),
                                         std::vector<KIID>{ kiid } ) );

    BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
    updater.SetIsDryRun( false );
    updater.SetWillDrag( false );
    updater.SetLookupByTimestamp( false );
    updater.SetReplaceFootprints( false );
    updater.SetDeleteUnusedFootprints( false );

    BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );

    BOOST_CHECK_EQUAL( updater.GetErrorCount(), 0 );
    BOOST_CHECK_EQUAL( updater.GetNewFootprintCount(), 0 );
    BOOST_REQUIRE_EQUAL( m_board->Footprints().size(), 1 );

    FOOTPRINT* survivor = m_board->Footprints().front();
    BOOST_CHECK( survivor == fp );
    BOOST_CHECK( survivor->GetFPID() == makeFpid( wxS( "TestLib:R_0603" ) ) );

    // matched footprints get relinked to the symbol
    BOOST_CHECK( survivor->GetPath() == pathOf( kiid ) );
}


// same thing with UUID matching
BOOST_FIXTURE_TEST_CASE( UuidMatchKeepsFootprintOnFpidChange, UPDATER_FIXTURE )
{
    KIID kiid;

    FOOTPRINT* fp = addBoardFootprint( wxS( "R1" ), wxS( "TestLib:R_0603" ) );
    fp->SetPath( pathOf( kiid ) );

    NETLIST netlist;
    netlist.AddComponent( new COMPONENT( makeFpid( wxS( "TestLib:R_0805" ) ), wxS( "R1" ), wxS( "R1" ), KIID_PATH(),
                                         std::vector<KIID>{ kiid } ) );

    BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
    updater.SetWillDrag( false );
    updater.SetLookupByTimestamp( true );
    updater.SetReplaceFootprints( false );
    updater.SetDeleteUnusedFootprints( false );

    BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );

    BOOST_CHECK_EQUAL( updater.GetErrorCount(), 0 );
    BOOST_CHECK_EQUAL( updater.GetNewFootprintCount(), 0 );
    BOOST_REQUIRE_EQUAL( m_board->Footprints().size(), 1 );
    BOOST_CHECK( m_board->Footprints().front() == fp );
    BOOST_CHECK( m_board->Footprints().front()->GetFPID() == makeFpid( wxS( "TestLib:R_0603" ) ) );
}


BOOST_FIXTURE_TEST_CASE( FpidChangeDoesNotForceDnp, UPDATER_FIXTURE )
{
    FOOTPRINT* fp = addBoardFootprint( wxS( "R1" ), wxS( "TestLib:R_0603" ) );

    NETLIST netlist;
    netlist.AddComponent( new COMPONENT( makeFpid( wxS( "TestLib:R_0805" ) ), wxS( "R1" ), wxS( "R1" ), KIID_PATH(),
                                         std::vector<KIID>{ KIID() } ) );

    BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
    updater.SetIsDryRun( false );
    updater.SetWillDrag( false );
    updater.SetLookupByTimestamp( false );
    updater.SetReplaceFootprints( false );
    updater.SetDeleteUnusedFootprints( false );

    BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );

    BOOST_CHECK_MESSAGE( !fp->IsDNP(), "R1 was marked 'Do not place' by the netlist update" );
}


// https://gitlab.com/kicad/code/kicad/-/issues/26297
// R1 has a variant footprint, so the component owns two board footprints, and the symbol now
// names a third footprint. With replace footprints off the board footprint keeps its old FPID,
// which must not cost it its place on the board.
BOOST_FIXTURE_TEST_CASE( FpidChangeKeepsVariantBaseFootprintPlaced, UPDATER_FIXTURE )
{
    FOOTPRINT* base = addBoardFootprint( wxS( "R1" ), wxS( "TestLib:R_0603" ) );
    FOOTPRINT* alt = addBoardFootprint( wxS( "R1" ), wxS( "TestLib:R_1206" ) );

    COMPONENT* component = new COMPONENT( makeFpid( wxS( "TestLib:R_0805" ) ), wxS( "R1" ), wxS( "R1" ), KIID_PATH(),
                                          std::vector<KIID>{ KIID() } );

    COMPONENT_VARIANT variant( wxS( "Alt" ) );
    variant.m_fields[wxS( "Footprint" )] = wxS( "TestLib:R_1206" );
    component->AddVariant( variant );

    NETLIST netlist;
    netlist.AddComponent( component );

    BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
    updater.SetIsDryRun( false );
    updater.SetWillDrag( false );
    updater.SetLookupByTimestamp( false );
    updater.SetReplaceFootprints( false );
    updater.SetDeleteUnusedFootprints( false );

    BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );

    BOOST_CHECK_MESSAGE( !base->IsDNP(), "R1's own footprint was marked 'Do not place'" );

    // the variant stand-in is still hidden unless its variant is active
    BOOST_CHECK( alt->IsDNP() );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26186
// R1 uses a second footprint in a variant. Once that variant is removed no symbol asks for the
// second footprint, so deleting unused footprints must remove it.
BOOST_FIXTURE_TEST_CASE( RemovedVariantFootprintIsUnused, UPDATER_FIXTURE )
{
    const KIID kiid;

    auto update =
            [&]( const wxString& aFpid, const wxString& aVariantFpid, bool aDeleteUnused, bool aReplace, bool aDryRun )
            {
                COMPONENT* component = new COMPONENT( makeFpid( aFpid ), wxS( "R1" ), wxS( "R1" ), KIID_PATH(),
                                                      std::vector<KIID>{ kiid } );
                NETLIST    netlist;

                if( !aVariantFpid.IsEmpty() )
                {
                    COMPONENT_VARIANT variant( wxS( "Alt" ) );
                    variant.m_fields[wxS( "Footprint" )] = aVariantFpid;
                    component->AddVariant( variant );
                    netlist.AddVariant( wxS( "Alt" ), wxEmptyString );
                }

                netlist.AddComponent( component );

                BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
                updater.SetIsDryRun( aDryRun );
                updater.SetWillDrag( false );
                updater.SetLookupByTimestamp( true );
                updater.SetReplaceFootprints( aReplace );
                updater.SetDeleteUnusedFootprints( aDeleteUnused );

                BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );
                BOOST_CHECK_EQUAL( updater.GetErrorCount(), 0 );
            };

    const wxString r0603 = wxS( "TestLib:R_0603" );
    const wxString r0805 = wxS( "TestLib:R_0805" );

    // The variant's footprint may come first on the board
    auto reset =
            [&]()
            {
                m_board->DeleteAllFootprints();
                addBoardFootprint( wxS( "R1" ), r0805 )->SetPath( pathOf( kiid ) );
                addBoardFootprint( wxS( "R1" ), r0603 )->SetPath( pathOf( kiid ) );
                update( r0603, r0805, true, false, false );
                BOOST_REQUIRE_EQUAL( m_board->Footprints().size(), 2 );
            };

    for( bool replace : { false, true } )
    {
        BOOST_TEST_CONTEXT( "replace footprints: " << replace )
        {
            reset();

            // A dry run and an update which is not to delete footprints keep it
            update( r0603, wxEmptyString, true, replace, true );
            update( r0603, wxEmptyString, false, replace, false );
            BOOST_REQUIRE_EQUAL( m_board->Footprints().size(), 2 );

            // The variant is gone from the board as well by now
            update( r0603, wxEmptyString, true, replace, false );
            BOOST_REQUIRE_EQUAL( m_board->Footprints().size(), 1 );
            BOOST_CHECK( m_board->Footprints().front()->GetFPID() == makeFpid( r0603 ) );

            // The symbol takes over the footprint of the variant
            reset();
            update( r0805, wxEmptyString, true, replace, false );
            BOOST_REQUIRE_EQUAL( m_board->Footprints().size(), 1 );
            BOOST_CHECK( m_board->Footprints().front()->GetFPID() == makeFpid( r0805 ) );

            // A second footprint which no variant has put there is the user's
            m_board->DeleteAllFootprints();
            addBoardFootprint( wxS( "R1" ), r0603 )->SetPath( pathOf( kiid ) );
            addBoardFootprint( wxS( "R1" ), r0805 )->SetPath( pathOf( kiid ) );
            update( r0603, wxEmptyString, true, replace, false );
            BOOST_CHECK_EQUAL( m_board->Footprints().size(), 2 );
        }
    }
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23255
// C3 has a footprint of its own and one for each of two variants. An update of a board which already
// matches the schematic must neither report nor change any 'Do not place' state.
BOOST_FIXTURE_TEST_CASE( VariantFootprintsDnpUpdateConverges, UPDATER_FIXTURE )
{
    FOOTPRINT* base = addBoardFootprint( wxS( "C3" ), wxS( "TestLib:C_1206" ) );
    FOOTPRINT* alt1 = addBoardFootprint( wxS( "C3" ), wxS( "TestLib:CP_Radial" ) );
    FOOTPRINT* alt2 = addBoardFootprint( wxS( "C3" ), wxS( "TestLib:C_Rect" ) );

    COMPONENT* component = new COMPONENT( makeFpid( wxS( "TestLib:C_1206" ) ), wxS( "C3" ), wxS( "C3" ), KIID_PATH(),
                                          std::vector<KIID>{ KIID() } );

    COMPONENT_VARIANT var1( wxS( "var1" ) );
    var1.m_fields[wxS( "Footprint" )] = wxS( "TestLib:CP_Radial" );
    component->AddVariant( var1 );

    COMPONENT_VARIANT var2( wxS( "var2" ) );
    var2.m_fields[wxS( "Footprint" )] = wxS( "TestLib:C_Rect" );
    component->AddVariant( var2 );

    NETLIST netlist;
    netlist.AddComponent( component );

    auto update =
            [&]( bool aDryRun, bool aUpdateFields ) -> wxString
            {
                WX_STRING_REPORTER    reporter;
                BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
                updater.SetReporter( &reporter );
                updater.SetIsDryRun( aDryRun );
                updater.SetWillDrag( false );
                updater.SetLookupByTimestamp( false );
                updater.SetReplaceFootprints( true );
                updater.SetDeleteUnusedFootprints( true );
                updater.SetUpdateFields( aUpdateFields );

                BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );
                return reporter.GetMessages();
            };

    auto checkDnp =
            [&]()
            {
                BOOST_CHECK( !base->GetDNPForVariant( wxEmptyString ) );
                BOOST_CHECK( base->GetDNPForVariant( wxS( "var1" ) ) );
                BOOST_CHECK( base->GetDNPForVariant( wxS( "var2" ) ) );

                BOOST_CHECK( alt1->GetDNPForVariant( wxEmptyString ) );
                BOOST_CHECK( !alt1->GetDNPForVariant( wxS( "var1" ) ) );
                BOOST_CHECK( alt1->GetDNPForVariant( wxS( "var2" ) ) );

                BOOST_CHECK( alt2->GetDNPForVariant( wxEmptyString ) );
                BOOST_CHECK( alt2->GetDNPForVariant( wxS( "var1" ) ) );
                BOOST_CHECK( !alt2->GetDNPForVariant( wxS( "var2" ) ) );
            };

    BOOST_CHECK( update( false, true ).Contains( wxS( "Do not place" ) ) );
    checkDnp();

    for( bool updateFields : { true, false } )
    {
        for( bool dryRun : { true, false } )
        {
            BOOST_TEST_CONTEXT( "update fields " << updateFields << ", dry run " << dryRun )
            {
                wxString messages = update( dryRun, updateFields );

                BOOST_CHECK_MESSAGE( !messages.Contains( wxS( "Do not place" ) ), messages );
                checkDnp();
            }
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
