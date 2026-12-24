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

/**
 * @file test_pns_meander_spacing.cpp
 *
 * The legs of a tuning pattern belong to one net, so clearance rules must not push them further
 * apart than the spacing setting asks for.  Physical clearance rules apply within a net and must.
 *
 * https://gitlab.com/kicad/code/kicad/-/issues/26212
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

#include <memory>
#include <set>


struct MEANDER_SPACING_FIXTURE
{
    MEANDER_SPACING_FIXTURE() :
            m_routingSettings( nullptr, "" )
    {
        KI_TEST::LoadBoard( m_settingsManager, "issue26212", m_board );

        m_iface.SetBoard( m_board.get() );
        m_router.SetInterface( &m_iface );
        m_router.ClearWorld();
        m_router.SyncWorld();
        m_router.LoadSettings( &m_routingSettings );
    }

    ~MEANDER_SPACING_FIXTURE()
    {
        m_router.StopRouting();
    }

    PNS::MEANDER_PLACER_BASE* Tune( PNS::ROUTER_MODE aMode, const wxString& aNet, int aSpacing )
    {
        PCB_TRACK* track = nullptr;

        for( PCB_TRACK* candidate : m_board->Tracks() )
        {
            if( candidate->GetNetname() == aNet )
                track = candidate;
        }

        BOOST_REQUIRE( track );

        m_router.SetMode( aMode );
        BOOST_REQUIRE_MESSAGE( m_router.StartRouting( track->GetStart(),
                                                      m_router.GetWorld()->FindItemByParent( track ),
                                                      m_iface.GetPNSLayerFromBoardLayer( F_Cu ) ),
                               m_router.FailureReason() );

        PNS::MEANDER_PLACER_BASE* placer = static_cast<PNS::MEANDER_PLACER_BASE*>( m_router.Placer() );
        PNS::MEANDER_SETTINGS     settings;

        settings.m_spacing = aSpacing;
        settings.m_keepEndpoints = true;
        settings.m_netClass = track->GetEffectiveNetClass();
        settings.SetTargetSkew( pcbIUScale.mmToIU( 1000 ) );
        placer->UpdateSettings( settings );
        m_router.Move( track->GetEnd(), nullptr );

        return placer;
    }

    // Smallest centre to centre distance between the legs of each tuned (horizontal) track.
    void CheckLegDistance( PNS::MEANDER_PLACER_BASE* aPlacer, int aExpected )
    {
        const PNS::ITEM_SET traces = aPlacer->Traces();

        for( const PNS::ITEM* item : traces.CItems() )
        {
            const SHAPE_LINE_CHAIN& chain = static_cast<const PNS::LINE*>( item )->CLine();
            std::set<int>           legs;

            for( int i = 0; i < chain.SegmentCount(); i++ )
            {
                const SEG seg = chain.CSegment( i );

                if( !chain.IsArcSegment( i ) && seg.A.x == seg.B.x )
                    legs.insert( seg.A.x );
            }

            BOOST_REQUIRE_GT( legs.size(), 2 );

            int distance = std::numeric_limits<int>::max();

            for( auto it = std::next( legs.begin() ); it != legs.end(); ++it )
                distance = std::min( distance, *it - *std::prev( it ) );

            BOOST_CHECK_LE( std::abs( distance - aExpected ), 10 );
            BOOST_TEST_MESSAGE( "leg distance " << distance << ", expected " << aExpected );
        }
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    PNS::ROUTING_SETTINGS  m_routingSettings;
    PNS_KICAD_IFACE_BASE   m_iface;
    PNS::ROUTER            m_router;
};


BOOST_FIXTURE_TEST_SUITE( PNSMeanderSpacing, MEANDER_SPACING_FIXTURE )


BOOST_AUTO_TEST_CASE( SingleTrack )
{
    CheckLegDistance( Tune( PNS::PNS_MODE_TUNE_SINGLE, "/SINGLE", pcbIUScale.mmToIU( 0.5 ) ),
                      pcbIUScale.mmToIU( 0.5 ) );
}


BOOST_AUTO_TEST_CASE( LegsKeepTrackWidthApart )
{
    CheckLegDistance( Tune( PNS::PNS_MODE_TUNE_SINGLE, "/SINGLE", pcbIUScale.mmToIU( 0.1 ) ),
                      pcbIUScale.mmToIU( 0.4 ) );
}


BOOST_AUTO_TEST_CASE( SingleTrackOfDiffPair )
{
    CheckLegDistance( Tune( PNS::PNS_MODE_TUNE_SINGLE, "/PAIR_P", pcbIUScale.mmToIU( 0.5 ) ),
                      pcbIUScale.mmToIU( 0.5 ) );
}


BOOST_AUTO_TEST_CASE( DiffPairSkew )
{
    CheckLegDistance( Tune( PNS::PNS_MODE_TUNE_DIFF_PAIR_SKEW, "/PAIR_P", pcbIUScale.mmToIU( 0.5 ) ),
                      pcbIUScale.mmToIU( 0.5 ) );
}


BOOST_AUTO_TEST_CASE( DiffPair )
{
    // Facing legs are closer than the spacing setting by the distance between the coupled tracks.
    CheckLegDistance( Tune( PNS::PNS_MODE_TUNE_DIFF_PAIR, "/PAIR_P", pcbIUScale.mmToIU( 0.9 ) ),
                      pcbIUScale.mmToIU( 0.5 ) );
}


BOOST_AUTO_TEST_CASE( PhysicalClearanceApplies )
{
    CheckLegDistance( Tune( PNS::PNS_MODE_TUNE_SINGLE, "/PHYSICAL", pcbIUScale.mmToIU( 0.1 ) ),
                      pcbIUScale.mmToIU( 0.5 ) );
}


BOOST_AUTO_TEST_CASE( SpacingStep )
{
    PNS::MEANDER_PLACER_BASE* placer = Tune( PNS::PNS_MODE_TUNE_SINGLE, "/SINGLE", pcbIUScale.mmToIU( 0.5 ) );

    placer->SpacingStep( -1 );
    BOOST_CHECK_EQUAL( placer->MeanderSettings().m_spacing, pcbIUScale.mmToIU( 0.45 ) );
}


BOOST_AUTO_TEST_SUITE_END()
