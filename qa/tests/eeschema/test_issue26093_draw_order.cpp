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

/**
 * @file
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26093
 *
 * Overlapping shapes on a sheet were drawn in the order of the spatial index, which changes whenever an
 * item is moved.  They must be stacked by UUID on the canvas, in the selection and in plots alike.
 * The shapes of a symbol being edited have an order of their own, which the selection must keep.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <gal/graphics_abstraction_layer.h>
#include <gal/painter.h>
#include <lib_symbol.h>
#include <plotters/plotters_pslike.h>
#include <sch_plotter.h>
#include <sch_render_settings.h>
#include <sch_screen.h>
#include <sch_shape.h>
#include <sch_view.h>
#include <schematic.h>
#include <tools/sch_selection.h>


namespace
{

class RECORDING_PAINTER : public KIGFX::PAINTER
{
public:
    RECORDING_PAINTER( KIGFX::GAL* aGal ) :
            PAINTER( aGal )
    {
    }

    KIGFX::RENDER_SETTINGS* GetSettings() override { return &m_settings; }

    bool Draw( const KIGFX::VIEW_ITEM* aItem, int aLayer ) override
    {
        if( aLayer == LAYER_SHAPES_BACKGROUND )
            m_drawn.push_back( aItem );

        return true;
    }

    SCH_RENDER_SETTINGS                  m_settings;
    std::vector<const KIGFX::VIEW_ITEM*> m_drawn;
};


/// Records the left edge of every filled rectangle.
class RECORDING_PLOTTER : public SVG_PLOTTER
{
public:
    void Rect( const VECTOR2I& aStart, const VECTOR2I& aEnd, FILL_T aFill, int, int ) override
    {
        if( aFill != FILL_T::NO_FILL )
            m_filled.push_back( aStart.x );
    }

    std::vector<int> m_filled;
};


struct DRAW_ORDER_FIXTURE
{
    DRAW_ORDER_FIXTURE() :
            m_gal( m_options ),
            m_painter( &m_gal ),
            m_view( nullptr )
    {
        std::vector<KIID> kiids( 40 );
        std::sort( kiids.begin(), kiids.end() );

        for( const KIID& kiid : kiids )
        {
            // All of them overlap, and those further up start further left
            const int offset = schIUScale.mmToIU( 1 ) * static_cast<int>( m_shapes.size() );

            auto shape = std::make_unique<SCH_SHAPE>( SHAPE_T::RECTANGLE );
            const_cast<KIID&>( shape->m_Uuid ) = kiid;
            shape->SetStart( VECTOR2I( -offset, 0 ) );
            shape->SetEnd( VECTOR2I( schIUScale.mmToIU( 50 ), schIUScale.mmToIU( 50 ) ) );
            shape->SetFillMode( FILL_T::FILLED_WITH_COLOR );
            shape->SetFillColor( KIGFX::COLOR4D( 1.0, 0.0, 0.0, 1.0 ) );

            m_expected.push_back( shape.get() );
            m_shapes.push_back( std::move( shape ) );
        }

        // Neither ascending nor descending
        for( size_t i = 0; i < m_shapes.size(); ++i )
            m_shuffled.push_back( m_shapes[( i * 17 + 5 ) % m_shapes.size()].get() );

        m_gal.ResizeScreen( 1000, 1000 );
        m_view.SetGAL( &m_gal );
        m_view.SetPainter( &m_painter );
        m_view.SetScale( 1e-4 );
        m_view.SetCenter( VECTOR2D( 0, 0 ) );
        m_view.SetLayerTarget( LAYER_SHAPES_BACKGROUND, KIGFX::TARGET_NONCACHED );
    }

    void checkDrawn()
    {
        BOOST_CHECK_EQUAL_COLLECTIONS( m_painter.m_drawn.begin(), m_painter.m_drawn.end(), m_expected.begin(),
                                       m_expected.end() );
        m_painter.m_drawn.clear();
    }

    void redraw()
    {
        m_view.MarkDirty();
        m_view.Redraw();
    }

    KIGFX::GAL_DISPLAY_OPTIONS              m_options;
    KIGFX::GAL                              m_gal;
    RECORDING_PAINTER                       m_painter;
    KIGFX::SCH_VIEW                         m_view;        ///< Must outlive the shapes
    std::vector<std::unique_ptr<SCH_SHAPE>> m_shapes;
    std::vector<const KIGFX::VIEW_ITEM*>    m_expected;    ///< Bottom to top
    std::vector<SCH_SHAPE*>                 m_shuffled;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( Issue26093DrawOrder, DRAW_ORDER_FIXTURE )


BOOST_AUTO_TEST_CASE( CanvasStacksByUuid )
{
    for( SCH_SHAPE* shape : m_shuffled )
        m_view.Add( shape );

    redraw();
    checkDrawn();

    // Undo and redo take items out of the view and put them back
    m_view.Remove( m_shuffled[3] );
    m_shuffled[3]->Move( VECTOR2I( schIUScale.mmToIU( 5 ), 0 ) );
    m_view.Add( m_shuffled[3] );

    redraw();
    checkDrawn();

    // OpenGL keeps what is drawn first at a given depth
    m_view.ReverseDrawOrder( true );
    std::reverse( m_expected.begin(), m_expected.end() );

    redraw();
    checkDrawn();
}


BOOST_AUTO_TEST_CASE( SelectionStacksByUuid )
{
    SCH_SELECTION selection;

    for( SCH_SHAPE* shape : m_shuffled )
        selection.Add( shape );

    selection.ViewDraw( LAYER_SELECT_OVERLAY, &m_view );
    checkDrawn();

    m_view.ReverseDrawOrder( true );
    std::reverse( m_expected.begin(), m_expected.end() );

    selection.ViewDraw( LAYER_SELECT_OVERLAY, &m_view );
    checkDrawn();
}


BOOST_AUTO_TEST_CASE( SymbolSelectionStacksAsInView )
{
    LIB_SYMBOL symbol( wxT( "test" ) );

    // The UUIDs of these are in no order
    for( SCH_SHAPE* shape : m_shuffled )
        symbol.AddDrawItem( static_cast<SCH_SHAPE*>( shape->Clone() ), false );

    m_view.DisplaySymbol( &symbol );

    std::vector<SCH_ITEM*> items;

    for( SCH_ITEM& item : symbol.GetDrawItems() )
    {
        if( item.Type() == SCH_SHAPE_T )
            items.push_back( &item );
    }

    m_expected.assign( items.begin(), items.end() );
    BOOST_REQUIRE_EQUAL( m_expected.size(), m_shapes.size() );

    redraw();
    checkDrawn();

    SCH_SELECTION selection;

    // Neither the drawing order nor its reverse
    for( size_t i = 0; i < items.size(); ++i )
        selection.Add( items[( i * 7 + 3 ) % items.size()] );

    selection.ViewDraw( LAYER_SELECT_OVERLAY, &m_view );
    checkDrawn();

    m_view.ReverseDrawOrder( true );
    std::reverse( m_expected.begin(), m_expected.end() );

    selection.ViewDraw( LAYER_SELECT_OVERLAY, &m_view );
    checkDrawn();
}


BOOST_AUTO_TEST_CASE( PlotStacksByUuid )
{
    std::vector<int> expected;

    for( const std::unique_ptr<SCH_SHAPE>& shape : m_shapes )
        expected.push_back( shape->GetStart().x );

    RECORDING_PLOTTER plotter;
    plotter.SetRenderSettings( &m_painter.m_settings );
    plotter.SetColorMode( true );

    SCHEMATIC  schematic( nullptr );
    SCH_SCREEN screen( &schematic );
    screen.Plot( &plotter, SCH_PLOT_OPTS(), { m_shuffled.begin(), m_shuffled.end() } );

    BOOST_CHECK_EQUAL_COLLECTIONS( plotter.m_filled.begin(), plotter.m_filled.end(), expected.begin(),
                                   expected.end() );
}


BOOST_AUTO_TEST_SUITE_END()
