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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 2 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_track.h>
#include <zone.h>
#include <zone_filler.h>
#include <settings/settings_manager.h>
#include <geometry/shape_poly_set.h>
#include <teardrop/teardrop.h>
#include <tool/tool_manager.h>
#include <trigo.h>
#include <connectivity/connectivity_data.h>

#include <algorithm>

#include <map>
#include <set>
#include <vector>


/**
 * The U2 corner of demos/royalblue54L_feather.  The QFN's 3.6 mm exposed pad is held by the GND
 * pour through thermal spokes so it wants no teardrop, but its centre falls in the thermal gap
 * punched for the via underneath it, where the fill reads as absent.
 */
BOOST_AUTO_TEST_CASE( NoTeardropOnZoneConnectedThermalPad )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "teardrop_qfn_thermal_pad_zone", board );
    KI_TEST::FillZones( board.get() );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT     commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( board.get(), &toolMgr );

    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    PAD* exposedPad = nullptr;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            // The footprint splits the exposed pad into eleven sub-pads all numbered 33.
            if( footprint->GetReference() == wxT( "U2" ) && pad->GetNumber() == wxT( "33" )
                && pad->GetSize( F_Cu ).x > pcbIUScale.mmToIU( 3.0 ) )
            {
                exposedPad = pad;
            }
        }
    }

    BOOST_REQUIRE( exposedPad );

    SHAPE_POLY_SET padPoly;
    int            teardropsOnPad = 0;

    exposedPad->TransformShapeToPolygon( padPoly, F_Cu, 0,
                                         board->GetDesignSettings().m_MaxError, ERROR_INSIDE );

    for( ZONE* zone : board->Zones() )
    {
        if( !zone->IsTeardropArea() || zone->GetFirstLayer() != F_Cu )
            continue;

        SHAPE_POLY_SET overlap = *zone->Outline();
        overlap.BooleanIntersection( padPoly );

        if( !overlap.IsEmpty() )
            teardropsOnPad++;
    }

    BOOST_CHECK_EQUAL( teardropsOnPad, 0 );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25822
 *
 * A track that only grazes a pad or via gets no teardrop, whatever its direction.
 */
BOOST_AUTO_TEST_CASE( NoTeardropOnGrazingTrackAtAnyAngle )
{
    for( double angle : { 0.0, 30.0 } )
    {
        // Distance of the track's centerline from the center of the via
        for( double offset : { 0.0, 0.35 } )
        {
            BOARD    board;
            PCB_VIA* via = new PCB_VIA( &board );
            via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 1 ) );
            via->SetDrill( pcbIUScale.mmToIU( 0.4 ) );
            via->GetTeardropParams().m_Enabled = true;
            board.Add( via );

            VECTOR2I start( 0, pcbIUScale.mmToIU( offset ) );
            VECTOR2I end( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( offset ) );
            RotatePoint( start, EDA_ANGLE( angle, DEGREES_T ) );
            RotatePoint( end, EDA_ANGLE( angle, DEGREES_T ) );

            PCB_TRACK* track = new PCB_TRACK( &board );
            track->SetStart( start );
            track->SetEnd( end );
            track->SetWidth( pcbIUScale.mmToIU( 0.75 ) );
            track->SetLayer( F_Cu );
            board.Add( track );
            board.BuildConnectivity();

            TOOL_MANAGER toolMgr;
            toolMgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

            BOARD_COMMIT     commit( &toolMgr, false, false );
            TEARDROP_MANAGER teardropMgr( &board, &toolMgr );

            teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );
            commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

            // The chords are 1 and 0.71 mm long; one shorter than the track width is a graze
            BOOST_TEST_CONTEXT( angle << " deg, offset " << offset )
            {
                BOOST_CHECK_EQUAL( board.Zones().size(), offset == 0.0 ? 1 : 0 );
            }
        }
    }
}


