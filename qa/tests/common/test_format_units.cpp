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

#include <base_units.h>
#include <eda_units.h>
#include <locale_io.h>

#include <fmt/format.h>

#include <algorithm>
#include <clocale>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>

struct UnitFixture
{
};


/**
 * Declares a struct as the Boost test fixture.
 */
BOOST_FIXTURE_TEST_SUITE( UnitConversion, UnitFixture )


/**
 * Check formatting the point
 */
BOOST_AUTO_TEST_CASE( VECTOR2IUnitFormat )
{
    LOCALE_IO   toggle;

#ifdef EESCHEMA
    const EDA_IU_SCALE& iuScale = schIUScale;
#elif GERBVIEW
    const EDA_IU_SCALE& iuScale = gerbIUScale;
#elif PCBNEW
    const EDA_IU_SCALE& iuScale = pcbIUScale;
#endif

    std::string str = EDA_UNIT_UTILS::FormatInternalUnits( iuScale, VECTOR2I( 123456, 52525252 ) );
    std::string strZero = EDA_UNIT_UTILS::FormatInternalUnits( iuScale, VECTOR2I( 0, 0 ) );
    std::string strNeg = EDA_UNIT_UTILS::FormatInternalUnits( iuScale, VECTOR2I( -123456, -52525252 ) );
    std::string strOddNeg = EDA_UNIT_UTILS::FormatInternalUnits( iuScale, VECTOR2I( -350000, -0 ) );
    std::string strMax = EDA_UNIT_UTILS::FormatInternalUnits( iuScale, VECTOR2I( std::numeric_limits<int>::min(), std::numeric_limits<int>::max() ) );

    BOOST_CHECK_EQUAL( strZero, "0 0" );

#ifdef EESCHEMA
    BOOST_CHECK_EQUAL( str, "12.3456 5252.5252" );
    BOOST_CHECK_EQUAL( strNeg, "-12.3456 -5252.5252" );
    BOOST_CHECK_EQUAL( strMax, "-214748.3648 214748.3647" );
    BOOST_CHECK_EQUAL( strOddNeg, "-35 0" );
#elif GERBVIEW
    BOOST_CHECK_EQUAL( str, "1.23456 525.25252" );
    BOOST_CHECK_EQUAL( strNeg, "-1.23456 -525.25252" );
    BOOST_CHECK_EQUAL( strMax, "-21474.83648 21474.83647" );
    BOOST_CHECK_EQUAL( strOddNeg, "-3.5 0" );
#elif PCBNEW
    BOOST_CHECK_EQUAL( str, "0.123456 52.525252" );
    BOOST_CHECK_EQUAL( strNeg, "-0.123456 -52.525252" );
    BOOST_CHECK_EQUAL( strMax, "-2147.483648 2147.483647" );
    BOOST_CHECK_EQUAL( strOddNeg, "-0.35 0" );
#endif

}


/**
 * The text of a value is read including its exponent, not only up to it.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/22335
 */
BOOST_AUTO_TEST_CASE( ValueFromStringExponent )
{
    using namespace EDA_UNIT_UTILS::UI;

    struct CASE
    {
        wxString text;
        double   mm;
    };

    const std::vector<CASE> cases = {
        { "100e-3", 0.1 },
        { "2.5E-2 mm", 0.025 },
        { "2,5e+1", 25.0 },
        { "1e3mil", 25.4 },
        { "-1e-1in", -2.54 },
        // Unchanged
        { "100", 100.0 },
        { "-1.5 in", -38.1 },
        { "10e", 10.0 },
        { "10e-", 10.0 },
        { "", 0.0 },
    };

    for( const CASE& c : cases )
    {
        BOOST_TEST_CONTEXT( c.text )
        {
            BOOST_CHECK_EQUAL( ValueFromString( pcbIUScale, EDA_UNITS::MM, c.text ), pcbIUScale.mmToIU( c.mm ) );
        }
    }

    BOOST_CHECK_CLOSE( DoubleValueFromString( wxString( "25e-2" ) ), 0.25, 1e-9 );

    double iu = 0.0;
    BOOST_CHECK( DoubleValueFromString( pcbIUScale, "100e-3 mm", iu ) );
    BOOST_CHECK_CLOSE( iu, pcbIUScale.mmToIU( 0.1 ), 1e-9 );
}


// As it was before the digits were taken from the integer
static std::string referenceFormat( const EDA_IU_SCALE& aIuScale, int aValue, EDA_DATA_TYPE aDataType )
{
    double engUnits = aValue / EDA_UNIT_UTILS::GetScaleForInternalUnitType( aIuScale, aDataType );

    if( engUnits == 0.0 || fabs( engUnits ) > 0.0001 )
        return fmt::format( "{:.10g}", engUnits );

    std::string buf = fmt::format( "{:.10f}", engUnits );

    while( !buf.empty() && buf.back() == '0' )
        buf.pop_back();

    if( buf.back() == '.' )
        buf.pop_back();

    return buf;
}


/**
 * What is written to files must stay the same to the byte.
 */
BOOST_AUTO_TEST_CASE( FormatAgainstReference )
{
    const std::string locale = setlocale( LC_ALL, nullptr );
    std::mt19937      rng( 1 );
    std::vector<int>  values = { std::numeric_limits<int>::min(), std::numeric_limits<int>::min() + 1,
                                 std::numeric_limits<int>::max(), std::numeric_limits<int>::max() - 1 };

    for( int i = -120000; i <= 120000; ++i )
        values.push_back( i );

    for( int64_t power = 1; power < std::numeric_limits<int>::max(); power *= 10 )
    {
        for( int64_t i = -21; i <= 21; ++i )
        {
            if( std::abs( power * i ) < std::numeric_limits<int>::max() )
            {
                for( int offset : { -1, 0, 1 } )
                    values.push_back( static_cast<int>( power * i ) + offset );
            }
        }
    }

    for( int i = 0; i < 200000; ++i )
    {
        const int value = static_cast<int>( rng() );

        values.push_back( value );
        values.push_back( value % 300000000 / 1000 * 1000 );    // Like coordinates
    }

    // Has a decimal comma, if it is installed
    setlocale( LC_ALL, "de_DE.UTF-8" );

    for( const EDA_IU_SCALE& scale : { pcbIUScale, schIUScale, drawSheetIUScale, gerbIUScale, unityScale,
                                       EDA_IU_SCALE( 254.0 ) } )
    {
        for( EDA_DATA_TYPE type : { EDA_DATA_TYPE::DISTANCE, EDA_DATA_TYPE::TIME, EDA_DATA_TYPE::LENGTH_DELAY,
                                    EDA_DATA_TYPE::UNITLESS, EDA_DATA_TYPE::ANGLE } )
        {
            int differing = 0;

            for( int value : values )
            {
                const std::string expected = referenceFormat( scale, value, type );
                const std::string actual = EDA_UNIT_UTILS::FormatInternalUnits( scale, value, type );

                if( actual != expected && ++differing < 10 )
                    BOOST_ERROR( value << " at " << scale.IU_PER_MM << ": " << actual << ", not " << expected );
            }

            BOOST_CHECK_EQUAL( differing, 0 );
        }
    }

    setlocale( LC_ALL, locale.c_str() );
}


BOOST_AUTO_TEST_SUITE_END()
