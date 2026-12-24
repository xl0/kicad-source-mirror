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
#include <footprint.h>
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
 * The path ends at and continues through only what is connected to the track on some layer, whichever of the
 * connected tracks it starts from.  Everything here is on one net and at y = 0.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25497
 */
BOOST_AUTO_TEST_CASE( TuningPathStaysOnConnectedLayers )
{
    struct PAD_DEF
    {
        wxString ref;
        LSET     layers;
        int      x;
    };

    struct VIA_DEF
    {
        PCB_LAYER_ID top;
        PCB_LAYER_ID bottom;
        int          x;
    };

    struct TRACK_DEF
    {
        PCB_LAYER_ID       layer;
        int                start;
        int                end;
        std::set<wxString> terminals; ///< Pads at the ends of the path that starts from this track
        int                length;    ///< Length of the tracks of that path
    };

    struct CASE
    {
        std::string            name;
        std::vector<PAD_DEF>   pads;
        std::vector<VIA_DEF>   vias;
        std::vector<TRACK_DEF> tracks;
    };

    const int      MM = pcbIUScale.mmToIU( 1 );
    const LSET     front( { F_Cu } );
    const LSET     back( { B_Cu } );
    const wxString none;

    const std::vector<CASE> cases = {
        { "track ends over a pad of another layer",
          { { "U1", front, 0 }, { "U2", back, 10 }, { "U3", back, 14 } },
          {},
          { { F_Cu, 0, 10, { "U1", none }, 10 }, { B_Cu, 10, 14, { "U2", "U3" }, 4 } } },
        { "tracks joined by a via in the pad",
          { { "U1", front, 0 }, { "U2", back, 10 }, { "U3", back, 14 } },
          { { F_Cu, B_Cu, 10 } },
          { { F_Cu, 0, 10, { "U1", "U3" }, 14 }, { B_Cu, 10, 14, { "U1", "U3" }, 14 } } },
        { "tracks joined by a through-hole pad",
          { { "U1", front, 0 }, { "U2", front | back, 10 }, { "U3", back, 14 } },
          {},
          { { F_Cu, 0, 10, { "U1", "U3" }, 14 }, { B_Cu, 10, 14, { "U1", "U3" }, 14 } } },
        { "track passes over a pad of another layer",
          { { "U1", front, 0 }, { "U2", back, 10 } },
          { { F_Cu, B_Cu, 15 } },
          { { F_Cu, 0, 15, { "U1", "U2" }, 20 }, { B_Cu, 15, 10, { "U1", "U2" }, 20 } } },
        { "track ends over a via of other layers",
          { { "U1", front, 0 }, { "U3", back, 14 } },
          { { In1_Cu, B_Cu, 10 } },
          { { F_Cu, 0, 10, { "U1", none }, 10 }, { B_Cu, 10, 14, { none, "U3" }, 4 } } },
        { "pads reached through stacked vias, added in either order",
          { { "U1", front, 0 }, { "U2", front, 10 } },
          { { F_Cu, In1_Cu, 0 }, { In1_Cu, In2_Cu, 0 }, { In1_Cu, In2_Cu, 10 }, { F_Cu, In1_Cu, 10 } },
          { { In2_Cu, 0, 10, { "U1", "U2" }, 10 } } },
    };

    for( const CASE& testCase : cases )
    {
        BOARD board;
        board.SetCopperLayerCount( 4 );

        NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "NET" ), 1 );
        board.Add( net );

        for( const PAD_DEF& def : testCase.pads )
        {
            FOOTPRINT* footprint = new FOOTPRINT( &board );
            footprint->SetReference( def.ref );
            board.Add( footprint );

            PAD* pad = new PAD( footprint );
            pad->SetAttribute( def.layers.count() > 1 ? PAD_ATTRIB::PTH : PAD_ATTRIB::SMD );
            pad->SetLayerSet( def.layers );
            pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( MM, MM ) );
            pad->SetPosition( VECTOR2I( def.x * MM, 0 ) );
            pad->SetNet( net );
            footprint->Add( pad );
        }

        for( const VIA_DEF& def : testCase.vias )
        {
            PCB_VIA* via = new PCB_VIA( &board );
            via->SetViaType( def.top == F_Cu && def.bottom == B_Cu ? VIATYPE::THROUGH : VIATYPE::BLIND );
            via->SetLayerPair( def.top, def.bottom );
            via->SetPosition( VECTOR2I( def.x * MM, 0 ) );
            via->SetWidth( PADSTACK::ALL_LAYERS, MM / 2 );
            via->SetDrill( MM / 4 );
            via->SetNet( net );
            board.Add( via );
        }

        std::map<PCB_TRACK*, const TRACK_DEF*> starts;

        for( const TRACK_DEF& def : testCase.tracks )
        {
            PCB_TRACK* track = new PCB_TRACK( &board );
            track->SetStart( VECTOR2I( def.start * MM, 0 ) );
            track->SetEnd( VECTOR2I( def.end * MM, 0 ) );
            track->SetWidth( MM / 5 );
            track->SetLayer( def.layer );
            track->SetNet( net );
            board.Add( track );
            starts[track] = &def;
        }

        board.BuildConnectivity();

        PNS::ROUTER          router;
        PNS_KICAD_IFACE_BASE iface;
        iface.SetBoard( &board );
        router.SetInterface( &iface );
        router.ClearWorld();
        router.SyncWorld();

        for( const auto& [track, def] : starts )
        {
            BOOST_TEST_CONTEXT( testCase.name << ", from the track on layer " << track->GetLayer() )
            {
                PNS::TOPOLOGY topo( router.GetWorld() );
                PNS::SOLID*   startPad = nullptr;
                PNS::SOLID*   endPad = nullptr;

                const PNS::ITEM_SET path = topo.AssembleTuningPath(
                        &iface, router.GetWorld()->FindItemByParent( track ), &startPad, &endPad );

                const std::set<wxString> terminals = { refOfSolid( startPad ), refOfSolid( endPad ) };

                BOOST_CHECK( terminals == def->terminals );

                int64_t length = 0;

                for( const PNS::ITEM* item : path.CItems() )
                {
                    if( item->Kind() == PNS::ITEM::LINE_T )
                        length += static_cast<const PNS::LINE*>( item )->CLine().Length();
                }

                BOOST_CHECK_EQUAL( length, int64_t( def->length ) * MM );
            }
        }
    }
}