// A board refilled from no fill must end with the teardrops a refill from its own fill gives
BOOST_AUTO_TEST_CASE( TeardropsIgnorePreviousFill )
{
    // As ZONE_FILLER_TOOL::FillAllZones, which the QA build mocks, or as it was before the prune
    auto fillAll =
            []( BOARD* aBoard, bool aDefer )
            {
                TOOL_MANAGER toolMgr;
                toolMgr.SetEnvironment( aBoard, nullptr, nullptr, nullptr, nullptr );

                KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
                toolMgr.RegisterTool( dummyTool );

                BOARD_COMMIT     commit( dummyTool );
                TEARDROP_MANAGER teardropMgr( aBoard, &toolMgr );

                teardropMgr.SetDeferZoneTest( aDefer );
                teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

                ZONE_FILLER filler( aBoard, &commit );
                BOOST_REQUIRE( filler.Fill( aBoard->Zones() ) );

                teardropMgr.PruneTeardropsInZones( commit );

                commit.Push( wxT( "Fill" ), SKIP_UNDO | SKIP_SET_DIRTY | ZONE_FILL_OP | SKIP_CONNECTIVITY );

                std::set<std::vector<std::pair<int, int>>> teardrops;

                for( ZONE* zone : aBoard->Zones() )
                {
                    if( !zone->IsTeardropArea() || !IsCopperLayer( zone->GetFirstLayer() ) )
                        continue;

                    std::vector<std::pair<int, int>> pts;

                    for( const VECTOR2I& pt : zone->Outline()->COutline( 0 ).CPoints() )
                        pts.emplace_back( pt.x, pt.y );

                    teardrops.insert( pts );
                }

                return teardrops;
            };

    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    // Saved unfilled, so the first refill finds no fill on the exposed pad's pour
    KI_TEST::LoadBoard( settingsManager, "teardrop_qfn_thermal_pad_zone", board );
    auto fromEmpty = fillAll( board.get(), true );

    // A current fill was always judged right, so it is the reference
    KI_TEST::LoadBoard( settingsManager, "teardrop_qfn_thermal_pad_zone", board );
    KI_TEST::FillZones( board.get() );
    auto reference = fillAll( board.get(), false );

    BOOST_CHECK( !reference.empty() );
    BOOST_CHECK_EQUAL( fromEmpty.size(), reference.size() );
    BOOST_CHECK( fromEmpty == reference );
}


// Teardrops of different nets fit around each other, so the result must not follow the order
// the tracks were added in
BOOST_AUTO_TEST_CASE( TeardropsIgnoreTrackOrder )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue11814", board );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    auto rebuild =
            [&]()
            {
                BOARD_COMMIT     commit( &toolMgr, false, false );
                TEARDROP_MANAGER teardropMgr( board.get(), &toolMgr );

                teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );
                commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

                std::map<KIID, std::vector<VECTOR2I>> outlines;

                for( ZONE* zone : board->Zones() )
                {
                    if( zone->IsTeardropArea() && zone->Outline()->OutlineCount() > 0 )
                        outlines[zone->m_Uuid] = zone->Outline()->COutline( 0 ).CPoints();
                }

                return outlines;
            };

    std::map<KIID, std::vector<VECTOR2I>> before = rebuild();
    BOOST_REQUIRE( !before.empty() );

    std::vector<PCB_TRACK*> tracks( board->Tracks().begin(), board->Tracks().end() );

    for( PCB_TRACK* track : tracks )
        board->Remove( track );

    for( auto it = tracks.rbegin(); it != tracks.rend(); ++it )
        board->Add( *it, ADD_MODE::APPEND );

    board->BuildConnectivity();

    BOOST_CHECK( rebuild() == before );
}


BOOST_AUTO_TEST_CASE( CommitReportsTeardropSideEffects )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "teardrop_spike", board );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
    toolMgr.RegisterTool( new KI_TEST::DUMMY_TOOL() );

    auto countTeardrops =
            [&]()
            {
                return std::count_if( board->Zones().begin(), board->Zones().end(),
                                      []( ZONE* aZone )
                                      {
                                          return aZone->IsTeardropArea();
                                      } );
            };

    PCB_TRACK* track = nullptr;

    for( PCB_TRACK* candidate : board->Tracks() )
    {
        std::vector<PAD*>     pads;
        std::vector<PCB_VIA*> vias;

        if( candidate->Type() == PCB_TRACE_T )
            board->GetConnectivity()->GetConnectedPadsAndVias( candidate, &pads, &vias );

        if( !pads.empty() || !vias.empty() )
            track = candidate;
    }

    BOOST_REQUIRE( track );

    const auto teardropCount = countTeardrops();
    BOOST_REQUIRE( teardropCount > 0 );

    // Touching the track refits its teardrops, which the router must resync for
    {
        BOARD_COMMIT commit( &toolMgr, true, false );
        commit.Modify( track );
        commit.Push( wxT( "Touch track" ), SKIP_UNDO );

        BOOST_CHECK( commit.PushStagedSideEffects() );
        BOOST_CHECK( countTeardrops() > 0 );
    }

    for( PCB_TRACK* item : board->Tracks() )
        item->GetTeardropParams().m_Enabled = false;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
            pad->GetTeardropParams().m_Enabled = false;
    }

    for( ZONE* zone : std::vector<ZONE*>( board->Zones().begin(), board->Zones().end() ) )
    {
        if( zone->IsTeardropArea() )
        {
            board->Remove( zone );
            delete zone;
        }
    }

    board->BuildConnectivity();

    {
        BOARD_COMMIT commit( &toolMgr, true, false );
        commit.Modify( track );
        commit.Push( wxT( "Touch track" ), SKIP_UNDO );

        BOOST_CHECK( !commit.PushStagedSideEffects() );
    }
}


