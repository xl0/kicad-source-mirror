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
 * @file test_pns_tuning_path_through_pad.cpp
 *
 * Length tuning must follow a single net all the way between its terminal pads, even when the
 * trace routes through an in-line pad (e.g. a series / strapping resistor) mid-net.  The fixture
 * is one net (Net-(R1-Pad2)) routed TP1 -- TP2.pad -- R1.pad2, where TP2's pad sits on the path.
 * AssembleTuningPath used to treat any pad as a hard terminal, so it stopped at TP2 and reported
 * only part of the net.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <footprint.h>
#include <length_delay_calculation/length_delay_calculation.h>
#include <pad.h>
#include <pcb_track.h>
#include <settings/settings_manager.h>

#include <router/pns_router.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_topology.h>
#include <router/pns_item.h>
#include <router/pns_itemset.h>
#include <router/pns_line.h>
#include <router/pns_solid.h>

#include <set>


struct TUNING_PATH_FIXTURE
{
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
};


static wxString refOfSolid( PNS::SOLID* aSolid )
{
    if( !aSolid || !aSolid->Parent() || aSolid->Parent()->Type() != PCB_PAD_T )
        return wxEmptyString;

    return static_cast<PAD*>( aSolid->Parent() )->GetParentFootprint()->GetReference();
}


BOOST_FIXTURE_TEST_CASE( TuningPathWalksThroughInlinePad, TUNING_PATH_FIXTURE )
{
    KI_TEST::LoadBoard( m_settingsManager, "tuning_path_through_pad", m_board );

    NETINFO_ITEM* net = m_board->FindNet( "Net-(R1-Pad2)" );
    BOOST_REQUIRE( net );

    // The in-line resistor pad that the trace routes through.
    PAD* inlinePad = m_board->FindFootprintByReference( "R1" )->FindPadByNumber( "2" );
    BOOST_REQUIRE( inlinePad );

    // Reference: the whole-net copper length, as the Net Inspector reports it, plus a start
    // segment anchored on the resistor pad so the walk must cross TP2 to reach TP1.
    int64_t    fullNetLength = 0;
    PCB_TRACK* startTrack = nullptr;

    for( PCB_TRACK* t : m_board->Tracks() )
    {
        if( t->GetNetCode() != net->GetNetCode() )
            continue;

        fullNetLength += t->GetLength();

        if( !startTrack && ( t->GetStart() == inlinePad->GetPosition() || t->GetEnd() == inlinePad->GetPosition() ) )
            startTrack = t;
    }

    BOOST_REQUIRE( startTrack );
    BOOST_REQUIRE_GT( fullNetLength, 0 );

    // Build a PNS world from the board the same way the router does.
    PNS::ROUTER          router;
    PNS_KICAD_IFACE_BASE iface;
    iface.SetBoard( m_board.get() );
    router.SetInterface( &iface );
    router.ClearWorld();
    router.SyncWorld();

    PNS::ITEM* startItem = router.GetWorld()->FindItemByParent( startTrack );
    BOOST_REQUIRE( startItem );

    PNS::TOPOLOGY topo( router.GetWorld() );
    PNS::SOLID*   startPad = nullptr;
    PNS::SOLID*   endPad = nullptr;

    const PNS::ITEM_SET path = topo.AssembleTuningPath( &iface, startItem, &startPad, &endPad );

    std::set<wxString> terminals = { refOfSolid( startPad ), refOfSolid( endPad ) };

    BOOST_TEST_MESSAGE( "terminal pads: " + refOfSolid( startPad ) + " / " + refOfSolid( endPad ) );

    // The path must terminate on the real net ends (TP1 and R1), never on the in-line pad TP2.
    BOOST_CHECK( terminals.count( "TP1" ) );
    BOOST_CHECK( terminals.count( "R1" ) );
    BOOST_CHECK( !terminals.count( "TP2" ) );

    // ... and it must cover (nearly) the whole net, not just one side of TP2.
    int64_t pathLength = 0;

    for( int i = 0; i < path.Size(); i++ )
    {
        if( path[i]->Kind() == PNS::ITEM::LINE_T )
            pathLength += static_cast<const PNS::LINE*>( path[i] )->CLine().Length();
    }

    BOOST_TEST_MESSAGE( wxString::Format( "tuned path = %lld nm, full net = %lld nm", pathLength, fullNetLength ) );

    BOOST_CHECK_GT( pathLength, fullNetLength * 9 / 10 );
}


