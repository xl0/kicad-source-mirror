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
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */


#include <api/person_at_work.h>

#include <algorithm>
#include <array>

#include <eda_draw_frame.h>
#include <fmt/format.h>
#include <tool/action_manager.h>
#include <tool/action_menu.h>
#include <tool/actions.h>
#include <tool/conditional_menu.h>
#include <tool/selection_tool.h>
#include <tool/tool_action.h>
#include <tool/tool_event.h>
#include <tool/tool_manager.h>
#include <view/view_controls.h>

#include <wx/statusbr.h>
#include <wx/time.h>


template <size_t N>
static bool isOneOf( const std::string& aAction, const std::array<const char*, N>& aParts )
{
    return std::ranges::any_of( aParts,
                                [&]( const char* aPart )
                                {
                                    return aAction.find( aPart ) != std::string::npos;
                                } );
}


/// Tools that have something in hand as soon as they are on, or don't show it the way workInHand() goes by, or that ask for
/// something when they start and so can't be put down and taken up unnoticed
static bool alwaysBegun( const std::string& aAction )
{
    static constexpr std::array parts = { "InteractiveMove.", "mportGraphics", "placeImportedGraphics", "enumeratePads",
                                          "SpreadTracks", "DiffPhaseSkew", "MatchProperties.", "ConstraintEditor.",
                                          "Picker.select", "interactiveOffsetTool", "InspectionTool.",
                                          "selectNewGroupMember", "selectReferencePoint", "DesignBlock",
                                          "importSheet", "drawSheetFromFile", "InteractiveDrawing.viaStack" };

    return isOneOf( aAction, parts );
}


/// Tools that keep no item of the document, but something on the screen for the person to read
static bool leftAlone( const std::string& aAction )
{
    static constexpr std::array parts = { "measureTool", "localRatsnestTool" };

    return isOneOf( aAction, parts );
}


static std::string editorName( const EDA_BASE_FRAME& aFrame )
{
    switch( aFrame.GetFrameType() )
    {
    case FRAME_PCB_EDITOR:       return "the PCB editor";
    case FRAME_SCH:              return "the schematic editor";
    case FRAME_FOOTPRINT_EDITOR: return "the footprint editor";
    case FRAME_SCH_SYMBOL_EDITOR: return "the symbol editor";
    default:                     return "KiCad";
    }
}


/// What the tool makes, by a part of its action's name.  The first that fits
static std::string thingOf( const std::string& aAction )
{
    static constexpr std::pair<const char*, const char*> things[] = {
        { "InteractiveMove", "a move" },       { "InteractiveRouter", "a track" },   { "LengthTuner", "a length tuning" },
        { "measureTool", "a measurement" },    { "zoneCutout", "a zone cutout" },    { "ruleArea", "a rule area" },
        { "RuleArea", "a rule area" },         { "Zone", "a zone outline" },         { ".zone", "a zone outline" },
        { "drawWires", "a wire" },             { "drawBuses", "a bus" },             { "unfoldBus", "a wire" },
        { "imension", "a dimension" },         { "leader", "a dimension" },          { "able", "a table" },
        { "extbox", "a text box" },            { "extBox", "a text box" },           { "ext", "a text" },
        { "Label", "a label" },                { "SheetPin", "a sheet pin" },        { "Sheet", "a sheet" },
        { "ymbol", "a symbol" },               { "ootprint", "a footprint" },        { "mage", "a picture" },
        { "viaStack", "a stack of vias" },     { "GridItem", "a sub-grid" },        { "olygon", "a polygon" },             { "ectangle", "a rectangle" },        { "ircle", "a circle" },
        { "llipse", "an ellipse" },            { "ezier", "a curve" },               { "rc", "an arc" },
        { "ine", "a line" }
    };

    for( const auto& [part, thing] : things )
    {
        if( aAction.find( part ) != std::string::npos )
            return thing;
    }

    return "something";
}


/**
 * By convention a tool keeps the pointer inside the canvas, or lets the view pan at its edge, from when something is begun
 * until it is done or canceled.  That is what the person sees and feels, so it is kept right.
 */
static bool workInHand( const TOOL_MANAGER& aManager )
{
    for( const auto& [tool, controls] : aManager.GetRunningTools() )
    {
        // Its box to select with disturbs nothing
        if( dynamic_cast<SELECTION_TOOL*>( tool ) )
            continue;

        if( controls.m_cursorCaptured || controls.m_autoPanEnabled )
            return true;
    }

    return false;
}