BOOST_AUTO_TEST_CASE( TeardropsIgnoreReferenceImageOnCopperLayer )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, wxT( "issue25955/issue25955" ), board );
    board->BuildConnectivity();

    TOOL_MANAGER toolMgr;
    toolMgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KI_TEST::DUMMY_TOOL* dummyTool = new KI_TEST::DUMMY_TOOL();
    toolMgr.RegisterTool( dummyTool );

    BOARD_COMMIT     commit( dummyTool );
    TEARDROP_MANAGER teardropMgr( board.get(), &toolMgr );

    teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );

    if( !commit.Empty() )
        commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    int teardrops = 0;

    for( ZONE* zone : board->Zones() )
    {
        if( zone->IsTeardropArea() )
            teardrops++;
    }

    BOOST_CHECK_GT( teardrops, 0 );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25481
 *
 * A track that bends just outside the pad edge got a teardrop too short to be seen.  A flare past
 * the bend must not vanish next to another net, nor enclose a hole with the track.
 */
BOOST_AUTO_TEST_CASE( TeardropOnTrackBendingAtPadEdge )
{
    struct CASE
    {
        PAD_SHAPE shape;
        double    padSize;
        double    trackWidth;
        double    bendDistance; // from the pad edge
        double    bendAngle;
        double    widthRatio;
        bool      curved;
        bool      neighbor;     // another net's track on the inside of the bend
        double    minArea;      // of the copper the teardrop adds
    };

    const std::vector<CASE> cases = {
        { PAD_SHAPE::CIRCLE, 1.35, 0.128, 0.001, 45, 1.0, true, false, 0.05 },
        { PAD_SHAPE::RECTANGLE, 1.35, 0.128, 0.02, 45, 1.0, false, false, 0.05 },
        { PAD_SHAPE::RECTANGLE, 1.35, 0.128, 0.3, 58, 0.3, false, false, 0.01 },
        { PAD_SHAPE::CIRCLE, 8, 0.2, 0.45, 45, 1.0, false, true, 0.1 }
    };

    const int maxError = pcbIUScale.mmToIU( 0.001 );

    for( const CASE& c : cases )
    {
        BOARD         board;
        NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "N1" ), 1 );
        NETINFO_ITEM* otherNet = new NETINFO_ITEM( &board, wxT( "N2" ), 2 );
        board.Add( net );
        board.Add( otherNet );

        FOOTPRINT* footprint = new FOOTPRINT( &board );
        board.Add( footprint );

        PAD* pad = new PAD( footprint );
        footprint->Add( pad );
        pad->SetAttribute( PAD_ATTRIB::SMD );
        pad->SetLayerSet( LSET( { F_Cu } ) );
        pad->SetShape( F_Cu, c.shape );
        pad->SetSize( F_Cu, VECTOR2I( pcbIUScale.mmToIU( c.padSize ), pcbIUScale.mmToIU( c.padSize ) ) );
        pad->SetNet( net );
        pad->GetTeardropParams().m_Enabled = true;
        pad->GetTeardropParams().m_AllowUseTwoTracks = true;
        pad->GetTeardropParams().m_BestWidthRatio = c.widthRatio;
        pad->GetTeardropParams().m_CurvedEdges = c.curved;

        auto addTrack =
                [&]( const VECTOR2D& aStart, const VECTOR2D& aEnd, double aWidth, NETINFO_ITEM* aNet )
                {
                    PCB_TRACK* track = new PCB_TRACK( &board );
                    track->SetStart( KiROUND( aStart * pcbIUScale.IU_PER_MM ) );
                    track->SetEnd( KiROUND( aEnd * pcbIUScale.IU_PER_MM ) );
                    track->SetWidth( pcbIUScale.mmToIU( aWidth ) );
                    track->SetLayer( F_Cu );
                    track->SetNet( aNet );
                    board.Add( track );
                    return track;
                };

        EDA_ANGLE angle( c.bendAngle, DEGREES_T );
        VECTOR2D  bend( c.padSize / 2 + c.bendDistance, 0 );

        SHAPE_POLY_SET padAndTracks;
        pad->TransformShapeToPolygon( padAndTracks, F_Cu, 0, maxError, ERROR_OUTSIDE );

        for( PCB_TRACK* track : { addTrack( { 0, 0 }, bend, c.trackWidth, net ),
                                  addTrack( bend, bend + VECTOR2D( angle.Cos(), angle.Sin() ) * 4,
                                            c.trackWidth, net ) } )
        {
            track->TransformShapeToPolygon( padAndTracks, F_Cu, 0, maxError, ERROR_OUTSIDE );
        }

        // Clear of the pad and the track, but not of a flare that cuts the corner
        if( c.neighbor )
            addTrack( { 4.34, 0.56 }, { 7.34, 3.56 }, 0.15, otherNet );

        board.BuildConnectivity();

        TOOL_MANAGER toolMgr;
        toolMgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

        BOARD_COMMIT     commit( &toolMgr, false, false );
        TEARDROP_MANAGER teardropMgr( &board, &toolMgr );

        teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );
        commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

        BOOST_TEST_CONTEXT( "pad size " << c.padSize << ", bend " << c.bendDistance << " mm from the pad" )
        {
            BOOST_REQUIRE_EQUAL( board.Zones().size(), 1 );

            SHAPE_POLY_SET added = *board.Zones().front()->Outline();
            added.BooleanSubtract( padAndTracks );
            BOOST_CHECK_GT( added.Area() / ( pcbIUScale.IU_PER_MM * pcbIUScale.IU_PER_MM ), c.minArea );

            SHAPE_POLY_SET allCopper = *board.Zones().front()->Outline();
            allCopper.BooleanAdd( padAndTracks );
            BOOST_CHECK( !allCopper.HasHoles() );
        }
    }
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24064
 *
 * On a pad with rounded corners the curved teardrop starts where a corner's arc ends when the track
 * is nearly as wide as the pad.  Its curves then ran through the pad, and nothing showed outside.
 */
