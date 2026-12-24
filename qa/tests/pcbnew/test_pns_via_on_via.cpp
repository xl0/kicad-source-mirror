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
#include <router/pns_sizes_settings.h>
#include <router/pns_via.h>


/// Counts the vias that the router hands over to the board
class VIA_COUNTING_IFACE : public PNS_KICAD_IFACE_BASE
{
public:
    void AddItem( PNS::ITEM* aItem ) override
    {
        if( aItem->OfKind( PNS::ITEM::VIA_T ) )
            m_addedVias++;
        else
            m_addedTracks++;
    }

    int m_addedVias = 0;
    int m_addedTracks = 0;
};


/**
 * Routes on F.Cu of a 4 layer board and ends with a through via on top of an existing via.
 */
struct PNS_VIA_ON_VIA_FIXTURE
{
    PNS_VIA_ON_VIA_FIXTURE()
    {
        m_board.SetCopperLayerCount( 4 );
        m_board.SetEnabledLayers( LSET::AllCuMask( 4 ) );
    }

    static VECTOR2I mm( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    }

    NETINFO_ITEM* addNet( const wxString& aName, int aCode )
    {
        NETINFO_ITEM* net = new NETINFO_ITEM( &m_board, aName, aCode );
        m_board.Add( net );
        return net;
    }

    PCB_TRACK* addTrack( const VECTOR2I& aStart, const VECTOR2I& aEnd, NETINFO_ITEM* aNet )
    {
        PCB_TRACK* track = new PCB_TRACK( &m_board );
        track->SetStart( aStart );
        track->SetEnd( aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetLayer( F_Cu );
        track->SetNet( aNet );
        m_board.Add( track );
        return track;
    }

    PCB_VIA* addVia( const VECTOR2I& aPos, NETINFO_ITEM* aNet, VIATYPE aType, PCB_LAYER_ID aBottom )
    {
        PCB_VIA* via = new PCB_VIA( &m_board );
        via->SetPosition( aPos );
        via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.6 ) );
        via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
        via->SetViaType( aType );
        via->SetLayerPair( F_Cu, aBottom );
        via->SetNet( aNet );
        m_board.Add( via );
        return via;
    }

    void route( PNS::ROUTER_MODE aMode, const VECTOR2I& aStart, BOARD_ITEM* aStartItem, const VECTOR2I& aEnd,
                BOARD_ITEM* aEndItem )
    {
        m_iface.SetBoard( &m_board );
        m_router.SetInterface( &m_iface );
        m_router.SyncWorld();
        m_router.LoadSettings( &m_settings );
        m_router.SetMode( aMode );

        PNS::SIZES_SETTINGS sizes( m_router.Sizes() );
        sizes.SetTrackWidth( pcbIUScale.mmToIU( 0.2 ) );
        sizes.SetViaDiameter( pcbIUScale.mmToIU( 0.6 ) );
        sizes.SetViaDrill( pcbIUScale.mmToIU( 0.3 ) );
        sizes.SetViaType( VIATYPE::THROUGH );
        sizes.SetDiffPairWidth( pcbIUScale.mmToIU( 0.2 ) );
        sizes.SetDiffPairGap( pcbIUScale.mmToIU( 0.2 ) );
        sizes.SetDiffPairViaGapSameAsTraceGap( false );
        sizes.SetDiffPairViaGap( pcbIUScale.mmToIU( 0.4 ) );
        m_router.UpdateSizes( sizes );

        PNS::ITEM* startItem = m_router.GetWorld()->FindItemByParent( aStartItem );
        PNS::ITEM* endItem = m_router.GetWorld()->FindItemByParent( aEndItem );

        BOOST_REQUIRE( startItem );
        BOOST_REQUIRE( endItem );
        BOOST_REQUIRE( m_router.StartRouting( aStart, startItem, m_iface.GetPNSLayerFromBoardLayer( F_Cu ) ) );

        m_router.ToggleViaPlacement();

        BOOST_REQUIRE( m_router.Move( aEnd, endItem ) );
        m_router.FixRoute( aEnd, endItem, false, false );
        m_router.CommitRouting();
    }

    BOARD                 m_board;
    VIA_COUNTING_IFACE    m_iface;
    PNS::ROUTING_SETTINGS m_settings{ nullptr, "" };
    PNS::ROUTER           m_router;
};


BOOST_FIXTURE_TEST_CASE( ViaOnViaIsNotDoubled, PNS_VIA_ON_VIA_FIXTURE )
{
    NETINFO_ITEM* net = addNet( wxS( "A" ), 1 );
    PCB_TRACK*    start = addTrack( mm( 10, 20 ), mm( 15, 20 ), net );
    PCB_VIA*      via = addVia( mm( 30, 20 ), net, VIATYPE::THROUGH, B_Cu );

    route( PNS::PNS_MODE_ROUTE_SINGLE, mm( 15, 20 ), start, mm( 30, 20 ), via );

    BOOST_CHECK_GT( m_iface.m_addedTracks, 0 );
    BOOST_CHECK_EQUAL( m_iface.m_addedVias, 0 );

    const PNS::JOINT* joint = m_router.GetWorld()->FindJoint( mm( 30, 20 ), 0, net );

    BOOST_REQUIRE( joint );
    BOOST_CHECK_EQUAL( joint->LinkCount( PNS::ITEM::VIA_T ), 1 );
    BOOST_CHECK_EQUAL( joint->LinkCount( PNS::ITEM::SEGMENT_T ), 1 );
}


// The existing via does not reach the other layers, so the new one is needed
BOOST_FIXTURE_TEST_CASE( ViaOnShorterViaIsKept, PNS_VIA_ON_VIA_FIXTURE )
{
    NETINFO_ITEM* net = addNet( wxS( "A" ), 1 );
    PCB_TRACK*    start = addTrack( mm( 10, 20 ), mm( 15, 20 ), net );
    PCB_VIA*      via = addVia( mm( 30, 20 ), net, VIATYPE::BLIND, In1_Cu );

    route( PNS::PNS_MODE_ROUTE_SINGLE, mm( 15, 20 ), start, mm( 30, 20 ), via );

    BOOST_CHECK_EQUAL( m_iface.m_addedVias, 1 );
}


BOOST_FIXTURE_TEST_CASE( DiffPairViasOnViasAreNotDoubled, PNS_VIA_ON_VIA_FIXTURE )
{
    NETINFO_ITEM* netP = addNet( wxS( "D_P" ), 1 );
    NETINFO_ITEM* netN = addNet( wxS( "D_N" ), 2 );
    PCB_TRACK*    startP = addTrack( mm( 10, 20 ), mm( 15, 20 ), netP );
    addTrack( mm( 10, 20.4 ), mm( 15, 20.4 ), netN );

    // As far apart as the router places the vias of a pair
    PCB_VIA* viaP = addVia( mm( 30, 19.7 ), netP, VIATYPE::THROUGH, B_Cu );
    addVia( mm( 30, 20.7 ), netN, VIATYPE::THROUGH, B_Cu );

    route( PNS::PNS_MODE_ROUTE_DIFF_PAIR, mm( 15, 20 ), startP, mm( 30, 19.7 ), viaP );

    BOOST_CHECK_GT( m_iface.m_addedTracks, 0 );
    BOOST_CHECK_EQUAL( m_iface.m_addedVias, 0 );
}
