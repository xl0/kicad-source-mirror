/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <board.h>
#include <footprint.h>
#include <gal/gal_display_options.h>
#include <gal/graphics_abstraction_layer.h>
#include <pcb_painter.h>
#include <pcb_track.h>
#include <pcb_view.h>
#include <pcbnew_settings.h>
#include <router/pns_router.h>
#include <router/pns_routing_settings.h>
#include <router/pns_tool_base.h>
#include <tool/tool_manager.h>
#include <tools/pcb_grid_helper.h>
#include <tools/pcb_selection.h>
#include <view/view_controls.h>


namespace
{

class HEADLESS_GAL : public KIGFX::GAL
{
public:
    explicit HEADLESS_GAL( KIGFX::GAL_DISPLAY_OPTIONS& aOptions ) :
            GAL( aOptions )
    {
    }
};


/// View controls with a mouse that stays where the test puts it.
class FIXED_MOUSE_CONTROLS : public KIGFX::VIEW_CONTROLS
{
public:
    FIXED_MOUSE_CONTROLS( KIGFX::VIEW* aView, const VECTOR2D& aMouse ) :
            VIEW_CONTROLS( aView ),
            m_mouse( aMouse )
    {
    }

    void PinCursorInsideNonAutoscrollArea( bool aWarpMouseCursor ) override {}
    VECTOR2D GetMousePosition( bool aWorldCoordinates = true ) const override { return m_mouse; }
    VECTOR2D GetRawCursorPosition( bool aSnappingEnabled = true ) const override { return m_mouse; }
    VECTOR2D GetCursorPosition( bool aEnableSnapping ) const override { return m_mouse; }
    void SetCursorPosition( const VECTOR2D& aPosition, bool aWarpView = true, bool aTriggeredByArrows = false,
                            long aArrowCommand = 0 ) override {}
    void SetCrossHairCursorPosition( const VECTOR2D& aPosition, bool aWarpView = true ) override {}
    void WarpMouseCursor( const VECTOR2D& aPosition, bool aWorldCoordinates = false,
                          bool aWarpView = false ) override {}
    void CenterOnCursor() override {}

private:
    VECTOR2D m_mouse;
};


/// The snapping part of the router tool, without a frame.
class TEST_ROUTER_TOOL : public PNS::TOOL_BASE
{
public:
    TEST_ROUTER_TOOL() :
            TOOL_BASE( "qa.RouterTool" )
    {
    }

    void Reset( RESET_REASON aReason ) override {}

    void Prepare( PNS::ROUTING_SETTINGS* aSettings )
    {
        m_router = new PNS::ROUTER;
        m_router->LoadSettings( aSettings );
        m_gridHelper = new PCB_GRID_HELPER( m_toolMgr, nullptr );
    }

    VECTOR2I DragEnd( BOARD_ITEM* aDraggedItem )
    {
        PCB_SELECTION selection;
        selection.Add( aDraggedItem );

        // Shift turns snapping to items off, for which the tool would need a frame
        TOOL_EVENT evt( TC_MOUSE, TA_MOUSE_MOTION, MD_SHIFT );

        updateEndItem( evt, m_gridHelper->GetSelectionGrid( selection ) );
        return m_endSnapPoint;
    }