BOOST_AUTO_TEST_CASE( CurvedTeardropOnRoundedPadLeavesPad )
{
    struct CASE
    {
        PAD_SHAPE shape;
        VECTOR2I  padSize;
        int       padOffsetY;
        int       trackWidth;
    };

    const std::vector<CASE> cases = {
        { PAD_SHAPE::ROUNDRECT, { 540000, 1700000 }, 0, 400000 },
        { PAD_SHAPE::OVAL, { 540000, 1700000 }, 200000, 450000 },
        // Here the teardrop starts at an arc's end too, but on the side which the track crosses
        { PAD_SHAPE::OVAL, { 1000000, 500000 }, 0, 150000 },
    };

    for( const CASE& c : cases )
    {
        for( const EDA_ANGLE& angle : { ANGLE_0, EDA_ANGLE( 30, DEGREES_T ) } )
        {
            // The part outside of pad and track, turned back by the pad's angle; for straight and curved edges
            SHAPE_POLY_SET added[2];

            for( bool curved : { false, true } )
            {
                BOARD      board;
                FOOTPRINT* footprint = new FOOTPRINT( &board );
                board.Add( footprint );

                PAD* pad = new PAD( footprint );
                footprint->Add( pad );
                pad->SetAttribute( PAD_ATTRIB::SMD );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetShape( F_Cu, c.shape );
                pad->SetRoundRectRadiusRatio( F_Cu, 0.3 );
                pad->SetSize( F_Cu, c.padSize );
                pad->SetOffset( F_Cu, VECTOR2I( 0, c.padOffsetY ) );
                pad->SetOrientation( angle );
                pad->GetTeardropParams().m_Enabled = true;
                pad->GetTeardropParams().m_CurvedEdges = curved;

                VECTOR2I end( 0, 4000000 );
                RotatePoint( end, angle );

                PCB_TRACK* track = new PCB_TRACK( &board );
                track->SetEnd( end );
                track->SetWidth( c.trackWidth );
                track->SetLayer( F_Cu );
                board.Add( track );
                board.BuildConnectivity();

                TOOL_MANAGER toolMgr;
                toolMgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

                BOARD_COMMIT     commit( &toolMgr, false, false );
                TEARDROP_MANAGER teardropMgr( &board, &toolMgr );

                teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );
                commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

                BOOST_REQUIRE_EQUAL( board.Zones().size(), 1 );

                SHAPE_POLY_SET padAndTrack;
                pad->TransformShapeToPolygon( padAndTrack, F_Cu, 0, 1000, ERROR_OUTSIDE );
                track->TransformShapeToPolygon( padAndTrack, F_Cu, 0, 1000, ERROR_OUTSIDE );

                added[curved] = *board.Zones().front()->Outline();
                added[curved].Simplify();
                added[curved].BooleanSubtract( padAndTrack );
                added[curved].Rotate( -angle );
            }

            BOOST_TEST_CONTEXT( "case " << &c - cases.data() << ", angle " << angle.AsDegrees() )
            {
                BOOST_CHECK_GT( added[true].Area(), 0.3 * added[false].Area() );

                // The curves must not bulge out sideways
                BOOST_CHECK_LE( added[true].BBox().GetWidth(), std::min( c.padSize.x, c.padSize.y ) + 1000 );
            }
        }
    }
}