std::optional<BEGUN_WORK> WorkBegunInCanvas( const EDA_DRAW_FRAME& aFrame )
{
    const TOOL_MANAGER* manager = aFrame.GetToolManager();

    if( !manager )
        return std::nullopt;

    const bool on = !aFrame.ToolStackIsEmpty();

    // The menu of what can be done with the selection disturbs nothing, unlike one that offers items to choose from
    if( const ACTION_MENU* menu = manager->GetOpenContextMenu(); menu && ( on || !dynamic_cast<const CONDITIONAL_MENU*>( menu ) ) )
    {
        return BEGUN_WORK{ fmt::format( "{} has a menu open: choose there or press Esc", editorName( aFrame ) ),
                           _( "the open menu is closed" ) };
    }

    const std::string action = aFrame.CurrentToolName();

    if( !workInHand( *manager ) && !( on && alwaysBegun( action ) ) )
        return std::nullopt;

    if( !on )
    {
        return BEGUN_WORK{ fmt::format( "{} has something begun, dragged by a corner or handle: let go of it or press Esc there",
                                        editorName( aFrame ) ),
                           _( "what you are dragging is let go" ) };
    }

    const TOOL_ACTION* tool = manager->GetActionManager()->FindAction( action );
    const wxString     name = tool ? tool->GetFriendlyName() : wxString( action );

    return BEGUN_WORK{ fmt::format( "{} has {} begun ('{}'): finish it or press Esc there", editorName( aFrame ),
                                    thingOf( action ), name.utf8_string() ),
                       wxString::Format( _( "'%s' is finished, or canceled with Esc" ), name ) };
}


TOOL_PUT_DOWN::TOOL_PUT_DOWN( EDA_BASE_FRAME* aFrame )
{
    if( !aFrame || !aFrame->GetToolManager() || aFrame->ToolStackIsEmpty() || leftAlone( aFrame->CurrentToolName() )
        || WorkBegunInCanvas( *static_cast<EDA_DRAW_FRAME*>( aFrame ) ) )
    {
        return;
    }

    m_frame = aFrame;
    m_action = aFrame->CurrentToolName();

    // Not by an event, as the selection tool would take that, too, and clear what is highlighted
    for( const auto& [tool, controls] : aFrame->GetToolManager()->GetRunningTools() )
    {
        if( aFrame->ToolStackIsEmpty() )
            break;

        if( !dynamic_cast<SELECTION_TOOL*>( tool ) && tool->GetName().find( "PointEditor" ) == std::string::npos )
            aFrame->GetToolManager()->ShutdownTool( tool );
    }
}


TOOL_PUT_DOWN::~TOOL_PUT_DOWN()
{
    if( !m_frame || m_frame->IsBeingDeleted() || !m_frame->ToolStackIsEmpty() )
        return;

    TOOL_MANAGER* manager = m_frame->GetToolManager();

    if( const TOOL_ACTION* action = manager->GetActionManager()->FindAction( m_action ) )
    {
        // As TOOLS_HOLDER::PopTool() does for the tool below
        TOOL_EVENT event = action->MakeEvent();
        event.SetHasPosition( false );
        event.SetReactivate( true );
        manager->ProcessEvent( event );
    }
}


AGENT_WAITS_NOTICE::~AGENT_WAITS_NOTICE()
{
    hide();
}


void AGENT_WAITS_NOTICE::Refused( EDA_BASE_FRAME& aFrame, const wxString& aUntil )
{
    m_last = wxGetUTCTimeMillis();

    if( m_first == 0 )
        m_first = m_last;

    if( m_frame.get() != &aFrame )
    {
        hide();
        m_frame = &aFrame;
    }

    m_text = wxString::Format( _( "An agent waits to edit until %s." ), aUntil );

    if( !IsRunning() )
        Start( 250 );
}


void AGENT_WAITS_NOTICE::Done()
{
    hide();
    Stop();
    m_first = 0;
}


void AGENT_WAITS_NOTICE::Notify()
{
    const wxLongLong now = wxGetUTCTimeMillis();

    // Those that wait try again several times a second
    if( !m_frame || now - m_last > 2500 )
        return Done();

    if( now - m_first < 1000 || !m_frame->GetStatusBar() )
        return;

    // Other messages come and go there, such as the help for a button
    if( const wxString text = m_frame->GetStatusBar()->GetStatusText(); text != m_text )
    {
        if( !m_shown )
            m_covered = text;

        m_shown = true;
        m_frame->SetStatusText( m_text );
    }
}


void AGENT_WAITS_NOTICE::hide()
{
    if( m_shown && m_frame && m_frame->GetStatusBar() && m_frame->GetStatusBar()->GetStatusText().StartsWith( m_text ) )
        m_frame->SetStatusText( m_covered );

    m_shown = false;
}
