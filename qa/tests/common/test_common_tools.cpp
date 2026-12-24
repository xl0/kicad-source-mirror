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

#include <eda_units.h>
#include <tool/common_tools.h>
#include <tool/selection.h>
#include <view/view_controls.h>


BOOST_AUTO_TEST_SUITE( CommonTools )


/**
 * Arrow keys must step moved items from where they are, not from the mouse pointer, which is only at the
 * nearest pixel, or elsewhere after panning.
 *
 * https://gitlab.com/kicad/code/kicad/-/issues/24054
 */
BOOST_AUTO_TEST_CASE( ArrowKeyOriginDuringMove )
{
    const VECTOR2D mouse( 100196330.9, 102196942.5 );
    const VECTOR2D keyboard( 100200000, 102600000 );
    const VECTOR2I reference( 100100000, 102600000 );

    KIGFX::VC_SETTINGS settings;
    settings.Reset();

    SELECTION selection;

    // Nothing is being moved: free cursor movement
    BOOST_CHECK_EQUAL( COMMON_TOOLS::GetArrowKeyOrigin( settings, selection, mouse ), mouse );

    // First arrow key of a move
    selection.SetReferencePoint( reference );
    BOOST_CHECK_EQUAL( COMMON_TOOLS::GetArrowKeyOrigin( settings, selection, mouse ), VECTOR2D( reference ) );

    // Following arrow keys
    settings.m_lastKeyboardCursorPositionValid = true;
    settings.m_lastKeyboardCursorPosition = keyboard;
    BOOST_CHECK_EQUAL( COMMON_TOOLS::GetArrowKeyOrigin( settings, selection, mouse ), keyboard );
}


BOOST_AUTO_TEST_SUITE_END()
