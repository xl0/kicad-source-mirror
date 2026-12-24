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
#include <footprint.h>
#include <pad.h>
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
#include <vector>


// Parallel parts of the pair may not come closer to each other than the pair's gap
static bool keepsGap( const PNS::LINE& aP, const PNS::LINE& aN, int aGap )
{
    for( int i = 0; i < aP.SegmentCount(); i++ )
    {
        for( int j = 0; j < aN.SegmentCount(); j++ )
        {
            const SEG& p = aP.CLine().CSegment( i );
            const SEG& n = aN.CLine().CSegment( j );

            // The router works to a micrometre
            if( p.ApproxParallel( n, 10 ) && p.Distance( n ) - aP.Width() < aGap - pcbIUScale.mmToIU( 0.001 ) )
                return false;
        }
    }

    return true;
}


/**
 * The rule for the area of the BGA allows a clearance (0.075 mm) lower than the pair's gap (0.1 mm).
 *
 * https://gitlab.com/kicad/code/kicad/-/issues/24743
 */
BOOST_AUTO_TEST_CASE( DiffPairKeepsGapBetweenBgaPads )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue24743/issue24743", board );
    BOOST_REQUIRE( board );

    PNS::ROUTER           router;
    PNS_KICAD_IFACE_BASE  iface;
    PNS::ROUTING_SETTINGS settings( nullptr, "" );

    iface.SetBoard( board.get() );
    router.SetInterface( &iface );
    router.LoadSettings( &settings );
    router.SyncWorld();
    router.SetMode( PNS::PNS_MODE_ROUTE_DIFF_PAIR );
    settings.SetMode( PNS::RM_Walkaround );

    FOOTPRINT* bga = board->FindFootprintByReference( "U1" );
    BOOST_REQUIRE( bga );

    const int step = pcbIUScale.mmToIU( 0.1 );
    const int layer = iface.GetPNSLayerFromBoardLayer( F_Cu );

    // In steps from the start pad: one cursor position from C1 has no solution
    const std::vector<VECTOR2I> cursors = { { 16, -1 }, { 5, 0 }, { 16, 1 }, { -9, 6 }, { 21, 6 }, { 24, 9 },
                                            { 24, -11 }, { 23, 1 }, { 0, -5 }, { -1, 6 }, { 1, 6 } };

    int routed = 0;

    for( const char* padNumber : { "A2", "C1" } )
    {
        PAD*       pad = bga->FindPadByNumber( padNumber );
        PNS::ITEM* start = router.GetWorld()->FindItemByParent( pad );
        BOOST_REQUIRE( start );

        PNS::SIZES_SETTINGS sizes( router.Sizes() );
        BOOST_REQUIRE( iface.ImportSizes( sizes, start, layer, nullptr, pad->GetPosition() ) );
        BOOST_REQUIRE_EQUAL( sizes.DiffPairWidth(), pcbIUScale.mmToIU( 0.099 ) );
        BOOST_REQUIRE_EQUAL( sizes.DiffPairGap(), pcbIUScale.mmToIU( 0.1 ) );
        router.UpdateSizes( sizes );

        for( bool flipPosture : { false, true } )
        {
            for( const VECTOR2I& offset : cursors )
            {
                BOOST_REQUIRE( router.StartRouting( pad->GetPosition(), start, layer ) );

                if( flipPosture )
                    router.FlipPosture();

                router.Move( pad->GetPosition() + offset * step, nullptr );

                PNS::DIFF_PAIR trace = static_cast<PNS::DIFF_PAIR_PLACER*>( router.Placer() )->CurrentTrace();

                if( trace.PLine().SegmentCount() && trace.NLine().SegmentCount() )
                    routed++;

                BOOST_CHECK_MESSAGE( keepsGap( trace.PLine(), trace.NLine(), sizes.DiffPairGap() ),
                                     "gap violated from " << padNumber << ", flipped posture " << flipPosture
                                                          << ", cursor at " << offset.x << ", " << offset.y );

                router.StopRouting();
            }
        }
    }

    BOOST_CHECK_EQUAL( routed, 42 );
}
