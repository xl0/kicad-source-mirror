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
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <boost/test/unit_test.hpp>

#include <tool/edit_points.h>
#include <tool/tool_interactive.h>
#include <tool/tool_manager.h>
#include <tool/tools_holder.h>
#include <pcb_base_frame.h>
#include <tools/pcb_actions.h>
#include <tools/pcb_tool_base.h>
#include <tools/pcb_point_editor.h>


namespace
{
/// Keeps the last corner command as the tools receive it.
class COMMAND_RECORDER_TOOL : public TOOL_INTERACTIVE
{
public:
    COMMAND_RECORDER_TOOL() :
            TOOL_INTERACTIVE( "test.commandRecorder" )
    {
    }

    void Reset( RESET_REASON aReason ) override {}

    int Record( const TOOL_EVENT& aEvent )
    {
        m_event = aEvent;
        return 0;
    }

    TOOL_EVENT m_event;

private:
    void setTransitions() override
    {
        Go( &COMMAND_RECORDER_TOOL::Record, PCB_ACTIONS::pointEditorRemoveCorner.MakeEvent() );
    }
};


class TEST_TOOLS_HOLDER : public TOOLS_HOLDER
{
public:
    void SetDoImmediateActions( bool aImmediate ) { m_immediateActions = aImmediate; }

    wxWindow* GetToolCanvas() const override { return nullptr; }
};
} // namespace


/**
 * A corner command from a toolbar arrives with the mouse away from every corner, so it works on the
 * corner that was clicked last. A hotkey works on the corner under the mouse, also with the preference
 * "First hotkey selects tool".
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24295
 */
BOOST_AUTO_TEST_CASE( PointEditorActiveCornerForToolbarCommand )
{
    EDIT_POINTS points( nullptr );
    points.AddPoint( VECTOR2I( 0, 0 ) );
    points.AddPoint( VECTOR2I( 1000000, 0 ) );
    points.Point( 1 ).SetActive();

    TEST_TOOLS_HOLDER      holder;
    TOOL_MANAGER           mgr;
    COMMAND_RECORDER_TOOL* tool = new COMMAND_RECORDER_TOOL();

    mgr.SetEnvironment( nullptr, nullptr, nullptr, nullptr, &holder );
    mgr.RegisterTool( tool );
    mgr.ResetTools( TOOL_BASE::RUN );

    for( bool immediate : { true, false } )
    {
        BOOST_TEST_CONTEXT( "immediate actions: " << immediate )
        {
            holder.SetDoImmediateActions( immediate );

            TOOL_EVENT hotkeyEvent = PCB_ACTIONS::pointEditorRemoveCorner.MakeEvent();
            hotkeyEvent.SetMousePosition( points.Point( 0 ).GetPosition() );
            mgr.ProcessEvent( hotkeyEvent );

            BOOST_REQUIRE( tool->m_event.IsAction( &PCB_ACTIONS::pointEditorRemoveCorner ) );
            BOOST_CHECK( !PCB_POINT_EDITOR::ActiveCorner( tool->m_event, &points ) );

            TOOL_EVENT toolbarEvent = PCB_ACTIONS::pointEditorRemoveCorner.MakeEvent();
            toolbarEvent.SetHasPosition( false );
            mgr.ProcessEvent( toolbarEvent );

            BOOST_CHECK( PCB_POINT_EDITOR::ActiveCorner( tool->m_event, &points ) == &points.Point( 1 ) );
        }
    }
}
