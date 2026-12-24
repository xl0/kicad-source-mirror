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

#include <router/pns_kicad_iface.h>
#include <router/pns_node.h>
#include <router/pns_placement_algo.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_segment.h>
#include <router/pns_sizes_settings.h>

#include <memory>
#include <set>


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/14660
 *
 * The router tool takes the track width from the start item until HasPlacedAnything() says that
 * something is fixed.  A rejected click must not count as fixed, or the next layer switch loses the
 * width.  A fixed diff pair must count, as fixing it can delete the start item.
 *
 * The board has a via at (100, 100) with a 1 mm F.Cu stub, in a netclass with 0.3 mm tracks, a
 * track of another net on F.Cu at x = 103 and a diff pair with tracks on F.Cu from x = 90 to 96.
 */
struct PNS_START_ITEM_WIDTH_FIXTURE
{
    PNS_START_ITEM_WIDTH_FIXTURE() :
            m_routingSettings( nullptr, "" )
    {
        KI_TEST::LoadBoard( m_settingsManager, "issue14660/issue14660", m_board );
        BOOST_REQUIRE( m_board );
        m_board->GetDesignSettings().m_UseConnectedTrackWidth = true;

        m_iface.SetBoard( m_board.get() );
        m_router.SetInterface( &m_iface );
        m_router.ClearWorld();
        m_router.SyncWorld();
        m_router.LoadSettings( &m_routingSettings );

        m_front = m_iface.GetPNSLayerFromBoardLayer( F_Cu );
        m_back = m_iface.GetPNSLayerFromBoardLayer( B_Cu );
    }

    static VECTOR2I Mm( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    }

    PNS::ITEM* FindItem( const wxString& aNet, KICAD_T aType, const VECTOR2I& aPos )
    {
        for( PCB_TRACK* track : m_board->Tracks() )
        {
            if( track->Type() == aType && track->GetNetname() == aNet && track->HitTest( aPos ) )
                return m_router.GetWorld()->FindItemByParent( track );
        }

        return nullptr;
    }

    PNS::ITEM* FindPad( const wxString& aReference )
    {
        FOOTPRINT* footprint = m_board->FindFootprintByReference( aReference );
        BOOST_REQUIRE( footprint );
        return m_router.GetWorld()->FindItemByParent( footprint->Pads().front() );
    }

    void ImportSizes( PNS::ITEM* aStartItem, int aLayer, const VECTOR2I& aPos )
    {
        PNS::SIZES_SETTINGS sizes( m_router.Sizes() );
        BOOST_REQUIRE( m_iface.ImportSizes( sizes, aStartItem, aLayer, nullptr, aPos ) );
        m_router.UpdateSizes( sizes );
    }

    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    PNS::ROUTING_SETTINGS  m_routingSettings;
    PNS_KICAD_IFACE_BASE   m_iface;
    PNS::ROUTER            m_router;
    int                    m_front;
    int                    m_back;
};


BOOST_FIXTURE_TEST_CASE( RejectedClickKeepsConnectedTrackWidth, PNS_START_ITEM_WIDTH_FIXTURE )
{
    const VECTOR2I start = Mm( 100, 100 );
    const VECTOR2I end = Mm( 106.5, 93.5 );
    PNS::ITEM*     via = FindItem( wxT( "N" ), PCB_VIA_T, start );
    BOOST_REQUIRE( via );

    m_router.SetMode( PNS::PNS_MODE_ROUTE_SINGLE );
    m_router.Settings().SetMode( PNS::RM_MarkObstacles );
    ImportSizes( via, m_front, start );
    BOOST_REQUIRE( m_router.StartRouting( start, via, m_front ) );

    // Empty route
    BOOST_CHECK( !m_router.FixRoute( start, nullptr, false, false ) );
    BOOST_CHECK( !m_router.Placer()->HasPlacedAnything() );

    // Collision with the other net's track
    m_router.Move( end, nullptr );
    BOOST_CHECK( !m_router.FixRoute( end, nullptr, false, false ) );
    BOOST_CHECK( !m_router.Placer()->HasPlacedAnything() );

    BOOST_REQUIRE( m_router.SwitchLayer( m_back ) );
    ImportSizes( via, m_back, start );
    m_router.Move( end, nullptr );
    BOOST_CHECK( !m_router.FixRoute( end, nullptr, false, false ) );
    BOOST_CHECK( m_router.Placer()->HasPlacedAnything() );

    m_router.CommitRouting();

    std::set<PNS::ITEM*> items;
    m_router.GetWorld()->AllItemsInNet( via->Net(), items, PNS::ITEM::SEGMENT_T );

    int backTracks = 0;

    for( PNS::ITEM* item : items )
    {
        if( item->Layer() == m_back )
        {
            backTracks++;
            BOOST_CHECK_EQUAL( static_cast<PNS::SEGMENT*>( item )->Width(), pcbIUScale.mmToIU( 1 ) );
        }
    }

    BOOST_CHECK_GT( backTracks, 0 );
}


