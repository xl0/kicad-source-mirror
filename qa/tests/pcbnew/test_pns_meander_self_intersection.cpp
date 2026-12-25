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
#include <pcb_track.h>
#include <pcbnew_utils/board_test_utils.h>
#include <settings/settings_manager.h>

#include <router/pns_kicad_iface.h>
#include <router/pns_line.h>
#include <router/pns_meander_placer_base.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>


struct MEANDER_SELF_INTERSECTION_FIXTURE
{
    MEANDER_SELF_INTERSECTION_FIXTURE() :
            m_routingSettings( nullptr, "" )
    {
        KI_TEST::LoadBoard( m_settingsManager, "issue10084", m_board );

        m_iface.SetBoard( m_board.get() );
        m_router.SetInterface( &m_iface );
        m_router.ClearWorld();
        m_router.SyncWorld();
        m_router.LoadSettings( &m_routingSettings );
    }

    /// Tune from aStart to aEnd (in mm), check the distances, and return the length in mm.
    double Tune( PNS::ROUTER_MODE aMode, const VECTOR2D& aStart, const VECTOR2D& aEnd,
                 bool aSingleSided = false )
    {
        const VECTOR2I start( pcbIUScale.mmToIU( aStart.x ), pcbIUScale.mmToIU( aStart.y ) );
        const VECTOR2I end( pcbIUScale.mmToIU( aEnd.x ), pcbIUScale.mmToIU( aEnd.y ) );
        PCB_TRACK*     track = nullptr;

        for( PCB_TRACK* candidate : m_board->Tracks() )
        {
            if( candidate->HitTest( start ) )
                track = candidate;
        }

        BOOST_REQUIRE( track );

        m_router.SetMode( aMode );
        BOOST_REQUIRE( m_router.StartRouting( start, m_router.GetWorld()->FindItemByParent( track ),
                                              m_iface.GetPNSLayerFromBoardLayer( F_Cu ) ) );

        PNS::MEANDER_PLACER_BASE* placer = static_cast<PNS::MEANDER_PLACER_BASE*>( m_router.Placer() );
        PNS::MEANDER_SETTINGS     settings;

        settings.m_initialSide = PNS::MEANDER_SIDE_LEFT;
        settings.m_singleSided = aSingleSided;
        settings.m_netClass = track->GetEffectiveNetClass();
        placer->UpdateSettings( settings );
        m_router.Move( end, nullptr );

        const PNS::ITEM_SET           traces = placer->Traces();
        std::vector<SHAPE_LINE_CHAIN> chains;

        for( const PNS::ITEM* item : traces.CItems() )
            chains.push_back( static_cast<const PNS::LINE*>( item )->CLine() );

        for( const SHAPE_LINE_CHAIN& chain : chains )
        {
            int minDistance = INT_MAX;

            for( int i = 0; i < chain.SegmentCount(); i++ )
            {
                int between = 0;

                for( int j = i + 1; j < chain.SegmentCount(); j++ )
                {
                    // Skip what is close along the track, too
                    if( between > pcbIUScale.mmToIU( 0.7 ) )
                        minDistance = std::min( minDistance, chain.CSegment( i ).Distance( chain.CSegment( j ) ) );

                    between += chain.CSegment( j ).Length();
                }
            }

            // The width is 0.15 mm, and there has to be as much between the tracks
            BOOST_CHECK_GT( minDistance, pcbIUScale.mmToIU( 0.29 ) );
        }

        if( chains.size() == 2 )
            BOOST_CHECK( !chains[0].Intersects( chains[1] ) );

        m_router.StopRouting();

        return pcbIUScale.IUTomm( chains[0].Length() );
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    PNS::ROUTING_SETTINGS  m_routingSettings;
    PNS_KICAD_IFACE_BASE   m_iface;
    PNS::ROUTER            m_router;
};


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/10084
 *
 * Meanders must not run into the rest of the track they are made from.
 */
BOOST_FIXTURE_TEST_SUITE( PNSMeanderSelfIntersection, MEANDER_SELF_INTERSECTION_FIXTURE )


BOOST_AUTO_TEST_CASE( LegOfLoop )
{
    Tune( PNS::PNS_MODE_TUNE_SINGLE, { 40.6, 31 }, { 40.6, 49 } );
}


BOOST_AUTO_TEST_CASE( DiffPairU )
{
    Tune( PNS::PNS_MODE_TUNE_DIFF_PAIR, { 21, 90 }, { 21, 91.5 } );
}


// The first meander after the corner has to start a bit further on, but the leg must not stay empty.
BOOST_AUTO_TEST_CASE( DiffPairCorner )
{
    BOOST_CHECK_GT( Tune( PNS::PNS_MODE_TUNE_DIFF_PAIR, { 21.5, 109.775 }, { 38.907, 100.775 }, true ), 40 );
}


BOOST_AUTO_TEST_CASE( StraightWideDiffPair )
{
    BOOST_CHECK_GT( Tune( PNS::PNS_MODE_TUNE_DIFF_PAIR, { 21, 120 }, { 59, 120 } ), 110 );
}


// One line has a corner more than the other one before the segment which gets the meanders.
BOOST_AUTO_TEST_CASE( DiffPairWithStub )
{
    for( bool singleSided : { false, true } )
        BOOST_CHECK_GT( Tune( PNS::PNS_MODE_TUNE_DIFF_PAIR, { 20.05, 129.85 }, { 61, 131 }, singleSided ), 70 );
}


BOOST_AUTO_TEST_SUITE_END()
