/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers.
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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_connected_item.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <settings/settings_manager.h>


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24280
//
// The board has three diff pairs under one rule with a gap of 0.1 to 0.125 mm and up to 5 mm uncoupled:
//   FANOUT  the tracks run in parallel at the pads, too far apart, but for less than 5 mm in all
//   LONG    the same for more than 5 mm
//   NARROW  short, with a gap below the minimum
BOOST_AUTO_TEST_CASE( DRCDiffPairGapWithinUncoupledLength )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue24280/issue24280", board );

    BOARD_DESIGN_SETTINGS&  bds = board->GetDesignSettings();
    std::map<wxString, int> gapErrors;
    std::map<wxString, int> uncoupledErrors;

    bds.m_DRCEngine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                 const std::function<void( PCB_MARKER* )>& aPathGenerator )
            {
                if( aItem->GetErrorCode() != DRCE_DP_GAP_OUT_OF_RANGE
                    && aItem->GetErrorCode() != DRCE_DP_UNCOUPLED_LENGTH_TOO_LONG )
                {
                    return;
                }

                BOARD_ITEM* item = board->ResolveItem( aItem->GetMainItemID() );
                wxString    pair = static_cast<BOARD_CONNECTED_ITEM*>( item )->GetNetname().BeforeLast( '_' );

                if( aItem->GetErrorCode() == DRCE_DP_GAP_OUT_OF_RANGE )
                    gapErrors[pair]++;
                else
                    uncoupledErrors[pair]++;
            } );

    bds.m_DRCEngine->RunTests( EDA_UNITS::MM, REPORT_ALL_TRACK_ERRORS, !CHECK_PARITY, nullptr );

    BOOST_CHECK_EQUAL( gapErrors["/FANOUT"], 0 );
    BOOST_CHECK_EQUAL( uncoupledErrors["/FANOUT"], 0 );

    // Too long: the parts which are too far apart are listed, once for each end
    BOOST_CHECK_EQUAL( gapErrors["/LONG"], 2 );
    BOOST_CHECK_EQUAL( uncoupledErrors["/LONG"], 1 );

    // The minimum gap does not depend on the uncoupled length
    BOOST_CHECK_EQUAL( gapErrors["/NARROW"], 1 );
    BOOST_CHECK_EQUAL( uncoupledErrors["/NARROW"], 0 );
}
