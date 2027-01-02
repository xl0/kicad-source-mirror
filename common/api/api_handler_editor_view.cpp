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

#include <api/api_handler_editor.h>

#include <api/api_utils.h>
#include <api/person_at_work.h>
#include <class_draw_panel_gal.h>
#include <eda_draw_frame.h>
#include <fmt/format.h>
#include <gal/graphics_abstraction_layer.h>
#include <kiway.h>
#include <pgm_base.h>
#include <tool/action_manager.h>
#include <tool/tool_action.h>
#include <tool/tool_manager.h>
#include <view/view.h>

using namespace kiapi::common::commands;


HANDLER_RESULT<SetHighlightedNetsResponse>
API_HANDLER_EDITOR::handleSetHighlightedNets( const HANDLER_CONTEXT<SetHighlightedNets>& aCtx )
{
    const types::DocumentType ownType = thisDocumentType();

    if( ownType != types::DOCTYPE_PCB && ownType != types::DOCTYPE_SCHEMATIC )
        return tl::unexpected( MakeResponseStatus( AS_UNHANDLED, "" ) );

    if( aCtx.Request.has_document() )
    {
        if( HANDLER_RESULT<bool> valid = validateDocument( aCtx.Request.document() ); !valid )
            return tl::unexpected( valid.error() );
    }

    if( !m_frame )
    {
        return tl::unexpected( MakeResponseStatus( AS_UNIMPLEMENTED,
                                                   "SetHighlightedNets is not available in headless mode" ) );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    std::vector<std::pair<types::DocumentType, EDA_DRAW_FRAME*>> editors = {
        { ownType, static_cast<EDA_DRAW_FRAME*>( m_frame ) }
    };

    if( !aCtx.Request.has_document() )
    {
        const bool    board = ownType == types::DOCTYPE_PCB;
        KIWAY_PLAYER* other = m_frame->Kiway().Player( board ? FRAME_SCH : FRAME_PCB_EDITOR, false );

        if( other )
        {
            if( !other->IsEnabled() || !other->CanAcceptApiCommands() )
            {
                return tl::unexpected( MakeResponseStatus( AS_BUSY, "the other editor is busy and cannot highlight "
                                                                    "nets right now" ) );
            }

            editors.emplace_back( board ? types::DOCTYPE_SCHEMATIC : types::DOCTYPE_PCB,
                                  static_cast<EDA_DRAW_FRAME*>( other ) );
        }
    }

    std::vector<wxString> names;

    for( const std::string& name : aCtx.Request.net_names() )
        names.emplace_back( wxString::FromUTF8( name ) );

    std::vector<std::vector<wxString>> found;
    bool                               any = names.empty();

    for( const auto& [type, editor] : editors )
    {
        found.push_back( editor->FindNetsToHighlight( names ) );
        any |= !found.back().empty();
    }

    if( !any )
        return tl::unexpected( MakeResponseStatus( AS_BAD_REQUEST, "none of the nets is in the document" ) );

    SetHighlightedNetsResponse response;

    for( size_t ii = 0; ii < editors.size(); ++ii )
    {
        editors[ii].second->HighlightNets( found[ii] );

        DocumentHighlight* highlight = response.add_documents();
        highlight->set_type( editors[ii].first );

        for( const wxString& name : found[ii] )
            highlight->add_net_names( name.utf8_string() );
    }

    return response;
}


HANDLER_RESULT<EditorViewResponse>
API_HANDLER_EDITOR::handleGetEditorView( const HANDLER_CONTEXT<GetEditorView>& aCtx )
{
    if( HANDLER_RESULT<bool> valid = validateDocument( aCtx.Request.document() ); !valid )
        return tl::unexpected( valid.error() );

    if( !m_frame )
    {
        return tl::unexpected( MakeResponseStatus( AS_UNIMPLEMENTED,
                                                   "GetEditorView is not available in headless mode" ) );
    }

    // Not checked for busy: this reads nothing of the document that an operation could be changing
    EDA_DRAW_FRAME* editor = static_cast<EDA_DRAW_FRAME*>( m_frame );
    const BOX2I     area = BOX2ISafe( editor->GetCanvas()->GetView()->GetViewport() );
    const double    zoom = editor->GetCanvas()->GetGAL()->GetZoomFactor();

    EditorViewResponse response;
    PackBox2( *response.mutable_visible_area(), area, getIuScale() );
    response.set_zoom( zoom );
    response.set_active_tool( editor->CurrentToolName() );
    response.set_window_active( editor->IsActive() );
    response.set_seconds_since_input( Pgm().SecondsSinceInput() );

    std::string details = describeView( response );

    if( const TOOL_ACTION* tool = editor->GetToolManager()->GetActionManager()->FindAction( response.active_tool() ) )
        details += fmt::format( "Active tool: {}\n", tool->GetFriendlyName().utf8_string() );

    const EDA_IU_SCALE& scale = getIuScale();

    EDA_BASE_FRAME* where = m_frame;

    if( const std::optional<BEGUN_WORK> work = whatIsInTheWay( where ) )
    {
        response.set_busy_with( work->clause );
        details += fmt::format( "No edit can go in now: {}\n", work->clause );
    }

    response.set_text( fmt::format( "{}Visible area: x {:.2f} to {:.2f} mm, y {:.2f} to {:.2f} mm\nZoom: {:.2f}\n{}",
                                    details, scale.IUTomm( area.GetLeft() ), scale.IUTomm( area.GetRight() ),
                                    scale.IUTomm( area.GetTop() ), scale.IUTomm( area.GetBottom() ), zoom,
                                    response.window_active() ? "The window has the keyboard focus\n" : "" ) );
    return response;
}