/**
 * A track of 2.2 mm on F.Cu runs from the centre of a pad on F.Cu to a point over a pad on B.Cu,
 * all on one net.  The pad on B.Cu is an end of the path only if a via connects it to the track.
 * https://gitlab.com/kicad/code/kicad/-/issues/25497
 */
BOOST_AUTO_TEST_CASE( TuningPathIgnoresPadOnOtherLayer )
{
    for( bool withVia : { false, true } )
    {
        BOOST_TEST_CONTEXT( ( withVia ? "with via" : "without via" ) )
        {
            BOARD board;
            board.SetCopperLayerCount( 2 );
            board.GetDesignSettings().m_UseHeightForLengthCalcs = true;

            NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "NET" ), 1 );
            board.Add( net );

            const VECTOR2I trackStart( 0, 0 );
            const VECTOR2I trackEnd( pcbIUScale.mmToIU( 2.2 ), 0 );

            auto addPad =
                    [&]( const wxString& aRef, PCB_LAYER_ID aLayer, const VECTOR2I& aPos )
                    {
                        FOOTPRINT* footprint = new FOOTPRINT( &board );
                        footprint->SetReference( aRef );
                        board.Add( footprint );

                        PAD* pad = new PAD( footprint );
                        pad->SetAttribute( PAD_ATTRIB::SMD );
                        pad->SetLayerSet( LSET( { aLayer } ) );
                        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
                        pad->SetSize( PADSTACK::ALL_LAYERS,
                                      VECTOR2I( pcbIUScale.mmToIU( 1.95 ), pcbIUScale.mmToIU( 0.6 ) ) );
                        pad->SetPosition( aPos );
                        pad->SetNet( net );
                        footprint->Add( pad );
                    };

            addPad( wxT( "U1" ), F_Cu, trackStart );
            addPad( wxT( "U2" ), B_Cu, VECTOR2I( pcbIUScale.mmToIU( 3.1 ), 0 ) );

            PCB_TRACK* track = new PCB_TRACK( &board );
            track->SetStart( trackStart );
            track->SetEnd( trackEnd );
            track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
            track->SetLayer( F_Cu );
            track->SetNet( net );
            board.Add( track );

            if( withVia )
            {
                PCB_VIA* via = new PCB_VIA( &board );
                via->SetPosition( trackEnd );
                via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.5 ) );
                via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
                via->SetNet( net );
                board.Add( via );
            }

            board.BuildConnectivity();

            PNS::ROUTER          router;
            PNS_KICAD_IFACE_BASE iface;
            iface.SetBoard( &board );
            router.SetInterface( &iface );
            router.ClearWorld();
            router.SyncWorld();

            PNS::ITEM* startItem = router.GetWorld()->FindItemByParent( track );
            BOOST_REQUIRE( startItem );

            PNS::TOPOLOGY topo( router.GetWorld() );
            PNS::SOLID*   startPad = nullptr;
            PNS::SOLID*   endPad = nullptr;

            const PNS::ITEM_SET path = topo.AssembleTuningPath( &iface, startItem, &startPad, &endPad );

            const std::set<wxString> terminals = { refOfSolid( startPad ), refOfSolid( endPad ) };

            BOOST_CHECK( terminals.contains( wxT( "U1" ) ) );
            BOOST_CHECK_EQUAL( terminals.contains( wxT( "U2" ) ), withVia );

            const int viaHeight = board.GetLengthCalculation()->StackupHeight( F_Cu, B_Cu );
            BOOST_REQUIRE_GT( viaHeight, 0 );

            BOOST_CHECK_EQUAL( iface.CalculateRoutedPathLength( path, startPad, endPad, nullptr ),
                               track->GetLength() + ( withVia ? viaHeight : 0 ) );
        }
    }
}


