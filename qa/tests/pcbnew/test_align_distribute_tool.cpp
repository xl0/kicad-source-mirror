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

#include <board.h>
#include <pcb_track.h>
#include <tools/align_distribute_tool.h>


BOOST_AUTO_TEST_SUITE( AlignDistributeTool )


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26339
//
// The distribute commands refuse to run if a locked item would have to move. The outermost items
// stay where they are, so they must not be among the moves, or locking them blocks the command.
BOOST_AUTO_TEST_CASE( OutermostItemsAreNotMoved )
{
    BOARD board;

    auto addVia =
            [&]( const VECTOR2I& aPos, bool aLocked )
            {
                PCB_VIA* via = new PCB_VIA( &board );
                via->SetPosition( aPos );
                via->SetWidth( PADSTACK::ALL_LAYERS, 100000 );
                via->SetLocked( aLocked );
                board.Add( via );
                return via;
            };

    // Not in order of position; equally spaced already in Y
    PCB_VIA* last = addVia( { 9000000, 2000000 }, true );
    PCB_VIA* first = addVia( { 0, 0 }, true );
    PCB_VIA* middle = addVia( { 1000000, 1000000 }, false );

    for( bool byGaps : { false, true } )
    {
        BOOST_TEST_CONTEXT( ( byGaps ? "gaps" : "centers" ) )
        {
            std::vector<std::pair<BOARD_ITEM*, BOX2I>> items;

            for( PCB_VIA* via : { last, first, middle } )
                items.emplace_back( via, via->GetBoundingBox() );

            auto getMoves = byGaps ? &ALIGN_DISTRIBUTE_TOOL::GetMovesForDistributeGaps
                                   : &ALIGN_DISTRIBUTE_TOOL::GetMovesForDistributeCenters;

            std::vector<std::pair<BOARD_ITEM*, VECTOR2I>> moves = getMoves( true, items );

            BOOST_REQUIRE_EQUAL( moves.size(), 1 );
            BOOST_CHECK( moves[0].first == middle );
            BOOST_CHECK_EQUAL( moves[0].second, VECTOR2I( 3500000, 0 ) );

            // Items which are in the right place already do not move either
            BOOST_CHECK( getMoves( false, items ).empty() );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
