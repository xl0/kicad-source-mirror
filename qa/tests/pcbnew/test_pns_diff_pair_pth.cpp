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
#include <netclass.h>
#include <netinfo.h>
#include <pad.h>
#include <project/net_settings.h>

#include <drc/drc_engine.h>
#include <router/pns_diff_pair_placer.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_node.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_sizes_settings.h>

#include <memory>


/**
 * A pair starts in the second row of a connector and has to leave between two pads of the first row, without turning
 * back in front of a pad and without being torn apart around it.  This goes for both postures.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26122
 */
BOOST_AUTO_TEST_CASE( DiffPairLeavesPadsBetweenOtherPads )
{
    auto mm = []( double aX, double aY )
    {
        return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
    };

    BOARD board;

    for( const wxString& name : { wxS( "D_P" ), wxS( "D_N" ) } )
        board.Add( new NETINFO_ITEM( &board, name ) );

    BOARD_DESIGN_SETTINGS& bds = board.GetDesignSettings();
    bds.m_NetSettings->GetDefaultNetclass()->SetClearance( pcbIUScale.mmToIU( 0.1 ) );
    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &board, &bds );
    bds.m_DRCEngine->InitEngine( wxFileName() );

    FOOTPRINT* connector = new FOOTPRINT( &board );
    board.Add( connector );

    // Pads 1, 3, 5.. at the left, 2, 4, 6.. at the right, half a pitch lower
    for( int i = 0; i < 10; i++ )
    {
        PAD* pad = new PAD( connector );
        pad->SetNumber( wxString::Format( wxS( "%d" ), i + 1 ) );
        pad->SetAttribute( PAD_ATTRIB::PTH );
        pad->SetLayerSet( PAD::PTHMask() );
        pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::CIRCLE );
        pad->SetSize( PADSTACK::ALL_LAYERS, mm( 1.6, 1.6 ) );
        pad->SetDrillSize( mm( 1.0, 1.0 ) );
        pad->SetPosition( mm( i % 2 * 2.54, i * 1.27 ) );
        connector->Add( pad );
    }

    PAD* padP = connector->FindPadByNumber( "4" );
    PAD* padN = connector->FindPadByNumber( "6" );
    padP->SetNet( board.FindNet( wxS( "D_P" ) ) );
    padN->SetNet( board.FindNet( wxS( "D_N" ) ) );

    PNS::ROUTER           router;
    PNS_KICAD_IFACE_BASE  iface;
    PNS::ROUTING_SETTINGS settings( nullptr, "" );

    iface.SetBoard( &board );
    router.SetInterface( &iface );
    router.LoadSettings( &settings );
    router.SyncWorld();
    router.SetMode( PNS::PNS_MODE_ROUTE_DIFF_PAIR );

    PNS::SIZES_SETTINGS sizes( router.Sizes() );
    sizes.SetDiffPairWidth( pcbIUScale.mmToIU( 0.2 ) );
    sizes.SetDiffPairGap( pcbIUScale.mmToIU( 0.25 ) );
    router.UpdateSizes( sizes );

    PNS::ITEM* startItem = router.GetWorld()->FindItemByParent( padP );
    BOOST_REQUIRE( startItem );

    auto collides = []( PNS::DIFF_PAIR_PLACER* aPlacer, PNS::LINE& aLine )
    {
        return aPlacer->CurrentNode( false )->CheckColliding( &aLine ).has_value();
    };

    const int sharpAngles = DIRECTION_45::ANG_ACUTE | DIRECTION_45::ANG_RIGHT | DIRECTION_45::ANG_HALF_FULL;

    for( PNS::PNS_MODE mode : { PNS::RM_Walkaround, PNS::RM_Shove } )
    {
        settings.SetMode( mode );

        for( const VECTOR2I& cursor : { mm( -8, -2 ), mm( -3, 2 ) } )
        {
            BOOST_REQUIRE( router.StartRouting( padP->GetPosition(), startItem, 0 ) );

            auto*            placer = static_cast<PNS::DIFF_PAIR_PLACER*>( router.Placer() );
            SHAPE_LINE_CHAIN previous;

            for( bool flipped : { false, true } )
            {
                BOOST_TEST_CONTEXT( "mode " << mode << ", cursor at " << cursor.Format() << ", flipped " << flipped )
                {
                    if( flipped )
                        router.FlipPosture();

                    BOOST_CHECK( router.Move( cursor, nullptr ) );

                    PNS::DIFF_PAIR trace = placer->CurrentTrace();
                    BOOST_REQUIRE( trace.CP().SegmentCount() && trace.CN().SegmentCount() );

                    BOOST_CHECK( !collides( placer, trace.PLine() ) );
                    BOOST_CHECK( !collides( placer, trace.NLine() ) );
                    BOOST_CHECK_EQUAL( trace.PLine().CountCorners( sharpAngles ), 0 );
                    BOOST_CHECK_EQUAL( trace.NLine().CountCorners( sharpAngles ), 0 );

                    // Apart only near the pads they start from
                    BOOST_CHECK_LT( trace.TotalLength() - trace.CoupledLength(), pcbIUScale.mmToIU( 4 ) );

                    BOOST_CHECK( !trace.CP().CompareGeometry( previous ) );
                    previous = trace.CP();
                }
            }

            router.StopRouting();
        }
    }
}