/**
 * A track of 10 mm on In2.Cu runs between two pads on F.Cu, with vias in both pads.  The pads are the
 * ends of the path if the vias at each pad together reach from In2.Cu to F.Cu, in whatever order they
 * were added.
 * https://gitlab.com/kicad/code/kicad/-/issues/25497
 */
BOOST_AUTO_TEST_CASE( TuningPathReachesPadThroughStackedVias )
{
    struct CASE
    {
        std::string                                        name;
        std::vector<std::pair<PCB_LAYER_ID, PCB_LAYER_ID>> vias;
        bool                                               connected;
    };

    const std::vector<CASE> cases = {
        { "single via", { { F_Cu, In2_Cu } }, true },
        { "stacked, outer via first", { { F_Cu, In1_Cu }, { In1_Cu, In2_Cu } }, true },
        { "stacked, inner via first", { { In1_Cu, In2_Cu }, { F_Cu, In1_Cu } }, true },
        { "stack does not reach the pad", { { In1_Cu, In2_Cu }, { In2_Cu, In3_Cu } }, false },
        { "stack does not reach the track", { { F_Cu, In1_Cu }, { In3_Cu, In4_Cu } }, false },
    };

    for( const CASE& testCase : cases )
    {
        BOOST_TEST_CONTEXT( testCase.name )
        {
            BOARD board;
            board.SetCopperLayerCount( 6 );
            board.GetDesignSettings().m_UseHeightForLengthCalcs = true;

            NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "NET" ), 1 );
            board.Add( net );

            const VECTOR2I trackStart( 0, 0 );
            const VECTOR2I trackEnd( pcbIUScale.mmToIU( 10 ), 0 );

            auto addPadWithVias =
                    [&]( const wxString& aRef, const VECTOR2I& aPos )
                    {
                        FOOTPRINT* footprint = new FOOTPRINT( &board );
                        footprint->SetReference( aRef );
                        board.Add( footprint );

                        PAD* pad = new PAD( footprint );
                        pad->SetAttribute( PAD_ATTRIB::SMD );
                        pad->SetLayerSet( LSET( { F_Cu } ) );
                        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
                        pad->SetSize( PADSTACK::ALL_LAYERS,
                                      VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                        pad->SetPosition( aPos );
                        pad->SetNet( net );
                        footprint->Add( pad );

                        for( const auto& [top, bottom] : testCase.vias )
                        {
                            PCB_VIA* via = new PCB_VIA( &board );
                            via->SetViaType( VIATYPE::MICROVIA );
                            via->SetLayerPair( top, bottom );
                            via->SetPosition( aPos );
                            via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.3 ) );
                            via->SetDrill( pcbIUScale.mmToIU( 0.1 ) );
                            via->SetNet( net );
                            board.Add( via );
                        }
                    };

            addPadWithVias( wxT( "U1" ), trackStart );
            addPadWithVias( wxT( "U2" ), trackEnd );

            PCB_TRACK* track = new PCB_TRACK( &board );
            track->SetStart( trackStart );
            track->SetEnd( trackEnd );
            track->SetWidth( pcbIUScale.mmToIU( 0.1 ) );
            track->SetLayer( In2_Cu );
            track->SetNet( net );
            board.Add( track );

            board.BuildConnectivity();

            PNS::ROUTER          router;
            PNS_KICAD_IFACE_BASE iface;
            iface.SetBoard( &board );
            router.SetInterface( &iface );
            router.ClearWorld();
            router.SyncWorld();

            PNS::ITEM* startItem = router.GetWorld()->FindItemByParent( track );
            BOOST_REQUIRE( startItem );

            PNS::TOPOLOGY topo( router.GetWorld() );
            PNS::SOLID*   startPad = nullptr;
            PNS::SOLID*   endPad = nullptr;

            const PNS::ITEM_SET path = topo.AssembleTuningPath( &iface, startItem, &startPad, &endPad );

            const std::set<wxString> terminals = { refOfSolid( startPad ), refOfSolid( endPad ) };

            BOOST_CHECK_EQUAL( terminals.contains( wxT( "U1" ) ), testCase.connected );
            BOOST_CHECK_EQUAL( terminals.contains( wxT( "U2" ) ), testCase.connected );

            const int viaHeight = board.GetLengthCalculation()->StackupHeight( F_Cu, In2_Cu );
            BOOST_REQUIRE_GT( viaHeight, 0 );

            BOOST_CHECK_EQUAL( iface.CalculateRoutedPathLength( path, startPad, endPad, nullptr ),
                               track->GetLength() + ( testCase.connected ? 2 * viaHeight : 0 ) );
        }
    }
}