    /// Where the drag of several items takes the first of them
    VECTOR2I DraggedTo( const std::deque<EDA_ITEM*>& aItems, const VECTOR2I& aStart )
    {
        PCB_SELECTION selection;

        for( EDA_ITEM* item : aItems )
            selection.Add( item );

        VECTOR2I start = dragStartOnGrid( aItems, aStart, m_gridHelper->GetSelectionGrid( selection ) );
        TOOL_EVENT evt( TC_MOUSE, TA_MOUSE_MOTION, MD_SHIFT );

        updateEndItem( evt, m_gridHelper->GetSelectionGrid( selection ) );
        return aItems.front()->GetPosition() + m_endSnapPoint - start;
    }
};

} // namespace


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23309
// Items dragged with the router always used the grid override of the tracks.
BOOST_AUTO_TEST_CASE( RouterDragUsesGridOverrideOfItem )
{
    const VECTOR2I mouse( pcbIUScale.mmToIU( 10.78 ), pcbIUScale.mmToIU( 6.32 ) );

    KIGFX::GAL_DISPLAY_OPTIONS options;
    HEADLESS_GAL               gal( options );
    KIGFX::PCB_VIEW            view;
    KIGFX::PCB_PAINTER         painter( &gal, FRAME_PCB_EDITOR );
    BOARD                      board;
    PCBNEW_SETTINGS            settings;
    PNS::ROUTING_SETTINGS      routingSettings( nullptr, "" );

    options.m_gridSnapping = KIGFX::GRID_SNAPPING::ALWAYS;
    gal.SetGridOrigin( { 0, 0 } );
    gal.SetGridSize( { pcbIUScale.mmToIU( 0.01 ), pcbIUScale.mmToIU( 0.01 ) } );
    view.SetGAL( &gal );
    view.SetPainter( &painter );

    GRID_SETTINGS& grid = settings.m_Window.grid;

    grid.grids = { GRID{ wxEmptyString, wxS( "0.5 mm" ), wxS( "0.5 mm" ) },
                   GRID{ wxEmptyString, wxS( "0.05 mm" ), wxS( "0.05 mm" ) },
                   GRID{ wxEmptyString, wxS( "0.2 mm" ), wxS( "0.2 mm" ) } };
    grid.overrides_enabled = true;
    grid.override_connected = true;
    grid.override_connected_idx = 0;
    grid.override_wires = true;
    grid.override_wires_idx = 1;
    grid.override_vias = true;
    grid.override_vias_idx = 2;

    FIXED_MOUSE_CONTROLS controls( &view, mouse );
    TOOL_MANAGER         manager;
    TEST_ROUTER_TOOL*    tool = new TEST_ROUTER_TOOL;

    manager.SetEnvironment( &board, &view, &controls, &settings, nullptr );
    manager.RegisterTool( tool );
    tool->Prepare( &routingSettings );

    FOOTPRINT footprint( &board );
    FOOTPRINT footprint2( &board );
    PCB_TRACK track( &board );
    PCB_VIA   via( &board );

    auto mm = []( double aX, double aY )
              {
                  return VECTOR2I( pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) );
              };

    footprint.SetPosition( mm( 4, 4 ) );
    footprint2.SetPosition( mm( 4.13, 8.21 ) );
    track.SetStart( mm( 5.05, 4.05 ) );
    track.SetEnd( mm( 6, 4.05 ) );
    via.SetPosition( mm( 6, 4 ) );

    // The end point is found on different paths in these modes
    for( PNS::PNS_MODE mode : { PNS::RM_MarkObstacles, PNS::RM_Walkaround } )
    {
        BOOST_TEST_CONTEXT( "router mode " << mode )
        {
            routingSettings.SetMode( mode );

            BOOST_CHECK_EQUAL( tool->DragEnd( &footprint ), mm( 11, 6.5 ) );
            BOOST_CHECK_EQUAL( tool->DragEnd( &track ), mm( 10.8, 6.3 ) );
            BOOST_CHECK_EQUAL( tool->DragEnd( &via ), mm( 10.8, 6.4 ) );

            // Several items: the one next to the mouse gets onto the grid, footprints before all others
            BOOST_CHECK_EQUAL( tool->DraggedTo( { &footprint, &footprint2 }, mm( 4.17, 4.63 ) ), mm( 11, 6 ) );
            BOOST_CHECK_EQUAL( tool->DraggedTo( { &footprint2, &footprint }, mm( 4.17, 7.63 ) ), mm( 11, 7 ) );
            BOOST_CHECK_EQUAL( tool->DraggedTo( { &footprint, &track }, mm( 5.17, 4.02 ) ), mm( 10, 6.5 ) );
            BOOST_CHECK_EQUAL( tool->DraggedTo( { &via, &track }, mm( 5.17, 4.02 ) ), mm( 11.6, 6.4 ) );

            grid.overrides_enabled = false;
            BOOST_CHECK_EQUAL( tool->DragEnd( &footprint ), mouse );
            grid.overrides_enabled = true;
        }
    }
}
