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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <boost/test/unit_test.hpp>

#include <wx/debug.h>


struct WX_CHECK_FIXTURE
{
    WX_CHECK_FIXTURE() : m_previous( wxSetAssertHandler( nullptr ) ) {}
    ~WX_CHECK_FIXTURE() { wxSetAssertHandler( m_previous ); }

    wxAssertHandler_t m_previous;
};


/**
 * The macros must act on the loop around them, see include/wx_compat/wx/debug.h
 */
BOOST_FIXTURE_TEST_SUITE( WxCheck, WX_CHECK_FIXTURE )


BOOST_AUTO_TEST_CASE( ContinueSkips )
{
    int passed = 0;

    for( bool valid : { false, true, false } )
    {
        wxCHECK2( valid, continue );
        ++passed;
    }

    for( bool valid : { false, true, false } )
    {
        wxCHECK2_MSG( valid, continue, wxS( "invalid" ) );
        ++passed;
    }

    BOOST_CHECK_EQUAL( passed, 2 );
}


BOOST_AUTO_TEST_CASE( BreakLeaves )
{
    int passed = 0;

    for( bool valid : { true, false, true } )
    {
        wxCHECK2( valid, break );
        ++passed;
    }

    BOOST_CHECK_EQUAL( passed, 1 );
}


BOOST_AUTO_TEST_SUITE_END()
