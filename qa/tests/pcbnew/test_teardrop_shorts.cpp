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
#include <drc/drc_engine.h>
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
 * A track that only grazes a pad or via gets no teardrop, whatever its direction.  On anything but
 * horizontal and vertical tracks the graze went unnoticed.
 */
BOOST_AUTO_TEST_CASE( NoTeardropOnGrazingTrackAtAnyAngle )
{
    for( bool useVia : { false, true } )
    {
        for( double angle : { 0.0, 30.0, 45.0, 90.0, 135.0, 200.0, 315.0 } )
        {
            // Distance of the track's centerline from the center of the 1 mm pad or via
            for( double offset : { 0.0, 0.2, 0.35 } )
            {
                BOARD         board;
                NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "N1" ), 1 );
                board.Add( net );

                if( useVia )
                {
                    PCB_VIA* via = new PCB_VIA( &board );
                    via->SetWidth( PADSTACK::ALL_LAYERS, pcbIUScale.mmToIU( 1 ) );
                    via->SetDrill( pcbIUScale.mmToIU( 0.4 ) );
                    via->SetNet( net );
                    via->GetTeardropParams().m_Enabled = true;
                    board.Add( via );
                }
                else
                {
                    FOOTPRINT* footprint = new FOOTPRINT( &board );
                    board.Add( footprint );

                    PAD* pad = new PAD( footprint );
                    footprint->Add( pad );
                    pad->SetAttribute( PAD_ATTRIB::SMD );
                    pad->SetLayerSet( LSET( { F_Cu } ) );
                    pad->SetShape( F_Cu, PAD_SHAPE::CIRCLE );
                    pad->SetSize( F_Cu, VECTOR2I( pcbIUScale.mmToIU( 1 ), pcbIUScale.mmToIU( 1 ) ) );
                    pad->SetNet( net );
                    pad->GetTeardropParams().m_Enabled = true;
                }

                VECTOR2I start( 0, pcbIUScale.mmToIU( offset ) );
                VECTOR2I end( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( offset ) );
                RotatePoint( start, EDA_ANGLE( angle, DEGREES_T ) );
                RotatePoint( end, EDA_ANGLE( angle, DEGREES_T ) );

                PCB_TRACK* track = new PCB_TRACK( &board );
                track->SetStart( start );
                track->SetEnd( end );
                track->SetWidth( pcbIUScale.mmToIU( 0.75 ) );
                track->SetLayer( F_Cu );
                track->SetNet( net );
                board.Add( track );
                board.BuildConnectivity();

                TOOL_MANAGER toolMgr;
                toolMgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

                BOARD_COMMIT     commit( &toolMgr, false, false );
                TEARDROP_MANAGER teardropMgr( &board, &toolMgr );

                teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );
                commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

                // The chords are 1, 0.92 and 0.71 mm long; one shorter than the track width is a graze
                BOOST_TEST_CONTEXT( ( useVia ? "via" : "pad" ) << ", " << angle << " deg, offset " << offset )
                {
                    BOOST_CHECK_EQUAL( board.Zones().size(), offset == 0.35 ? 0 : 1 );
                }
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
 * https://gitlab.com/kicad/code/kicad/-/issues/25481
 *
 * A track that bends just outside the pad edge got a teardrop flaring only between the edge and
 * the bend, too short to be seen.  A flare past the bend must neither vanish when another net
 * runs through the inside of the bend, nor pass beside the track and enclose a hole with it.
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
        double    neighborGap; // beyond the clearance; negative for no neighbor
        double    minArea;     // of the copper the teardrop adds
    };

    const double      clearance = 0.2; // of the default netclass
    const double      neighborWidth = 0.15;
    const int         maxError = pcbIUScale.mmToIU( 0.001 );
    std::vector<CASE> cases;

    for( PAD_SHAPE shape : { PAD_SHAPE::CIRCLE, PAD_SHAPE::RECTANGLE } )
    {
        for( double bendDistance : { 0.001, 0.02, 0.1 } )
            cases.push_back( { shape, 1.35, 0.128, bendDistance, 45, 1.0, -1, 0.05 } );

        for( double bendDistance : { 0.1, 0.2, 0.3 } )
            cases.push_back( { shape, 1.35, 0.128, bendDistance, 58, 0.3, -1, 0.01 } );
    }

    cases.push_back( { PAD_SHAPE::CIRCLE, 8, 0.2, 0.45, 45, 1.0, 0.1, 0.08 } );
    cases.push_back( { PAD_SHAPE::CIRCLE, 5, 0.15, 0.3, 45, 1.0, 0.1, 0.1 } );
    cases.push_back( { PAD_SHAPE::CIRCLE, 3, 0.25, 0.45, 45, 1.0, 0.05, 0.04 } );
    cases.push_back( { PAD_SHAPE::CIRCLE, 1.35, 0.128, 0.3, 45, 1.0, 0.005, 0.02 } );
    cases.push_back( { PAD_SHAPE::RECTANGLE, 5, 0.15, 0.3, 45, 1.0, 0.001, 0.05 } );
    cases.push_back( { PAD_SHAPE::RECTANGLE, 5, 0.15, 0.3, 45, 1.0, 0.05, 0.08 } );

    for( const CASE& c : cases )
    {
        for( bool curved : { false, true } )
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
            pad->GetTeardropParams().m_CurvedEdges = curved;

            auto addTrack =
                    [&]( const VECTOR2I& aStart, const VECTOR2I& aEnd, double aWidth, NETINFO_ITEM* aNet,
                         SHAPE_POLY_SET& aCopper )
                    {
                        PCB_TRACK* track = new PCB_TRACK( &board );
                        track->SetStart( aStart );
                        track->SetEnd( aEnd );
                        track->SetWidth( pcbIUScale.mmToIU( aWidth ) );
                        track->SetLayer( F_Cu );
                        track->SetNet( aNet );
                        board.Add( track );
                        track->TransformShapeToPolygon( aCopper, F_Cu, 0, maxError, ERROR_OUTSIDE );
                    };

            EDA_ANGLE angle( c.bendAngle, DEGREES_T );
            VECTOR2D  dir( angle.Cos(), angle.Sin() );
            VECTOR2I  bend( pcbIUScale.mmToIU( c.padSize / 2 + c.bendDistance ), 0 );

            SHAPE_POLY_SET padAndTracks;
            SHAPE_POLY_SET neighbor;
            pad->TransformShapeToPolygon( padAndTracks, F_Cu, 0, maxError, ERROR_OUTSIDE );
            addTrack( VECTOR2I( 0, 0 ), bend, c.trackWidth, net, padAndTracks );
            addTrack( bend, bend + KiROUND( dir * pcbIUScale.mmToIU( 4 ) ), c.trackWidth, net, padAndTracks );
            padAndTracks.Simplify();

            if( c.neighborGap >= 0 )
            {
                // Follow the second segment on the inside of the bend from as close to the pad as
                // allowed, then turn away along the pad
                int      gap = pcbIUScale.mmToIU( clearance + neighborWidth / 2 + c.neighborGap );
                VECTOR2D across( -dir.y, dir.x );
                VECTOR2I corner = bend + KiROUND( across * ( gap + pcbIUScale.mmToIU( c.trackWidth / 2 ) ) );
                VECTOR2I step = KiROUND( dir * pcbIUScale.mmToIU( 0.005 ) );

                while( padAndTracks.Collide( corner, gap - maxError ) )
                    corner += step;

                addTrack( corner, corner + KiROUND( dir * pcbIUScale.mmToIU( 3 ) ), neighborWidth, otherNet,
                          neighbor );
                addTrack( corner, corner + VECTOR2I( 0, pcbIUScale.mmToIU( 4 ) ), neighborWidth, otherNet,
                          neighbor );
            }

            board.BuildConnectivity();

            BOARD_DESIGN_SETTINGS& bds = board.GetDesignSettings();
            bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &board, &bds );
            bds.m_DRCEngine->InitEngine( wxFileName() );

            TOOL_MANAGER toolMgr;
            toolMgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

            BOARD_COMMIT     commit( &toolMgr, false, false );
            TEARDROP_MANAGER teardropMgr( &board, &toolMgr );

            teardropMgr.UpdateTeardrops( commit, nullptr, nullptr, true );
            commit.Push( wxT( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

            BOOST_TEST_CONTEXT( "pad shape " << static_cast<int>( c.shape ) << ", size " << c.padSize
                                             << ", track " << c.trackWidth << ", curved " << curved
                                             << ", width ratio " << c.widthRatio << ", bend "
                                             << c.bendDistance << " mm from the pad, neighbor gap "
                                             << c.neighborGap )
            {
                BOOST_CHECK_EQUAL( board.Zones().size(), 1 );

                if( board.Zones().empty() )
                    continue;

                const SHAPE_POLY_SET& teardrop = *board.Zones().front()->Outline();

                SHAPE_POLY_SET added = teardrop;
                added.BooleanSubtract( padAndTracks );
                BOOST_CHECK_GT( added.Area() / ( pcbIUScale.IU_PER_MM * pcbIUScale.IU_PER_MM ), c.minArea );

                SHAPE_POLY_SET allCopper = teardrop;
                allCopper.BooleanAdd( padAndTracks );
                BOOST_CHECK_EQUAL( allCopper.OutlineCount(), 1 );
                BOOST_CHECK( !allCopper.HasHoles() );

                for( int ii = 0; ii < neighbor.OutlineCount(); ++ii )
                {
                    BOOST_CHECK( !teardrop.Collide( &neighbor.Outline( ii ),
                                                    pcbIUScale.mmToIU( clearance ) - 2 * maxError ) );
                }
            }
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
        double    radiusRatio;
        VECTOR2D  padSize;
        double    padOffsetY;
        double    trackWidth;
    };

    const std::vector<CASE> cases = {
        { PAD_SHAPE::ROUNDRECT, 0.1, { 0.54, 1.7 }, 0, 0.4 },
        { PAD_SHAPE::ROUNDRECT, 0.3, { 0.54, 1.7 }, 0, 0.4 },
        { PAD_SHAPE::ROUNDRECT, 0.5, { 0.54, 1.7 }, 0, 0.4 },
        { PAD_SHAPE::ROUNDRECT, 0.3, { 0.54, 1.7 }, 0.2, 0.4 },
        { PAD_SHAPE::OVAL, 0, { 0.54, 1.7 }, 0, 0.45 },
        { PAD_SHAPE::OVAL, 0, { 0.54, 1.7 }, 0.2, 0.45 },
        // Here the teardrop starts at an arc's end too, but on the side which the track crosses
        { PAD_SHAPE::ROUNDRECT, 0.5, { 1.0, 0.5 }, 0, 0.15 },
        { PAD_SHAPE::OVAL, 0, { 1.0, 0.5 }, 0, 0.15 },
    };

    for( const CASE& c : cases )
    {
        for( double angle : { 0.0, 90.0, 30.0, 17.3 } )
        {
            // The part outside of pad and track, turned back by the pad's angle; for straight and curved edges
            SHAPE_POLY_SET added[2];

            for( bool curved : { false, true } )
            {
                BOARD         board;
                NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxT( "N1" ), 1 );
                board.Add( net );

                FOOTPRINT* footprint = new FOOTPRINT( &board );
                board.Add( footprint );

                PAD* pad = new PAD( footprint );
                footprint->Add( pad );
                pad->SetAttribute( PAD_ATTRIB::SMD );
                pad->SetLayerSet( LSET( { F_Cu } ) );
                pad->SetShape( F_Cu, c.shape );
                pad->SetSize( F_Cu, VECTOR2I( pcbIUScale.mmToIU( c.padSize.x ), pcbIUScale.mmToIU( c.padSize.y ) ) );
                pad->SetOffset( F_Cu, VECTOR2I( 0, pcbIUScale.mmToIU( c.padOffsetY ) ) );
                pad->SetOrientation( EDA_ANGLE( angle, DEGREES_T ) );
                pad->SetNet( net );
                pad->GetTeardropParams().m_Enabled = true;
                pad->GetTeardropParams().m_CurvedEdges = curved;

                if( c.shape == PAD_SHAPE::ROUNDRECT )
                    pad->SetRoundRectRadiusRatio( F_Cu, c.radiusRatio );

                VECTOR2I end( 0, pcbIUScale.mmToIU( 4 ) );
                RotatePoint( end, EDA_ANGLE( angle, DEGREES_T ) );

                PCB_TRACK* track = new PCB_TRACK( &board );
                track->SetEnd( end );
                track->SetWidth( pcbIUScale.mmToIU( c.trackWidth ) );
                track->SetLayer( F_Cu );
                track->SetNet( net );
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
                int            maxError = pcbIUScale.mmToIU( 0.001 );
                pad->TransformShapeToPolygon( padAndTrack, F_Cu, 0, maxError, ERROR_OUTSIDE );
                track->TransformShapeToPolygon( padAndTrack, F_Cu, 0, maxError, ERROR_OUTSIDE );

                added[curved] = *board.Zones().front()->Outline();
                added[curved].Simplify();
                added[curved].BooleanSubtract( padAndTrack );
                added[curved].Rotate( EDA_ANGLE( -angle, DEGREES_T ) );
            }

            BOOST_TEST_CONTEXT( "pad shape " << static_cast<int>( c.shape ) << ", size " << c.padSize.x << " x "
                                             << c.padSize.y << ", radius ratio " << c.radiusRatio << ", offset "
                                             << c.padOffsetY << ", angle " << angle )
            {
                BOOST_CHECK_GT( added[true].Area(), 0.3 * added[false].Area() );

                // The curves must not bulge out sideways
                BOOST_CHECK_LE( added[true].BBox().GetWidth(),
                                pcbIUScale.mmToIU( std::min( c.padSize.x, c.padSize.y ) + 0.001 ) );
            }
        }
    }
}