BOOST_FIXTURE_TEST_CASE( FixedDiffPairCountsAsPlaced, PNS_START_ITEM_WIDTH_FIXTURE )
{
    const VECTOR2I start = Mm( 93, 105.7 );
    const VECTOR2I end = Mm( 95.5, 102 );
    PNS::ITEM*     track = FindItem( wxT( "D_P" ), PCB_TRACE_T, start );
    BOOST_REQUIRE( track );

    m_router.SetMode( PNS::PNS_MODE_ROUTE_DIFF_PAIR );
    ImportSizes( track, m_front, start );
    BOOST_REQUIRE_MESSAGE( m_router.StartRouting( start, track, m_front ), m_router.FailureReason() );
    BOOST_CHECK( !m_router.Placer()->HasPlacedAnything() );

    BOOST_REQUIRE( m_router.Move( end, nullptr ) );
    BOOST_CHECK( !m_router.FixRoute( end, nullptr, false, false ) );

    // Starting in the middle split the start track, which is gone now
    BOOST_CHECK( m_router.Placer()->HasPlacedAnything() );

    m_router.StopRouting();
}


/**
 * Seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/21230
 *
 * A diff pair started on a pad takes the width of the track connected there, like a single track.
 */
BOOST_FIXTURE_TEST_CASE( DiffPairFromPadTakesConnectedTrackWidth, PNS_START_ITEM_WIDTH_FIXTURE )
{
    const VECTOR2I start = Mm( 100, 105 );
    const VECTOR2I end = Mm( 115, 106 );
    PNS::ITEM*     pad = FindPad( wxT( "AP" ) );
    BOOST_REQUIRE( pad );

    m_router.SetMode( PNS::PNS_MODE_ROUTE_DIFF_PAIR );
    ImportSizes( pad, m_front, start );
    BOOST_CHECK_EQUAL( m_router.Sizes().DiffPairWidth(), pcbIUScale.mmToIU( 0.4 ) );
    BOOST_CHECK_EQUAL( m_router.Sizes().GetDiffPairWidthSource(), _( "existing track" ) );

    // No tracks to take the gap from at the pad itself
    BOOST_CHECK_EQUAL( m_router.Sizes().DiffPairGap(), pcbIUScale.mmToIU( 0.25 ) );

    BOOST_REQUIRE_MESSAGE( m_router.StartRouting( start, pad, m_front ), m_router.FailureReason() );
    BOOST_REQUIRE( m_router.Move( end, nullptr ) );
    m_router.FixRoute( end, nullptr, false, false );
    m_router.CommitRouting();

    std::set<PNS::ITEM*> items;
    m_router.GetWorld()->AllItemsInNet( pad->Net(), items, PNS::ITEM::SEGMENT_T );

    int newTracks = 0;

    for( PNS::ITEM* item : items )
    {
        if( std::max( item->Anchor( 0 ).x, item->Anchor( 1 ).x ) > start.x )
        {
            newTracks++;
            BOOST_CHECK_EQUAL( static_cast<PNS::SEGMENT*>( item )->Width(), pcbIUScale.mmToIU( 0.4 ) );
        }
    }

    BOOST_CHECK_GT( newTracks, 0 );

    // Without a connected track the net class counts
    PNS::ITEM* emptyPad = FindPad( wxT( "BP" ) );
    BOOST_REQUIRE( emptyPad );
    ImportSizes( emptyPad, m_front, Mm( 130, 105 ) );
    BOOST_CHECK_EQUAL( m_router.Sizes().DiffPairWidth(), pcbIUScale.mmToIU( 0.2 ) );
}


/**
 * Seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/21230
 *
 * The width of the start track counts even if no coupled track is found to take the gap from.
 */
BOOST_FIXTURE_TEST_CASE( DiffPairFromUncoupledTrackTakesItsWidth, PNS_START_ITEM_WIDTH_FIXTURE )
{
    // Tracks of different widths are not taken for a pair
    for( PCB_TRACK* track : m_board->Tracks() )
    {
        if( track->GetNetname() == wxT( "D_N" ) )
            track->SetWidth( pcbIUScale.mmToIU( 0.3 ) );
    }

    m_router.ClearWorld();
    m_router.SyncWorld();

    const VECTOR2I start = Mm( 90, 105.7 );
    PNS::ITEM*     track = FindItem( wxT( "D_P" ), PCB_TRACE_T, start );
    BOOST_REQUIRE( track );

    ImportSizes( track, m_front, start );
    BOOST_CHECK_EQUAL( m_router.Sizes().DiffPairWidth(), pcbIUScale.mmToIU( 0.4 ) );
    BOOST_CHECK_EQUAL( m_router.Sizes().DiffPairGap(), pcbIUScale.mmToIU( 0.25 ) );
}
