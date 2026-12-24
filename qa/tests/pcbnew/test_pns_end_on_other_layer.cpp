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
#include <netinfo.h>
#include <pcb_track.h>

#include <router/pns_kicad_iface.h>
#include <router/pns_node.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_segment.h>
#include <router/pns_sizes_settings.h>


/**
 * Routes a track whose last segment runs along an existing diagonal F.Cu track of the same net,
 * and ends in the middle of that track.
 */
struct PNS_END_ON_TRACK_FIXTURE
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

    void route( PCB_LAYER_ID aLayer, bool aWithVia )
    {
        m_net = new NETINFO_ITEM( &m_board, wxS( "A" ), 1 );
        m_board.Add( m_net );

        PCB_TRACK* target = addTrack( mm( 10, 10 ), mm( 22, 22 ), F_Cu );
        PCB_TRACK* start = addTrack( mm( 20, 35 ), m_start, aLayer );

        m_iface.SetBoard( &m_board );
        m_router.SetInterface( &m_iface );
        m_router.SyncWorld();
        m_router.LoadSettings( &m_settings );
        m_router.SetMode( PNS::PNS_MODE_ROUTE_SINGLE );

        m_layer = m_iface.GetPNSLayerFromBoardLayer( aLayer );

        PNS::SIZES_SETTINGS sizes( m_router.Sizes() );
        sizes.SetTrackWidth( pcbIUScale.mmToIU( 0.2 ) );
        sizes.SetViaDiameter( pcbIUScale.mmToIU( 0.6 ) );
        sizes.SetViaDrill( pcbIUScale.mmToIU( 0.3 ) );
        sizes.SetViaType( VIATYPE::THROUGH );
        m_router.UpdateSizes( sizes );

        PNS::ITEM* startItem = m_router.GetWorld()->FindItemByParent( start );
        PNS::ITEM* endItem = m_router.GetWorld()->FindItemByParent( target );

        BOOST_REQUIRE( m_router.StartRouting( m_start, startItem, m_layer ) );

        if( aWithVia )
            m_router.ToggleViaPlacement();

        BOOST_REQUIRE( m_router.Move( m_end, endItem ) );
        BOOST_REQUIRE( m_router.FixRoute( m_end, endItem, false, false ) );
        m_router.CommitRouting();
        m_router.StopRouting();
    }

    /// Length of the segments on the routed layer that lie on the target track
    int64_t copperAlongTarget()
    {
        const SEG              targetSeg( mm( 10, 10 ), mm( 22, 22 ) );
        std::set<PNS::ITEM*>   items;
        int64_t                length = 0;

        m_router.GetWorld()->AllItemsInNet( m_net, items, PNS::ITEM::SEGMENT_T );

        for( PNS::ITEM* item : items )
        {
            const SEG& seg = static_cast<PNS::SEGMENT*>( item )->Seg();

            BOOST_TEST_MESSAGE( wxString::Format( "layer %d: %d,%d - %d,%d", item->Layer(), seg.A.x, seg.A.y,
                                                  seg.B.x, seg.B.y ) );

            if( item->Layer() == m_layer && targetSeg.Contains( seg ) )
                length += seg.Length();
        }

        return length;
    }

    const VECTOR2I m_start = mm( 20, 25 );
    const VECTOR2I m_corner = mm( 20, 20 );
    const VECTOR2I m_end = mm( 15, 15 );

    BOARD                 m_board;
    NETINFO_ITEM*         m_net = nullptr;
    int                   m_layer = 0;
    PNS_KICAD_IFACE_BASE  m_iface;
    PNS::ROUTING_SETTINGS m_settings{ nullptr, "" };
    PNS::ROUTER           m_router;
};


// https://gitlab.com/kicad/code/kicad/-/issues/24359
// The segment up to the via was dropped, as if the track on the other layer already made the connection
BOOST_FIXTURE_TEST_CASE( ViaOntoCollinearTrackOnOtherLayer, PNS_END_ON_TRACK_FIXTURE )
{
    route( B_Cu, true );

    BOOST_CHECK_EQUAL( copperAlongTarget(), ( m_end - m_corner ).EuclideanNorm() );

    const PNS::JOINT* joint = m_router.GetWorld()->FindJoint( m_end, m_layer, m_net );

    BOOST_REQUIRE( joint );
    BOOST_CHECK_EQUAL( joint->LinkCount( PNS::ITEM::VIA_T ), 1 );
}


// On the same layer the existing track does make the connection, so it must not be doubled
BOOST_FIXTURE_TEST_CASE( EndOnCollinearTrackOnSameLayer, PNS_END_ON_TRACK_FIXTURE )
{
    route( F_Cu, false );

    BOOST_CHECK_LE( copperAlongTarget(), ( mm( 22, 22 ) - mm( 10, 10 ) ).EuclideanNorm() + 1 );
    BOOST_CHECK( m_router.GetWorld()->FindJoint( m_corner, m_layer, m_net ) );
}
