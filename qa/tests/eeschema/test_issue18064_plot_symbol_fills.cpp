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
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/18064
 *
 * On screen the body fills of a symbol are on a layer below its other fills.  Plots drew all fills in the
 * order of the symbol's shapes, so a body coming after a coloured shape covered it.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <lib_symbol.h>
#include <plotters/plotters_pslike.h>
#include <sch_plotter.h>
#include <sch_render_settings.h>
#include <sch_shape.h>


namespace
{

/// Records the width of every filled rectangle.
class RECORDING_PLOTTER : public SVG_PLOTTER
{
public:
    void Rect( const VECTOR2I& aStart, const VECTOR2I& aEnd, FILL_T aFill, int, int ) override
    {
        if( aFill != FILL_T::NO_FILL )
            m_filled.push_back( aEnd.x - aStart.x );
    }

    std::vector<int> m_filled;
};

} // namespace


BOOST_AUTO_TEST_SUITE( Issue18064PlotSymbolFills )


BOOST_AUTO_TEST_CASE( BodyFillsAreBelowOtherFills )
{
    LIB_SYMBOL symbol( wxT( "test" ) );

    auto addRect =
            [&]( int aWidth, FILL_T aFill )
            {
                SCH_SHAPE* shape = new SCH_SHAPE( SHAPE_T::RECTANGLE, LAYER_DEVICE );
                shape->SetStart( VECTOR2I( 0, 0 ) );
                shape->SetEnd( VECTOR2I( aWidth, 1000 ) );
                shape->SetFillMode( aFill );
                shape->SetFillColor( KIGFX::COLOR4D( 1.0, 0.0, 0.0, 1.0 ) );
                symbol.AddDrawItem( shape, false );
            };

    addRect( 100, FILL_T::FILLED_WITH_COLOR );
    addRect( 400, FILL_T::FILLED_WITH_BG_BODYCOLOR );
    addRect( 200, FILL_T::FILLED_WITH_COLOR );
    addRect( 300, FILL_T::FILLED_WITH_BG_BODYCOLOR );

    SCH_RENDER_SETTINGS settings;
    RECORDING_PLOTTER   plotter;
    plotter.SetRenderSettings( &settings );
    plotter.SetColorMode( true );

    symbol.Plot( &plotter, true, SCH_PLOT_OPTS(), 0, 0, VECTOR2I( 0, 0 ), false );

    // Within a layer the shapes keep their order
    const std::vector<int> expected = { 400, 300, 100, 200 };

    BOOST_CHECK_EQUAL_COLLECTIONS( plotter.m_filled.begin(), plotter.m_filled.end(), expected.begin(),
                                   expected.end() );
}


BOOST_AUTO_TEST_SUITE_END()
