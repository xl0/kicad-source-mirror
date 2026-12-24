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
#include <boost/test/data/test_case.hpp>

#include <board.h>
#include <pcb_track.h>

#include <router/pns_itemset.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_node.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_sizes_settings.h>


/**
 * Routes on F.Cu from the end of an existing track.  Items under the cursor are looked up as the
 * router tool does it, so the route finds its own copper too.
 */
struct PNS_VIA_WITHOUT_MOVING_FIXTURE
{
    static VECTOR2I mm( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    }

    PCB_TRACK* addTrack( const VECTOR2I& aStart, const VECTOR2I& aEnd, PCB_LAYER_ID aLayer )
    {
        PCB_TRACK* track = new PCB_TRACK( &m_board );
        track->SetStart( aStart );
        track->SetEnd( aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetLayer( aLayer );
        track->SetNet( m_net );
        m_board.Add( track );
        return track;
    }

    void start( PNS::PNS_MODE aMode )
    {
        PCB_TRACK* track = addTrack( mm( 5, 10 ), m_start, F_Cu );

        m_iface.SetBoard( &m_board );
        m_router.SetInterface( &m_iface );
        m_router.SyncWorld();
        m_settings.SetMode( aMode );
        m_router.LoadSettings( &m_settings );
        m_router.SetMode( PNS::PNS_MODE_ROUTE_SINGLE );

        m_front = m_iface.GetPNSLayerFromBoardLayer( F_Cu );
        m_back = m_iface.GetPNSLayerFromBoardLayer( B_Cu );

        PNS::SIZES_SETTINGS sizes( m_router.Sizes() );
        sizes.SetTrackWidth( pcbIUScale.mmToIU( 0.2 ) );
        sizes.SetViaDiameter( pcbIUScale.mmToIU( 0.6 ) );
        sizes.SetViaDrill( pcbIUScale.mmToIU( 0.3 ) );
        sizes.SetViaType( VIATYPE::THROUGH );
        m_router.UpdateSizes( sizes );

        PNS::ITEM* startItem = m_router.GetWorld()->FindItemByParent( track );

        BOOST_REQUIRE( m_router.StartRouting( m_start, startItem, m_front ) );
    }

    /// The item of the routed net at aPos, one on aLayer if there is any
    PNS::ITEM* hoverItem( const VECTOR2I& aPos, int aLayer )
    {
        PNS::ITEM* found = nullptr;
        PNS::ITEM_SET candidates = m_router.QueryHoverItems( aPos );

        for( PNS::ITEM* item : candidates.Items() )
        {
            if( item->Net() == m_net && ( !found || item->Layers().Overlaps( aLayer ) ) )
                found = item;
        }

        return found;
    }

    /// @return true if the click ended the route
    bool click( const VECTOR2I& aPos, PNS::ITEM* aEndItem )
    {
        BOOST_REQUIRE( m_router.Move( aPos, aEndItem ) );
        return m_router.FixRoute( aPos, aEndItem, false, false );
    }

    int linkCount( const VECTOR2I& aPos, int aLayer, int aKind )
    {
        const PNS::JOINT* joint = m_router.GetWorld()->FindJoint( aPos, aLayer, m_net );
        return joint ? joint->LinkCount( aKind ) : 0;
    }

    PNS_VIA_WITHOUT_MOVING_FIXTURE()
    {
        m_net = new NETINFO_ITEM( &m_board, wxS( "A" ), 1 );
        m_board.Add( m_net );
    }

    const VECTOR2I m_start = mm( 10, 10 );
    const VECTOR2I m_corner = mm( 20, 10 );
    const VECTOR2I m_end = mm( 30, 10 );

    BOARD                 m_board;
    NETINFO_ITEM*         m_net = nullptr;
    int                   m_front = 0;
    int                   m_back = 0;
    PNS_KICAD_IFACE_BASE  m_iface;
    PNS::ROUTING_SETTINGS m_settings{ nullptr, "" };
    PNS::ROUTER           m_router;
};


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23419
 *
 * Fix a segment, switch the layer and click again on the same spot: the via was placed, but the
 * route ended there instead of going on on the new layer.
 */
BOOST_DATA_TEST_CASE_F( PNS_VIA_WITHOUT_MOVING_FIXTURE, ViaOnFixedCornerContinuesRoute,
                        boost::unit_test::data::make( { PNS::RM_MarkObstacles, PNS::RM_Shove, PNS::RM_Walkaround } ),
                        mode )
{
    start( mode );
    BOOST_REQUIRE( !click( m_corner, nullptr ) );

    m_router.ToggleViaPlacement();

    PNS::ITEM* ownSegment = hoverItem( m_corner, m_back );
    BOOST_REQUIRE( ownSegment );
    BOOST_REQUIRE( !click( m_corner, ownSegment ) );

    BOOST_CHECK( !m_router.IsPlacingVia() );
    BOOST_REQUIRE( m_router.SwitchLayer( m_back ) );
    BOOST_CHECK( !click( m_end, nullptr ) );
    m_router.CommitRouting();

    BOOST_CHECK_EQUAL( linkCount( m_corner, m_front, PNS::ITEM::VIA_T ), 1 );
    BOOST_CHECK_EQUAL( linkCount( m_corner, m_front, PNS::ITEM::SEGMENT_T ), 2 );
    BOOST_CHECK_EQUAL( linkCount( m_end, m_back, PNS::ITEM::SEGMENT_T ), 1 );
}


// A via down to a track of the net on another layer has reached its target
BOOST_FIXTURE_TEST_CASE( ViaOnFixedCornerEndsOnOtherLayersTrack, PNS_VIA_WITHOUT_MOVING_FIXTURE )
{
    addTrack( m_corner, mm( 20, 20 ), B_Cu );
    start( PNS::RM_Walkaround );
    BOOST_REQUIRE( !click( m_corner, nullptr ) );
    m_router.ToggleViaPlacement();
    BOOST_CHECK( click( m_corner, hoverItem( m_corner, m_back ) ) );
    m_router.CommitRouting();

    BOOST_CHECK_EQUAL( linkCount( m_corner, m_back, PNS::ITEM::VIA_T ), 1 );
}


// With nothing fixed yet it is a lone via dropped into an existing track, which is complete
BOOST_FIXTURE_TEST_CASE( LoneViaEndsRoute, PNS_VIA_WITHOUT_MOVING_FIXTURE )
{
    start( PNS::RM_Walkaround );
    m_router.ToggleViaPlacement();
    BOOST_CHECK( click( m_start, hoverItem( m_start, m_back ) ) );
    m_router.CommitRouting();

    BOOST_CHECK_EQUAL( linkCount( m_start, m_front, PNS::ITEM::VIA_T ), 1 );
}
