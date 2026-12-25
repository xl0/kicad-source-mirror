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

#include <algorithm>

#include <board.h>
#include <netinfo.h>
#include <pcb_track.h>

#include <router/pns_arc.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_node.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_segment.h>
#include <router/pns_sizes_settings.h>


/// Leaves the board alone; the tests look at the router's world
class NO_COMMIT_IFACE : public PNS_KICAD_IFACE_BASE
{
public:
    void AddItem( PNS::ITEM* aItem ) override {}
    void RemoveItem( PNS::ITEM* aItem ) override {}
};


/**
 * Routes from via to via over an existing track of 0.2 mm between them.
 */
struct PNS_REROUTE_WIDTH_FIXTURE
{
    static VECTOR2I mm( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    }

    PCB_VIA* addVia( BOARD& aBoard, const VECTOR2I& aPos, NETINFO_ITEM* aNet )
    {
        PCB_VIA* via = new PCB_VIA( &aBoard );
        via->SetPosition( aPos );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
        via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
        via->SetLayerPair( F_Cu, B_Cu );
        via->SetNet( aNet );
        aBoard.Add( via );
        return via;
    }

    /// @return the sorted widths, in um, of the tracks that end at the start via after routing
    std::vector<int> reroute( PNS::PNS_MODE aMode, bool aRemoveLoops, double aWidth )
    {
        const VECTOR2I start = mm( 10, 20 );
        const VECTOR2I end = mm( 20, 20 );

        BOARD         board;
        NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxS( "A" ), 1 );
        board.Add( net );

        PCB_VIA* startVia = addVia( board, start, net );
        PCB_VIA* endVia = addVia( board, end, net );

        PCB_TRACK* track = new PCB_TRACK( &board );
        track->SetStart( start );
        track->SetEnd( end );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetLayer( F_Cu );
        track->SetNet( net );
        board.Add( track );

        NO_COMMIT_IFACE       iface;
        PNS::ROUTING_SETTINGS settings( nullptr, "" );
        PNS::ROUTER           router;

        iface.SetBoard( &board );
        router.SetInterface( &iface );
        router.SyncWorld();
        settings.SetMode( aMode );
        settings.SetRemoveLoops( aRemoveLoops );
        router.LoadSettings( &settings );
        router.SetMode( PNS::PNS_MODE_ROUTE_SINGLE );

        PNS::SIZES_SETTINGS sizes( router.Sizes() );
        sizes.SetTrackWidth( pcbIUScale.mmToIU( aWidth ) );
        router.UpdateSizes( sizes );

        PNS::ITEM* startItem = router.GetWorld()->FindItemByParent( startVia );
        PNS::ITEM* endItem = router.GetWorld()->FindItemByParent( endVia );

        BOOST_REQUIRE( router.StartRouting( start, startItem, iface.GetPNSLayerFromBoardLayer( F_Cu ) ) );
        BOOST_REQUIRE( router.Move( end, endItem ) );
        BOOST_REQUIRE( router.FixRoute( end, endItem, false, false ) );
        router.CommitRouting();

        const PNS::JOINT* joint = router.GetWorld()->FindJoint( start, 0, net );
        std::vector<int>  widths;

        BOOST_REQUIRE( joint );

        for( PNS::ITEM* item : joint->LinkList() )
        {
            if( item->OfKind( PNS::ITEM::SEGMENT_T ) )
                widths.push_back( static_cast<PNS::SEGMENT*>( item )->Width() / 1000 );
        }

        std::sort( widths.begin(), widths.end() );
        return widths;
    }
};


/**
 * Without "Remove redundant tracks" a track routed over one of another width was dropped.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/10966
 */
BOOST_FIXTURE_TEST_CASE( RerouteWithOtherWidthIsKept, PNS_REROUTE_WIDTH_FIXTURE )
{
    for( PNS::PNS_MODE mode : { PNS::RM_MarkObstacles, PNS::RM_Walkaround, PNS::RM_Shove } )
    {
        BOOST_TEST_CONTEXT( "mode " << mode )
        {
            BOOST_TEST( reroute( mode, false, 0.4 ) == std::vector<int>( { 200, 400 } ),
                        boost::test_tools::per_element() );
            BOOST_TEST( reroute( mode, false, 0.15 ) == std::vector<int>( { 150, 200 } ),
                        boost::test_tools::per_element() );

            // An identical track is still not doubled
            BOOST_TEST( reroute( mode, false, 0.2 ) == std::vector<int>( { 200 } ),
                        boost::test_tools::per_element() );

            // With "Remove redundant tracks" the new track replaces the old one
            BOOST_TEST( reroute( mode, true, 0.4 ) == std::vector<int>( { 400 } ),
                        boost::test_tools::per_element() );
        }
    }
}


/**
 * The same for arcs, as added by the router's rounded corners.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/10966
 */
BOOST_FIXTURE_TEST_CASE( ArcWithOtherWidthIsNotRedundant, PNS_REROUTE_WIDTH_FIXTURE )
{
    PNS::NODE node;
    SHAPE_ARC shape( mm( 0, 0 ), mm( 1, 0.4 ), mm( 2, 0 ), 0 );

    auto add =
            [&]( int aWidth )
            {
                std::unique_ptr<PNS::ARC> arc = std::make_unique<PNS::ARC>( shape, nullptr );
                arc->SetWidth( aWidth );
                arc->SetLayer( 0 );
                return node.Add( std::move( arc ) );
            };

    BOOST_CHECK( add( 200000 ) );
    BOOST_CHECK( !add( 200000 ) );
    BOOST_CHECK( add( 400000 ) );
}
