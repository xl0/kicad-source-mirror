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
#include <pcbnew_utils/board_test_utils.h>
#include <settings/settings_manager.h>

#include <board.h>
#include <board_commit.h>
#include <generators/pcb_tuning_pattern.h>
#include <tool/edit_points.h>
#include <tool/tool_manager.h>
#include <tools/generator_tool.h>
#include <tools/pcb_actions.h>


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26320
 *
 * A handle drag that leaves no room for a meander must not flatten the pattern.
 */
BOOST_AUTO_TEST_CASE( TuningPatternSurvivesHandleDrag )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    KI_TEST::LoadBoard( settingsManager, "issue17971/issue17971", board );
    BOOST_REQUIRE( board );

    TOOL_MANAGER    mgr;
    GENERATOR_TOOL* tool = new GENERATOR_TOOL();

    mgr.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
    mgr.RegisterTool( tool );

    PCB_TUNING_PATTERN& pattern = static_cast<PCB_TUNING_PATTERN&>( KI_TEST::RequireBoardItemWithTypeAndId(
            *board, PCB_GENERATOR_T, KIID( "24d674f0-f4fd-411b-8bf7-cc6e9297d826" ) ) );

    const VECTOR2I origin = pattern.GetPosition();
    const VECTOR2I end = pattern.GetEnd();

    // Drag the end handle to aEnd
    auto dragEnd =
            [&]( const VECTOR2I& aEnd )
            {
                tool->Reset( TOOL_BASE::RUN );

                BOARD_COMMIT commit( tool );
                EDIT_POINTS  points( &pattern );

                pattern.EditStart( tool, board.get(), &commit );
                pattern.MakeEditPoints( points );
                points.Point( 1 ).SetPosition( points.Point( 1 ).GetPosition() + aEnd - pattern.GetEnd() );
                pattern.UpdateFromEditPoints( points );
                BOOST_CHECK( pattern.Update( tool, board.get(), &commit ) );

                TOOL_EVENT finish = PCB_ACTIONS::genFinishEdit.MakeEvent();
                finish.SetCommit( &commit );
                finish.SetParameter<PCB_GENERATOR*>( &pattern );
                tool->GenEditAction( finish );
                commit.Push( wxEmptyString, SKIP_UNDO );
            };

    const VECTOR2I shorter = end + ( origin - end ).Resize( pcbIUScale.mmToIU( 0.5 ) );

    dragEnd( origin + ( end - origin ).Resize( pcbIUScale.mmToIU( 0.3 ) ) );
    BOOST_CHECK( pattern.HasMeanders() );
    BOOST_CHECK_EQUAL( pattern.GetEnd(), end );

    // A drag that leaves room still changes the pattern
    dragEnd( shorter );
    BOOST_CHECK( pattern.HasMeanders() );
    BOOST_CHECK_NE( pattern.GetEnd(), end );

    tool->Reset( TOOL_BASE::SHUTDOWN );
}
