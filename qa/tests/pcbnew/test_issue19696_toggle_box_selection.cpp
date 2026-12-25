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
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <algorithm>

#include <board.h>
#include <pcb_track.h>
#include <pcb_view.h>
#include <tools/pcb_selection_tool.h>


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/19696
 *
 * A track is on several view layers (copper, net name, clearance, ...), and a view query returns
 * it once for each. A box selection with the toggle modifier flipped it as many times, so that
 * tracks found an even number of times did not change.
 */
BOOST_AUTO_TEST_CASE( Issue19696ToggleBoxSelectionTakesItemsOnce )
{
    // view must outlive board so board items unregister from a live view at teardown.
    KIGFX::PCB_VIEW view;
    BOARD           board;

    std::vector<BOARD_ITEM*> tracks;

    for( int i = 0; i < 3; ++i )
    {
        PCB_TRACK* track = new PCB_TRACK( &board );
        track->SetLayer( i == 1 ? B_Cu : F_Cu );
        track->SetWidth( 250000 );
        track->SetStart( { 0, i * 1000000 } );
        track->SetEnd( { 5000000, i * 1000000 } );
        board.Add( track );
        view.Add( track );
        tracks.push_back( track );
    }

    std::vector<KIGFX::VIEW::LAYER_ITEM_PAIR> candidates;
    view.Query( BOX2I( { 1000000, -1000000 }, { 1000000, 4000000 } ), candidates );

    BOOST_REQUIRE_GT( candidates.size(), tracks.size() );

    std::vector<BOARD_ITEM*> items = PCB_SELECTION_TOOL::UniqueBoardItems( candidates );

    BOOST_CHECK_EQUAL( items.size(), tracks.size() );

    for( BOARD_ITEM* track : tracks )
        BOOST_CHECK_EQUAL( std::count( items.begin(), items.end(), track ), 1 );
}
