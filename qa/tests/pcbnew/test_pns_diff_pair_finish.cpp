/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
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

#include <board.h>
#include <board_design_settings.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <pcbnew_utils/board_test_utils.h>
#include <settings/settings_manager.h>

#include <router/pns_diff_pair_placer.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_node.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_sizes_settings.h>
#include <router/pns_solid.h>

#include <memory>


/**
 * Route a differential pair from two vias to two pads, with the sizes taken from the start item.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/21230
 */
BOOST_AUTO_TEST_CASE( DiffPairFromViasToPads )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue21230/issue21230", board );
    BOOST_REQUIRE( board );

    // "Use width of the starting track"
    board->GetDesignSettings().m_UseConnectedTrackWidth = true;

    PNS::ROUTER           router;
    PNS_KICAD_IFACE_BASE  iface;
    PNS::ROUTING_SETTINGS settings( nullptr, "" );

    iface.SetBoard( board.get() );
    router.SetInterface( &iface );
    router.LoadSettings( &settings );
    router.SetMode( PNS::PNS_MODE_ROUTE_DIFF_PAIR );

    FOOTPRINT* hub = board->FindFootprintByReference( "U5" );
    BOOST_REQUIRE( hub );

    PAD* padP = hub->FindPadByNumber( "53" );
    PAD* padN = hub->FindPadByNumber( "54" );
    BOOST_REQUIRE( padP && padN );

    const int layer = iface.GetPNSLayerFromBoardLayer( F_Cu );
    int       viaCount = 0;

    for( PCB_TRACK* via : board->Tracks() )
    {
        if( via->Type() != PCB_VIA_T )
            continue;

        viaCount++;

        for( PNS::PNS_MODE mode : { PNS::RM_MarkObstacles, PNS::RM_Walkaround, PNS::RM_Shove } )
        {
            BOOST_TEST_CONTEXT( "start net " << via->GetNetname() << ", mode " << mode )
            {
                settings.SetMode( mode );
                router.SyncWorld();

                PNS::ITEM* start = router.GetWorld()->FindItemByParent( via );
                PNS::ITEM* end = router.GetWorld()->FindItemByParent( padP );
                BOOST_REQUIRE( start && end );

                PNS::SIZES_SETTINGS sizes( router.Sizes() );
                BOOST_REQUIRE( iface.ImportSizes( sizes, start, layer, nullptr, via->GetPosition() ) );
                BOOST_CHECK_EQUAL( sizes.DiffPairWidth(), pcbIUScale.mmToIU( 0.11176 ) );
                BOOST_CHECK_EQUAL( sizes.DiffPairGap(), pcbIUScale.mmToIU( 0.127 ) );
                router.UpdateSizes( sizes );

                BOOST_REQUIRE( router.StartRouting( via->GetPosition(), start, layer ) );
                BOOST_CHECK( router.Move( padP->GetPosition(), end ) );

                PNS::DIFF_PAIR trace = static_cast<PNS::DIFF_PAIR_PLACER*>( router.Placer() )->CurrentTrace();

                BOOST_REQUIRE( trace.CP().SegmentCount() && trace.CN().SegmentCount() );
                BOOST_CHECK_EQUAL( trace.CP().CLastPoint(), padP->GetPosition() );
                BOOST_CHECK_EQUAL( trace.CN().CLastPoint(), padN->GetPosition() );

                // True only when the pair has been finished
                BOOST_CHECK( router.FixRoute( padP->GetPosition(), end, false, false ) );

                router.StopRouting();
            }
        }
    }

    BOOST_CHECK_EQUAL( viaCount, 2 );
}
