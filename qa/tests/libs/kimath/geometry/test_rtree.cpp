/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#include <boost/test/unit_test.hpp>

#include <geometry/rtree.h>

#include <climits>
#include <cstdint>
#include <random>
#include <set>


BOOST_AUTO_TEST_SUITE( RTreeLegacy )


/**
 * Volumes of integer boxes must not overflow, or splitting a node drops entries.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25813
 */
BOOST_AUTO_TEST_CASE( IntegerCoordinatesKeepAllEntries )
{
    const int               lo[] = { INT_MIN, INT_MIN };
    const int               hi[] = { INT_MAX, INT_MAX };
    const size_t            entries = 2000;
    std::mt19937            rng( 25813 );
    RTree<intptr_t, int, 2> tree;

    for( size_t i = 0; i < entries; ++i )
    {
        const int min[] = { static_cast<int>( rng() % 1000000 ), static_cast<int>( rng() % 1000000 ) };
        const int max[] = { min[0] + 10000, min[1] + 10000 };

        tree.Insert( min, max, static_cast<intptr_t>( i ) );
    }

    std::set<intptr_t> found;

    auto visitor =
            [&]( const intptr_t& aId )
            {
                found.insert( aId );
                return true;
            };

    tree.Search( lo, hi, visitor );
    BOOST_CHECK_EQUAL( found.size(), entries );
}


BOOST_AUTO_TEST_SUITE_END()
