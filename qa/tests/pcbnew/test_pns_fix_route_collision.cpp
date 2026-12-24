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
#include <netinfo.h>
#include <pad.h>
#include <pcb_track.h>

#include <router/pns_kicad_iface.h>
#include <router/pns_node.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_sizes_settings.h>


/**
 * A line on F.Cu that lies across other tracks and perhaps a pad, to be fixed in shove mode.
 */
struct PNS_FIX_ROUTE_FIXTURE
{
    PNS_FIX_ROUTE_FIXTURE()
    {
        for( int code : { 1, 2 } )
            m_board.Add( new NETINFO_ITEM( &m_board, wxString::Format( "N%d", code ), code ) );
    }

    static VECTOR2I mm( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    }

    PCB_TRACK* addTrack( const VECTOR2I& aStart, const VECTOR2I& aEnd, int aNetCode )
    {
        PCB_TRACK* track = new PCB_TRACK( &m_board );
        track->SetStart( aStart );
        track->SetEnd( aEnd );
        track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
        track->SetLayer( F_Cu );
        track->SetNetCode( aNetCode );
        m_board.Add( track );
        return track;
    }

    void addPad( PAD_ATTRIB aType, const VECTOR2I& aPos )
    {
        FOOTPRINT*     footprint = new FOOTPRINT( &m_board );
        PAD*           pad = new PAD( footprint );
        const VECTOR2I size = aType == PAD_ATTRIB::NPTH ? mm( 0.8, 0.8 ) : mm( 1.5, 1.5 );

        pad->SetAttribute( aType );
        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
        pad->SetSize( PADSTACK::ALL_LAYERS, size );
        pad->SetDrillSize( mm( 0.8, 0.8 ) );
        pad->SetLayerSet( aType == PAD_ATTRIB::NPTH ? PAD::UnplatedHoleMask() : PAD::PTHMask() );
        pad->SetPosition( aPos );

        if( aType != PAD_ATTRIB::NPTH )
            pad->SetNetCode( 2 );

        footprint->Add( pad );
        m_board.Add( footprint );
    }

    /// Lay a line from (10, 20) to (30, 20) in the mode that lets it collide, and ask in shove mode whether it may stay
    bool fixAcross()
    {
        PCB_TRACK* start = addTrack( mm( 5, 20 ), mm( 10, 20 ), 1 );

        m_iface.SetBoard( &m_board );
        m_router.SetInterface( &m_iface );
        m_router.SyncWorld();

        m_settings.SetMode( PNS::RM_MarkObstacles );
        m_settings.SetAllowDRCViolations( true );
        m_router.LoadSettings( &m_settings );
        m_router.SetMode( PNS::PNS_MODE_ROUTE_SINGLE );

        PNS::SIZES_SETTINGS sizes( m_router.Sizes() );
        sizes.SetTrackWidth( pcbIUScale.mmToIU( 0.2 ) );
        m_router.UpdateSizes( sizes );

        BOOST_REQUIRE( m_router.StartRouting( mm( 10, 20 ), m_router.GetWorld()->FindItemByParent( start ),
                                              m_iface.GetPNSLayerFromBoardLayer( F_Cu ) ) );
        m_router.Move( mm( 30, 20 ), nullptr );

        m_settings.SetMode( PNS::RM_Shove );
        const bool fixed = m_router.FixRoute( mm( 30, 20 ), nullptr, true, false );
        m_router.StopRouting();
        return fixed;
    }

    BOARD                 m_board;
    PNS_KICAD_IFACE_BASE  m_iface;
    PNS::ROUTING_SETTINGS m_settings{ nullptr, "" };
    PNS::ROUTER           m_router;
};


// The router sees collisions with tracks that it has shoved away already, so these don't count in shove mode
BOOST_FIXTURE_TEST_CASE( ShoveFixIgnoresTracks, PNS_FIX_ROUTE_FIXTURE )
{
    addTrack( mm( 20, 15 ), mm( 20, 25 ), 2 );
    BOOST_CHECK( fixAcross() );
}


// It may not depend on which of the items is found first
BOOST_FIXTURE_TEST_CASE( ShoveFixRefusesPadAmongTracks, PNS_FIX_ROUTE_FIXTURE )
{
    for( double x : { 19.6, 19.8, 20.0, 20.2, 20.4 } )
        addTrack( mm( x, 15 ), mm( x, 25 ), 2 );

    addPad( PAD_ATTRIB::PTH, mm( 20, 20 ) );
    BOOST_CHECK( !fixAcross() );
}


BOOST_FIXTURE_TEST_CASE( ShoveFixRefusesUnplatedHole, PNS_FIX_ROUTE_FIXTURE )
{
    addPad( PAD_ATTRIB::NPTH, mm( 20, 20 ) );
    BOOST_CHECK( !fixAcross() );
}


BOOST_FIXTURE_TEST_CASE( ShoveFixRefusesUnplatedHoleAmongTracks, PNS_FIX_ROUTE_FIXTURE )
{
    for( double x : { 19.6, 19.8, 20.0, 20.2, 20.4 } )
        addTrack( mm( x, 15 ), mm( x, 25 ), 2 );

    addPad( PAD_ATTRIB::NPTH, mm( 20, 20 ) );
    BOOST_CHECK( !fixAcross() );
}