/**
 * The walk continues through pads and vias to the tracks that are connected to them on some layer, and to
 * no others.  The result must fit the connected tracks, whichever of them the walk starts from.
 * https://gitlab.com/kicad/code/kicad/-/issues/25497
 */
BOOST_AUTO_TEST_CASE( TuningPathContinuesOnlyToConnectedTracks )
{
    struct PAD_DEF
    {
        wxString ref;
        LSET     layers;
        double   x;
    };

    struct VIA_DEF
    {
        PCB_LAYER_ID top;
        PCB_LAYER_ID bottom;
        double       x;
    };

    struct TRACK_DEF
    {
        PCB_LAYER_ID        layer;
        std::vector<double> xs;        ///< Corners, all at y = 0
        std::set<wxString>  terminals; ///< Pads at the ends of the path that starts from this track
        double              length;    ///< Length of the tracks of that path in mm
    };

    struct CASE
    {
        std::string            name;
        std::vector<PAD_DEF>   pads;
        std::vector<VIA_DEF>   vias;
        std::vector<TRACK_DEF> tracks;

        /// Layer changes of the path; their heights add to its length
        std::vector<std::pair<PCB_LAYER_ID, PCB_LAYER_ID>> layerChanges;
    };

    const LSET     front( { F_Cu } );
    const LSET     back( { B_Cu } );
    const LSET     both( { F_Cu, B_Cu } );
    const wxString none;

    const std::vector<CASE> cases = {
        { "track passes over a pad of another layer",
          { { "U1", front, 0 }, { "U2", back, 10 } },
          { { F_Cu, B_Cu, 15 } },
          { { F_Cu, { 0, 1, 15 }, { "U1", "U2" }, 20 }, { B_Cu, { 15, 10 }, { "U1", "U2" }, 20 } },
          { { F_Cu, B_Cu } } },
        { "track ends over a pad of another layer",
          { { "U1", front, 0 }, { "U2", back, 10 }, { "U3", back, 14 } },
          {},
          { { F_Cu, { 0, 10 }, { "U1", none }, 10 }, { B_Cu, { 10, 14 }, { "U2", "U3" }, 4 } },
          {} },
        { "tracks joined by a via in the pad",
          { { "U1", front, 0 }, { "U2", back, 10 }, { "U3", back, 14 } },
          { { F_Cu, B_Cu, 10 } },
          { { F_Cu, { 0, 10 }, { "U1", "U3" }, 14 }, { B_Cu, { 10, 14 }, { "U1", "U3" }, 14 } },
          { { F_Cu, B_Cu } } },
        { "tracks joined by a via in the pad, one ends beside the centre",
          { { "U1", front, 0 }, { "U2", back, 10 }, { "U3", back, 14 } },
          { { F_Cu, B_Cu, 10 } },
          { { F_Cu, { 0, 10 }, { "U1", "U3" }, 14 }, { B_Cu, { 10.2, 14 }, { "U1", "U3" }, 14 } },
          { { F_Cu, B_Cu } } },
        { "tracks joined by stacked vias in the pad",
          { { "U1", front, 0 }, { "U2", front, 10 }, { "U3", back, 20 } },
          { { F_Cu, In1_Cu, 10 }, { In1_Cu, In2_Cu, 10 }, { In2_Cu, B_Cu, 14 } },
          { { F_Cu, { 0, 10 }, { "U1", "U3" }, 20 },
            { In2_Cu, { 10, 14 }, { "U1", "U3" }, 20 },
            { B_Cu, { 14, 20 }, { "U1", "U3" }, 20 } },
          { { F_Cu, In2_Cu }, { In2_Cu, B_Cu } } },
        { "via beside the centre of an in-line pad",
          { { "U1", front, 0 }, { "U2", back, 10 }, { "U3", back, 14 } },
          { { F_Cu, B_Cu, 9.6 } },
          { { F_Cu, { 0, 9.6 }, { "U1", "U3" }, 14 },
            { B_Cu, { 9.6, 10 }, { "U1", "U3" }, 14 },
            { B_Cu, { 10, 14 }, { "U1", "U3" }, 14 } },
          { { F_Cu, B_Cu } } },
        { "via beside the centre of the last pad",
          { { "U1", front, 0 }, { "U2", back, 10 } },
          { { F_Cu, B_Cu, 9.6 } },
          { { F_Cu, { 0, 9.6 }, { "U1", "U2" }, 10 }, { B_Cu, { 9.6, 10 }, { "U1", "U2" }, 10 } },
          { { F_Cu, B_Cu } } },
        { "short stub in an in-line pad",
          { { "U1", front, 0 }, { "U2", front, 10 }, { "U3", front, 18 } },
          {},
          { { F_Cu, { 0, 10 }, { "U1", "U3" }, 18 },
            { F_Cu, { 10, 10.05 }, { "U1", "U3" }, 18.05 },
            { F_Cu, { 10, 18 }, { "U1", "U3" }, 18 } },
          {} },
        { "tracks joined by a through-hole pad",
          { { "U1", front, 0 }, { "U2", both, 10 }, { "U3", back, 14 } },
          {},
          { { F_Cu, { 0, 10 }, { "U1", "U3" }, 14 }, { B_Cu, { 10, 14 }, { "U1", "U3" }, 14 } },
          {} },
        { "tracks joined by two stacked vias",
          { { "U1", front, 0 }, { "U3", back, 20 } },
          { { F_Cu, In1_Cu, 10 }, { In1_Cu, In2_Cu, 10 }, { In2_Cu, B_Cu, 14 } },
          { { F_Cu, { 0, 10 }, { "U1", "U3" }, 20 },
            { In2_Cu, { 10, 14 }, { "U1", "U3" }, 20 },
            { B_Cu, { 14, 20 }, { "U1", "U3" }, 20 } },
          { { F_Cu, In2_Cu }, { In2_Cu, B_Cu } } },
        { "tracks joined by three stacked vias",
          { { "U1", front, 0 }, { "U3", back, 14 } },
          { { F_Cu, In1_Cu, 10 }, { In1_Cu, In2_Cu, 10 }, { In2_Cu, B_Cu, 10 } },
          { { F_Cu, { 0, 10 }, { "U1", "U3" }, 14 }, { B_Cu, { 10, 14 }, { "U1", "U3" }, 14 } },
          { { F_Cu, B_Cu } } },
        { "track ends over a via of other layers",
          { { "U1", front, 0 }, { "U3", back, 14 } },
          { { In1_Cu, B_Cu, 10 } },
          { { F_Cu, { 0, 10 }, { "U1", none }, 10 }, { B_Cu, { 10, 14 }, { none, "U3" }, 4 } },
          {} },
    };

    for( const CASE& testCase : cases )
    {
        BOARD board;
        board.SetCopperLayerCount( 4 );
        board.GetDesignSettings().m_UseHeightForLengthCalcs = true;

        NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "NET" ), 1 );
        board.Add( net );

        for( const PAD_DEF& def : testCase.pads )
        {
            FOOTPRINT* footprint = new FOOTPRINT( &board );
            footprint->SetReference( def.ref );
            board.Add( footprint );

            PAD* pad = new PAD( footprint );
            pad->SetAttribute( def.layers == both ? PAD_ATTRIB::PTH : PAD_ATTRIB::SMD );
            pad->SetLayerSet( def.layers );
            pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
            pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );

            if( def.layers == both )
                pad->SetDrillSize( VECTOR2I( pcbIUScale.mmToIU( 0.5 ), pcbIUScale.mmToIU( 0.5 ) ) );

            pad->SetPosition( VECTOR2I( pcbIUScale.mmToIU( def.x ), 0 ) );
            pad->SetNet( net );
            footprint->Add( pad );
        }

        for( const VIA_DEF& def : testCase.vias )
        {
            PCB_VIA* via = new PCB_VIA( &board );
            via->SetViaType( def.top == F_Cu && def.bottom == B_Cu ? VIATYPE::THROUGH : VIATYPE::BLIND );
            via->SetLayerPair( def.top, def.bottom );
            via->SetPosition( VECTOR2I( pcbIUScale.mmToIU( def.x ), 0 ) );
            via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 0.5 ) );
            via->SetDrill( pcbIUScale.mmToIU( 0.3 ) );
            via->SetNet( net );
            board.Add( via );
        }

        std::vector<std::pair<PCB_TRACK*, const TRACK_DEF*>> starts;

        for( const TRACK_DEF& def : testCase.tracks )
        {
            for( size_t i = 1; i < def.xs.size(); i++ )
            {
                PCB_TRACK* track = new PCB_TRACK( &board );
                track->SetStart( VECTOR2I( pcbIUScale.mmToIU( def.xs[i - 1] ), 0 ) );
                track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( def.xs[i] ), 0 ) );
                track->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
                track->SetLayer( def.layer );
                track->SetNet( net );
                board.Add( track );
                starts.emplace_back( track, &def );
            }
        }

        board.BuildConnectivity();

        PNS::ROUTER          router;
        PNS_KICAD_IFACE_BASE iface;
        iface.SetBoard( &board );
        router.SetInterface( &iface );
        router.ClearWorld();
        router.SyncWorld();

        int64_t viaHeight = 0;

        for( const auto& [from, to] : testCase.layerChanges )
            viaHeight += board.GetLengthCalculation()->StackupHeight( from, to );

        for( const auto& [track, def] : starts )
        {
            BOOST_TEST_CONTEXT( testCase.name << ", from the track on layer " << track->GetLayer() << " at x = "
                                              << pcbIUScale.IUTomm( track->GetStart().x ) )
            {
                PNS::ITEM* startItem = router.GetWorld()->FindItemByParent( track );
                BOOST_REQUIRE( startItem );

                PNS::TOPOLOGY topo( router.GetWorld() );
                PNS::SOLID*   startPad = nullptr;
                PNS::SOLID*   endPad = nullptr;

                const PNS::ITEM_SET path = topo.AssembleTuningPath( &iface, startItem, &startPad, &endPad );

                const std::set<wxString> terminals = { refOfSolid( startPad ), refOfSolid( endPad ) };

                BOOST_CHECK_EQUAL_COLLECTIONS( terminals.begin(), terminals.end(), def->terminals.begin(),
                                               def->terminals.end() );

                int64_t length = 0;

                for( const PNS::ITEM* item : path.CItems() )
                {
                    if( item->Kind() == PNS::ITEM::LINE_T )
                        length += static_cast<const PNS::LINE*>( item )->CLine().Length();
                }

                BOOST_CHECK_EQUAL( length, pcbIUScale.mmToIU( def->length ) );
                BOOST_CHECK_EQUAL( iface.CalculateRoutedPathLength( path, startPad, endPad, nullptr ),
                                   length + viaHeight );
            }
        }
    }
}
