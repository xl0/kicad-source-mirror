/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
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

#include <transline_calculations/dielectric_average.h>


using namespace TRANSLINE_CALCULATIONS;


BOOST_AUTO_TEST_SUITE( DielectricAverage, *boost::unit_test::tolerance( 1.0e-9 ) )


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26243
 *
 * Layers stacked between trace and plane are capacitors in series, not in parallel.
 */
BOOST_AUTO_TEST_CASE( Series )
{
    DIELECTRIC_LAYER equal = SeriesDielectric( { { 0.1e-3, 3.0, 0.01 }, { 0.1e-3, 4.6, 0.02 } } );

    BOOST_TEST( equal.Height == 0.2e-3 );
    BOOST_TEST( equal.E_r == 2.0 / ( 1.0 / 3.0 + 1.0 / 4.6 ) ); // 3.63, not 3.80
    BOOST_TEST( equal.Loss_Tangent == ( 0.01 / 3.0 + 0.02 / 4.6 ) / ( 1.0 / 3.0 + 1.0 / 4.6 ) );

    DIELECTRIC_LAYER weighted = SeriesDielectric( { { 0.3e-3, 3.0, 0.0 }, { 0.1e-3, 4.0, 0.0 } } );

    BOOST_TEST( weighted.E_r == 3.2 );

    // Splitting a layer changes nothing
    DIELECTRIC_LAYER split = SeriesDielectric( { { 0.1e-3, 4.6, 0.02 }, { 0.3e-3, 4.6, 0.02 } } );

    BOOST_TEST( split.E_r == 4.6 );
    BOOST_TEST( split.Loss_Tangent == 0.02 );
}


// The two sides of a stripline are in parallel, so they must not be averaged like stacked layers
BOOST_AUTO_TEST_CASE( Parallel )
{
    DIELECTRIC_LAYER centred = ParallelDielectric( { { 0.2e-3, 3.0, 0.01 }, { 0.2e-3, 4.6, 0.02 } } );

    BOOST_TEST( centred.Height == 0.1e-3 );
    BOOST_TEST( centred.E_r == 3.8 );
    BOOST_TEST( centred.Loss_Tangent == ( 0.01 * 3.0 + 0.02 * 4.6 ) / 7.6 );

    // The closer plane counts for more
    DIELECTRIC_LAYER offset = ParallelDielectric( { { 0.1e-3, 3.0, 0.0 }, { 0.3e-3, 4.6, 0.0 } } );

    BOOST_TEST( offset.E_r == 3.4 );
}


BOOST_AUTO_TEST_CASE( MissingValues )
{
    const DIELECTRIC_LAYER fr4{ 0.2e-3, 4.6, 0.02 };
    const DIELECTRIC_LAYER noHeight{ 0.0, 0.0, 0.0 };
    const DIELECTRIC_LAYER noPermittivity{ 0.2e-3, 0.0, 0.02 };

    BOOST_TEST( SeriesDielectric( {} ).Height == 0.0 );
    BOOST_TEST( SeriesDielectric( {} ).E_r == 0.0 );
    BOOST_TEST( ParallelDielectric( { noHeight, noHeight } ).Height == 0.0 );
    BOOST_TEST( ParallelDielectric( { noHeight, noHeight } ).E_r == 0.0 );

    BOOST_TEST( SeriesDielectric( { fr4, noHeight } ).E_r == 4.6 );
    BOOST_TEST( ParallelDielectric( { fr4, noHeight } ).E_r == 4.6 );

    BOOST_TEST( SeriesDielectric( { fr4, noPermittivity } ).E_r == 0.0 );
}


BOOST_AUTO_TEST_SUITE_END()
