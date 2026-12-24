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

#include <eda_base_frame.h>
#include <fmt/format.h>
#include <tool/actions.h>
#include <tool/tool_manager.h>

using namespace kiapi::common::commands;


static ApiResponseStatus errorStatus( ApiStatusCode aCode, const std::string& aMessage )
{
    ApiResponseStatus e;
    e.set_status( aCode );
    e.set_error_message( aMessage );
    return e;
}


HANDLER_RESULT<std::pair<KIID, wxString>>
API_HANDLER_EDITOR::undoRedoCommit( const types::ItemHeader& aHeader, const std::string& aId, const wxString& aMessage,
                                    bool aUndo )
{
    if( HANDLER_RESULT<std::optional<KIID>> valid = validateItemHeaderDocument( aHeader ); !valid )
        return tl::unexpected( valid.error() );

    const std::string verb = aUndo ? "undo" : "redo";

    if( !m_frame )
        return tl::unexpected( errorStatus( ApiStatusCode::AS_UNIMPLEMENTED,
                                            fmt::format( "{} is not available in headless mode", verb ) ) );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    // An open commit holds copies and pointers of items, which would no longer be true
    if( !m_commits.empty() )
        return tl::unexpected( errorStatus( ApiStatusCode::AS_BUSY,
                                            fmt::format( "cannot {} while a commit is open", verb ) ) );

    if( aId.empty() && aMessage.IsEmpty() )
        return tl::unexpected( errorStatus( ApiStatusCode::AS_BAD_REQUEST, "no commit id or message given" ) );

    const PICKED_ITEMS_LIST* command = m_frame->GetLastCommand( aUndo ? EDA_BASE_FRAME::UNDO_LIST
                                                                      : EDA_BASE_FRAME::REDO_LIST );

    if( !command )
        return tl::unexpected( errorStatus( ApiStatusCode::AS_BAD_REQUEST,
                                            fmt::format( "there is nothing to {}", verb ) ) );

    const KIID     id = command->GetId();
    const wxString message = command->GetDescription();
    const bool     matches = aId.empty() ? message == aMessage : id.AsStdString() == aId;

    if( !command->IsMadeByApi() || !matches )
    {
        return tl::unexpected( errorStatus(
                ApiStatusCode::AS_BAD_REQUEST,
                fmt::format( "that commit is not the next to {}, which is '{}', made {}", verb, message.utf8_string(),
                             command->IsMadeByApi()       ? "through the API (" + id.AsStdString() + ")"
                             : command->IsMadeOnOpening() ? std::string( "by KiCad on opening the file" )
                                                          : std::string( "by the user" ) ) ) );
    }

    m_frame->GetToolManager()->RunAction( aUndo ? ACTIONS::undo : ACTIONS::redo );

    const PICKED_ITEMS_LIST* moved = m_frame->GetLastCommand( aUndo ? EDA_BASE_FRAME::REDO_LIST
                                                                    : EDA_BASE_FRAME::UNDO_LIST );

    if( !moved || moved->GetId() != id )
        return tl::unexpected( errorStatus( ApiStatusCode::AS_BUSY,
                                            fmt::format( "the editor did not {} the commit now", verb ) ) );

    return std::make_pair( id, message );
}


bool API_HANDLER_EDITOR::isLastCommand( const KIID& aId ) const
{
    const PICKED_ITEMS_LIST* command = m_frame ? m_frame->GetLastCommand( EDA_BASE_FRAME::UNDO_LIST ) : nullptr;
    return command && command->GetId() == aId;
}


HANDLER_RESULT<UndoCommitResponse> API_HANDLER_EDITOR::handleUndoCommit( const HANDLER_CONTEXT<UndoCommit>& aCtx )
{
    HANDLER_RESULT<std::pair<KIID, wxString>> commit =
            undoRedoCommit( aCtx.Request.header(), aCtx.Request.id().value(),
                            wxString::FromUTF8( aCtx.Request.message() ), true );

    if( !commit )
        return tl::unexpected( commit.error() );

    UndoCommitResponse response;
    response.mutable_id()->set_value( commit->first.AsStdString() );
    response.set_message( commit->second.utf8_string() );
    return response;
}


HANDLER_RESULT<RedoCommitResponse> API_HANDLER_EDITOR::handleRedoCommit( const HANDLER_CONTEXT<RedoCommit>& aCtx )
{
    HANDLER_RESULT<std::pair<KIID, wxString>> commit =
            undoRedoCommit( aCtx.Request.header(), aCtx.Request.id().value(),
                            wxString::FromUTF8( aCtx.Request.message() ), false );

    if( !commit )
        return tl::unexpected( commit.error() );

    RedoCommitResponse response;
    response.mutable_id()->set_value( commit->first.AsStdString() );
    response.set_message( commit->second.utf8_string() );
    return response;
}


HANDLER_RESULT<UnsavedChangesResponse>
API_HANDLER_EDITOR::handleGetUnsavedChanges( const HANDLER_CONTEXT<GetUnsavedChanges>& aCtx )
{
    if( HANDLER_RESULT<bool> valid = validateDocument( aCtx.Request.document() ); !valid )
        return tl::unexpected( valid.error() );

    // The frames of the library editors have an undo list per tab
    if( thisDocumentType() != types::DOCTYPE_PCB && thisDocumentType() != types::DOCTYPE_SCHEMATIC )
        return tl::unexpected( errorStatus( ApiStatusCode::AS_UNIMPLEMENTED,
                                            "GetUnsavedChanges is for boards and schematics only" ) );

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    UnsavedChangesResponse response;

    if( !m_frame )
    {
        HANDLER_CONTEXT<GetDocumentModifiedState> state;
        *state.Request.mutable_document() = aCtx.Request.document();

        HANDLER_RESULT<GetDocumentModifiedStateResponse> modified = handleGetDocumentModifiedState( state );

        if( !modified )
            return tl::unexpected( modified.error() );

        response.set_other_api_changes( modified->state() == DocumentModifiedState::DMS_MODIFIED );
        return response;
    }

    const EDA_BASE_FRAME::UNSAVED_CHANGES unsaved = m_frame->GetUnsavedChanges();
    uint32_t                              byApi = 0;
    uint32_t                              byUser = 0;

    for( const PICKED_ITEMS_LIST* command : unsaved.commands )
    {
        UnsavedChange* change = response.add_changes();

        if( command->IsMadeByApi() )
            change->mutable_id()->set_value( command->GetId().AsStdString() );

        change->set_message( command->GetDescription().utf8_string() );
        change->set_by_api( unsaved.undone ? command->IsUndoneByApi() : command->IsMadeByApi() );
        change->set_undone( unsaved.undone );
        change->set_on_opening( !unsaved.undone && command->IsMadeOnOpening() );
        byApi += change->by_api();
        byUser += !change->by_api() && !change->on_opening();
    }

    response.set_api_change_count( byApi );
    response.set_user_change_count( byUser );
    response.set_other_api_changes( unsaved.otherByApi );
    response.set_other_user_changes( unsaved.otherByUser );
    response.set_other_opening_changes( unsaved.otherOnOpening );
    return response;
}
