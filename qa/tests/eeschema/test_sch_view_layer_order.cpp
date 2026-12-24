/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation, either version 3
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

#include <ranges>

#include <gal/graphics_abstraction_layer.h>
#include <gal/painter.h>
#include <layer_ids.h>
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

/// Both of these record the widths of the filled rectangles, in the order they are drawn
struct RECORDING_PAINTER : public KIGFX::PAINTER
{
    using PAINTER::PAINTER;

    KIGFX::RENDER_SETTINGS* GetSettings() override { return &m_settings; }

    bool Draw( const KIGFX::VIEW_ITEM* aItem, int aLayer ) override
    {
        if( aLayer == LAYER_SHAPES_BACKGROUND )
            m_drawn.push_back( static_cast<const SCH_SHAPE*>( aItem )->GetEnd().x );

        return true;
    }

    SCH_RENDER_SETTINGS m_settings;
    std::vector<int>    m_drawn;
};


struct RECORDING_PLOTTER : public SVG_PLOTTER
{
    void Rect( const VECTOR2I& aStart, const VECTOR2I& aEnd, FILL_T aFill, int, int ) override
    {
        if( aFill != FILL_T::NO_FILL )
            m_drawn.push_back( aEnd.x );
    }

    std::vector<int> m_drawn;
};


struct DRAW_ORDER_FIXTURE
{
    DRAW_ORDER_FIXTURE() :
            m_gal( m_options ),
            m_painter( &m_gal ),
            m_view( nullptr )
    {
        KIID kiid( "11111111-2222-4333-8444-555555555555" );

        for( int width : m_bottomUp )
        {
            auto shape = std::make_unique<SCH_SHAPE>( SHAPE_T::RECTANGLE );
            const_cast<KIID&>( shape->m_Uuid ) = kiid;
            kiid.Increment();
            shape->SetEnd( VECTOR2I( width, 1000000 ) );
            shape->SetFillMode( FILL_T::FILLED_WITH_COLOR );
            shape->SetFillColor( KIGFX::COLOR4D( 1.0, 0.0, 0.0, 1.0 ) );
            m_shapes.push_back( std::move( shape ) );
        }

        m_gal.ResizeScreen( 1000, 1000 );
        m_view.SetGAL( &m_gal );
        m_view.SetPainter( &m_painter );
        m_view.SetScale( 1e-4 );
        m_view.SetCenter( VECTOR2D( 0, 0 ) );
        m_view.SetLayerTarget( LAYER_SHAPES_BACKGROUND, KIGFX::TARGET_NONCACHED );
    }

    void checkCanvas( const std::vector<int>& aExpected )
    {
        m_painter.m_drawn.clear();
        m_view.MarkDirty();
        m_view.Redraw();
        BOOST_TEST( m_painter.m_drawn == aExpected, boost::test_tools::per_element() );
    }

    void checkSelection( const SCH_SELECTION& aSelection, const std::vector<int>& aExpected )
    {
        m_painter.m_drawn.clear();
        aSelection.ViewDraw( LAYER_SELECT_OVERLAY, &m_view );
        BOOST_TEST( m_painter.m_drawn == aExpected, boost::test_tools::per_element() );
    }

    const std::vector<int> m_bottomUp = { 100000, 200000, 300000, 400000 };
    const std::vector<int> m_topDown = { 400000, 300000, 200000, 100000 };

    KIGFX::GAL_DISPLAY_OPTIONS              m_options;
    KIGFX::GAL                              m_gal;
    RECORDING_PAINTER                       m_painter;
    KIGFX::SCH_VIEW                         m_view;
    std::vector<std::unique_ptr<SCH_SHAPE>> m_shapes;    ///< In ascending UUID order
};

} // namespace


BOOST_AUTO_TEST_SUITE( SchViewLayerOrder )


// Clipboard renders draw through a plain VIEW and must stack wires above images like the canvas
BOOST_AUTO_TEST_CASE( WiresDrawOverImages )
{
    KIGFX::SCH_VIEW schView( nullptr );
    BOOST_CHECK_LT( schView.GetLayerOrder( LAYER_WIRE ), schView.GetLayerOrder( LAYER_DRAW_BITMAPS ) );

    KIGFX::VIEW view;
    ApplySchLayerOrder( view );
    BOOST_CHECK_LT( view.GetLayerOrder( LAYER_WIRE ), view.GetLayerOrder( LAYER_DRAW_BITMAPS ) );
}


// Regression tests for https://gitlab.com/kicad/code/kicad/-/issues/26093
BOOST_FIXTURE_TEST_CASE( SheetStacksByUuid, DRAW_ORDER_FIXTURE )
{
    SCH_SELECTION          selection;
    std::vector<SCH_ITEM*> items;

    for( int i : { 2, 0, 3, 1 } )
    {
        items.push_back( m_shapes[i].get() );
        m_view.Add( items.back() );
        selection.Add( items.back() );
    }

    checkCanvas( m_bottomUp );
    checkSelection( selection, m_bottomUp );

    // OpenGL keeps what is drawn first at a given depth
    m_view.ReverseDrawOrder( true );
    checkCanvas( m_topDown );
    checkSelection( selection, m_topDown );

    RECORDING_PLOTTER plotter;
    plotter.SetRenderSettings( &m_painter.m_settings );
    plotter.SetColorMode( true );

    SCHEMATIC  schematic( nullptr );
    SCH_SCREEN screen( &schematic );
    screen.Plot( &plotter, SCH_PLOT_OPTS(), items );
    BOOST_TEST( plotter.m_drawn == m_bottomUp, boost::test_tools::per_element() );
}


// The shapes of a symbol have an order of their own, which has nothing to do with their UUIDs
BOOST_FIXTURE_TEST_CASE( SymbolSelectionStacksAsInView, DRAW_ORDER_FIXTURE )
{
    LIB_SYMBOL symbol( wxT( "test" ) );

    for( int i : { 2, 0, 3, 1 } )
        symbol.AddDrawItem( static_cast<SCH_SHAPE*>( m_shapes[i]->Clone() ), false );

    m_view.DisplaySymbol( &symbol );

    const std::vector<int> expected = { 300000, 100000, 400000, 200000 };
    checkCanvas( expected );

    SCH_SELECTION selection;

    for( SCH_ITEM& item : std::views::reverse( symbol.GetDrawItems()[SCH_SHAPE_T] ) )
        selection.Add( &item );

    checkSelection( selection, expected );
}


BOOST_AUTO_TEST_SUITE_END()
