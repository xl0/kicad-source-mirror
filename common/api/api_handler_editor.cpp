/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Jon Evans <jon@craftyjon.com>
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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <api/api_handler_editor.h>
#include <wx/app.h>
#include <wx/evtloop.h>

#include <api/api_change_scope.h>
#include <api/api_enums.h>
#include <api/api_server.h>
#include <api/api_utils.h>
#include <api/person_at_work.h>
#include <api/board/board_types.pb.h>
#include <api/schematic/schematic_types.pb.h>
#include <base_screen.h>
#include <dialog_shim.h>
#include <eda_draw_frame.h>
#include <eda_group.h>
#include <eda_item.h>
#include <live_files.h>
#include <fmt/ranges.h>
#include <title_block.h>
#include <tool/tool_dispatcher.h>
#include <tool/tool_manager.h>
#include <tracked_files.h>
#include <wx/wx.h>

using namespace kiapi::common::commands;


API_HANDLER_EDITOR::API_HANDLER_EDITOR( EDA_BASE_FRAME* aFrame ) :
        API_HANDLER(),
        m_frame( aFrame )
{
    registerHandler<BeginCommit, BeginCommitResponse>( &API_HANDLER_EDITOR::handleBeginCommit );
    registerHandler<EndCommit, EndCommitResponse>( &API_HANDLER_EDITOR::handleEndCommit );
    registerHandler<ApplyEdits, ApplyEditsResponse>( &API_HANDLER_EDITOR::handleApplyEdits );
    registerHandler<UndoCommit, UndoCommitResponse>( &API_HANDLER_EDITOR::handleUndoCommit );
    registerHandler<RedoCommit, RedoCommitResponse>( &API_HANDLER_EDITOR::handleRedoCommit );
    registerHandler<GetUnsavedChanges, UnsavedChangesResponse>( &API_HANDLER_EDITOR::handleGetUnsavedChanges );
    registerHandler<GetChangesSince, ChangesSinceResponse>( &API_HANDLER_EDITOR::handleGetChangesSince, true );
    registerHandler<SetHighlightedNets, SetHighlightedNetsResponse>( &API_HANDLER_EDITOR::handleSetHighlightedNets );
    registerHandler<GetEditorView, EditorViewResponse>( &API_HANDLER_EDITOR::handleGetEditorView );
    registerHandler<CreateItems, CreateItemsResponse>( &API_HANDLER_EDITOR::handleCreateItems, false, true );
    registerHandler<UpdateItems, UpdateItemsResponse>( &API_HANDLER_EDITOR::handleUpdateItems, false, true );
    registerHandler<DeleteItems, DeleteItemsResponse>( &API_HANDLER_EDITOR::handleDeleteItems, false, true );
    registerHandler<HitTest, HitTestResponse>( &API_HANDLER_EDITOR::handleHitTest );
    registerHandler<GetDocumentModifiedState, GetDocumentModifiedStateResponse>(
            &API_HANDLER_EDITOR::handleGetDocumentModifiedState );
    registerHandler<ConvertDocument, google::protobuf::Empty>( &API_HANDLER_EDITOR::handleConvertDocument );
    registerHandler<GetTitleBlockInfo, types::TitleBlockInfo>( &API_HANDLER_EDITOR::handleGetTitleBlockInfo );
    registerHandler<SetTitleBlockInfo, google::protobuf::Empty>( &API_HANDLER_EDITOR::handleSetTitleBlockInfo );
}


API_HANDLER_EDITOR::~API_HANDLER_EDITOR() = default;


HANDLER_RESULT<BeginCommitResponse> API_HANDLER_EDITOR::handleBeginCommit(
        const HANDLER_CONTEXT<BeginCommit>& aCtx )
{
    // Before 11.0, commit requests had no header so we assume they are for the PCB editor
    if( aCtx.Request.has_header() )
    {
        HANDLER_RESULT<std::optional<KIID>> valid = validateItemHeaderDocument( aCtx.Request.header() );

        if( !valid )
            return tl::unexpected( valid.error() );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( m_commits.count( aCtx.ClientName ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "the client {} already has a commit in progress",
                                          aCtx.ClientName ) );
        return tl::unexpected( e );
    }

    wxASSERT( !m_activeClients.count( aCtx.ClientName ) );

    KIID id;
    beginCommit( aCtx.ClientName, id );

    BeginCommitResponse response;
    response.mutable_id()->set_value( id.AsStdString() );
    return response;
}


void API_HANDLER_EDITOR::beginCommit( const std::string& aClientName, const KIID& aId )
{
    if( m_frame )
        m_frame->NoteChangesSoFar();

    m_commits[aClientName] = std::make_pair( aId, createCommit() );
    m_commitTimesUnmodified[aClientName] = timesUnmodified();

    m_activeClients.insert( aClientName );
    m_endedCommits.erase( { aClientName, connection() } );
    m_commitUsed[aClientName] = std::chrono::steady_clock::now();
    m_commitConnections[aClientName] = connection();
}


HANDLER_RESULT<EndCommitResponse> API_HANDLER_EDITOR::handleEndCommit(
        const HANDLER_CONTEXT<EndCommit>& aCtx )
{
    // Before 11.0, commit requests had no header so we assume they are for the PCB editor
    if( aCtx.Request.has_header() )
    {
        HANDLER_RESULT<std::optional<KIID>> valid = validateItemHeaderDocument( aCtx.Request.header() );

        if( !valid )
            return tl::unexpected( valid.error() );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( std::optional<std::string> reason = refusal( aCtx.ClientName ) )
    {
        m_endedCommits.erase( { aCtx.ClientName, connection() } );

        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( *reason );
        return tl::unexpected( e );
    }

    if( !m_commits.count( aCtx.ClientName ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "the client {} does not has a commit in progress",
                                          aCtx.ClientName ) );
        return tl::unexpected( e );
    }

    wxASSERT( m_activeClients.count( aCtx.ClientName ) );

    const std::pair<KIID, std::unique_ptr<COMMIT>>& pair = m_commits.at( aCtx.ClientName );
    const KIID& id = pair.first;

    EndCommitResponse response;

    // Do not check IDs with drop; it is a safety net in case the id was lost on the client side
    switch( aCtx.Request.action() )
    {
    case kiapi::common::commands::CMA_DROP:
    {
        m_activeClients.erase( aCtx.ClientName );
        dropCommit( aCtx.ClientName );
        break;
    }

    case kiapi::common::commands::CMA_COMMIT:
    {
        if( aCtx.Request.id().value().compare( id.AsStdString() ) != 0 )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( fmt::format( "the id {} does not match the commit in progress",
                                              aCtx.Request.id().value() ) );
            return tl::unexpected( e );
        }

        const wxString message( aCtx.Request.message().c_str(), wxConvUTF8 );

        if( !aCtx.Request.refill_zones() )
        {
            pushCurrentCommit( aCtx.ClientName, message );
        }
        else if( std::optional<bool> filled = pushAndRefillZones( aCtx.ClientName, message ) )
        {
            response.set_zones_stale( !*filled );
        }
        else
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( "refill_zones is for boards only; the commit is still open" );
            return tl::unexpected( e );
        }

        break;
    }

    default:
        break;
    }

    return response;
}


bool API_HANDLER_EDITOR::HasOpenCommit() const
{
    return std::any_of( m_commits.begin(), m_commits.end(),
                        [&]( const auto& aEntry )
                        {
                            return m_activeClients.contains( aEntry.first ) || !aEntry.second.second->Empty();
                        } );
}


bool API_HANDLER_EDITOR::onConnectionClosed( std::uint32_t aConnection )
{
    for( auto it = m_commitConnections.begin(); it != m_commitConnections.end(); )
    {
        const std::string client = it->first;

        if( it->second != aConnection )
        {
            ++it;
            continue;
        }

        if( m_activeClients.contains( client ) )
        {
            if( checkForBusy() )
                return false;

            TOOL_PUT_DOWN putDown( m_frame );
            m_activeClients.erase( client );
            onRequestFailed( client );      // Reverts the commit, as it is no longer an active client's
        }

        it = m_commitConnections.erase( it );
    }

    std::erase_if( m_endedCommits,
                   [&]( const auto& aEnded )
                   {
                       return aEnded.first.second == aConnection;
                   } );

    return true;
}


void API_HANDLER_EDITOR::onRequestFailed( const std::string& aClientName )
{
    auto it = m_commits.find( aClientName );

    if( it == m_commits.end() || m_activeClients.count( aClientName ) )
        return;

    // Handle() doesn't catch what is thrown here: it would end KiCad
    try
    {
        dropCommit( aClientName );
    }
    catch( const std::exception& )
    {
        m_commits.erase( aClientName );
    }
}


void API_HANDLER_EDITOR::dropCommit( const std::string& aClientName )
{
    COMMIT*    commit = m_commits.at( aClientName ).second.get();
    const bool edited = !commit->Empty();

    commit->Revert();
    m_commits.erase( aClientName );
    onCommitReverted();
    noteSavedEdit( aClientName, edited );
}


void API_HANDLER_EDITOR::noteSavedEdit( const std::string& aClientName, bool aEdited )
{
    // A commit for a single request has no entry; nobody can have saved in between
    auto begun = m_commitTimesUnmodified.find( aClientName );

    if( begun == m_commitTimesUnmodified.end() )
        return;

    const bool saved = begun->second != timesUnmodified();
    m_commitTimesUnmodified.erase( begun );

    if( aEdited && saved )
    {
        API_CHANGE_SCOPE changeScope;
        onEditSavedEarly();
    }
}


unsigned API_HANDLER_EDITOR::timesUnmodified()
{
    const EDA_DRAW_FRAME* frame = dynamic_cast<const EDA_DRAW_FRAME*>( m_frame );

    return frame && frame->GetScreen() ? frame->GetScreen()->GetTimesUnmodified() : 0;
}


void API_HANDLER_EDITOR::onEditSavedEarly()
{
    if( m_frame )
        m_frame->OnModify();
    else
        onModified();
}


bool API_HANDLER_EDITOR::ReadyForUndo()
{
    const auto quietSince = std::chrono::steady_clock::now() - std::chrono::seconds( 10 );

    for( const std::string& client : m_activeClients )
    {
        if( !m_commits.at( client ).second->Empty() && m_commitUsed[client] > quietSince )
            return false;
    }

    for( const std::string& client : std::set<std::string>( m_activeClients ) )
    {
        if( m_commits.at( client ).second->Empty() )
            continue;

        m_activeClients.erase( client );
        onRequestFailed( client );      // Reverts the commit, as it is no longer an active client's
        noteEnded( client, "the commit was dropped, as it was not used for a while and the person wanted to undo or redo "
                           "something: nothing of it is in the document" );
    }

    return true;
}


bool API_HANDLER_EDITOR::ReadyToEdit( const std::vector<EDA_ITEM*>& aItems, bool* aDropped )
{
    // Client and item.  Drops may free items, so ask for all of them first.
    std::vector<std::pair<std::string, std::string>> touched;

    for( const std::string& client : m_activeClients )
    {
        for( const EDA_ITEM* item : aItems )
        {
            if( commitTouches( *m_commits.at( client ).second, item ) )
            {
                touched.emplace_back( client, describe( item ) );
                break;
            }
        }
    }

    for( const auto& [client, item] : touched )
    {
        m_activeClients.erase( client );
        onRequestFailed( client );      // Reverts the commit, as it is no longer an active client's
        noteEnded( client, fmt::format( "the commit was dropped, as the person has begun to edit {}: nothing of it is in "
                                        "the document", item ) );

        if( aDropped )
            *aDropped = true;
    }

    if( !touched.empty() && m_frame )
    {
        m_frame->ShowInfoBarMsg( wxString::Format( _( "Unfinished changes of another program were taken back, as you "
                                                      "began to edit %s." ),
                                                   wxString::FromUTF8( touched.front().second ) ),
                                 true );
    }

    return true;
}


bool API_HANDLER_EDITOR::commitTouches( const COMMIT& aCommit, const EDA_ITEM* aItem ) const
{
    return std::ranges::any_of( aCommit.StagedItems(),
                                [&]( const std::pair<EDA_ITEM*, int>& aStaged )
                                {
                                    return aStaged.first == aItem;
                                } );
}


std::string API_HANDLER_EDITOR::describe( const EDA_ITEM* aItem ) const
{
    UNITS_PROVIDER units( getIuScale(), EDA_UNITS::MM );

    return aItem->GetItemDescription( &units, false ).utf8_string();
}


void API_HANDLER_EDITOR::ForgetCommits()
{
    for( const std::string& client : m_activeClients )
        noteEnded( client, "the commit has ended with the document it was about" );

    m_commits.clear();
    m_activeClients.clear();
    m_commitTimesUnmodified.clear();
    m_appliedEdits.clear();     // They may not be in the document that comes next
}


std::uint32_t API_HANDLER_EDITOR::connection() const
{
    return apiServer() ? apiServer()->CurrentConnection() : 0;
}


void API_HANDLER_EDITOR::noteEnded( const std::string& aClientName, const std::string& aReason )
{
    m_endedCommits[{ aClientName, m_commitConnections[aClientName] }] = aReason;
}


std::optional<std::string> API_HANDLER_EDITOR::refusal( const std::string& aClientName ) const
{
    if( auto ended = m_endedCommits.find( { aClientName, connection() } ); ended != m_endedCommits.end() )
        return ended->second;

    if( m_activeClients.contains( aClientName ) && m_commitConnections.at( aClientName ) != connection() )
    {
        return fmt::format( "the open commit of the client {} was begun over another connection, and only that one can edit "
                            "in it or end it: nothing was changed", aClientName );
    }

    return std::nullopt;
}


COMMIT* API_HANDLER_EDITOR::getCurrentCommit( const std::string& aClientName )
{
    if( std::optional<std::string> reason = refusal( aClientName ) )
        throw std::runtime_error( *reason );

    m_commitUsed[aClientName] = std::chrono::steady_clock::now();

    if( !m_commits.count( aClientName ) )
    {
        if( m_frame )
            m_frame->NoteChangesSoFar();

        KIID id;
        m_commits[aClientName] = std::make_pair( id, createCommit() );
    }

    return m_commits.at( aClientName ).second.get();
}


void API_HANDLER_EDITOR::pushCurrentCommit( const std::string& aClientName,
                                            const wxString& aMessage, int aCommitFlags )
{
    auto it = m_commits.find( aClientName );

    if( it == m_commits.end() )
        return;

    // Out of the map before the push: one that throws halfway has given its copies away, and must
    // be neither reverted (onRequestFailed) nor pushed again
    API_CHANGE_SCOPE        changeScope( it->second.first );
    std::unique_ptr<COMMIT> commit = std::move( it->second.second );
    m_commits.erase( it );
    m_activeClients.erase( aClientName );

    // Before the push, or it would pass for a part of the new command: undoing that does not change the file
    noteSavedEdit( aClientName, !commit->Empty() );

    try
    {
        commit->Push( aMessage.IsEmpty() ? m_defaultCommitMessage : aMessage, aCommitFlags | commitFlags() );
    }
    catch( const std::exception& ex )
    {
        // What was pushed until then stays, so a save must not pass it by
        onEditSavedEarly();
        throw std::runtime_error( fmt::format( "{}.  This came in the middle of the push: a part of the changes may be in the "
                                               "document, without an undo step.  Read it again", ex.what() ) );
    }
}


HANDLER_RESULT<bool> API_HANDLER_EDITOR::validateDocument( const DocumentSpecifier& aDocument )
{
    if( tl::expected<bool, ApiResponseStatus> validation = validateDocumentInternal( aDocument ); !validation )
        return tl::unexpected( validation.error() );

    return true;
}


HANDLER_RESULT<std::optional<KIID>> API_HANDLER_EDITOR::validateItemHeaderDocument(
        const types::ItemHeader& aHeader )
{
    if( !aHeader.has_document() || aHeader.document().type() != thisDocumentType() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        // No error message, this is a flag that the server should try a different handler
        return tl::unexpected( e );
    }

    HANDLER_RESULT<bool> documentValidation = validateDocument( aHeader.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( tl::expected<bool, ApiResponseStatus> result = validateDocumentInternal( aHeader.document() ); !result )
        return tl::unexpected( result.error() );

    if( aHeader.has_container() && !aHeader.container().value().empty() )
    {
        return KIID( aHeader.container().value() );
    }

    // Valid header, but no container provided
    return std::nullopt;
}


std::optional<BEGUN_WORK> API_HANDLER_EDITOR::whatIsInTheWay( EDA_BASE_FRAME*& aWhere ) const
{
    if( m_frame->GetLiveFiles() && m_frame->GetLiveFiles()->IsLoading() )
        return BEGUN_WORK{ "KiCad is busy loading the document, which ends by itself", {} };

    // A modal dialog runs an event loop of its own, and on GTK a plain wxDialog does not disable the
    // frame: an edit would land under it. A quasi-modal dialog disables the frame.
    wxEventLoopBase* loop = wxEventLoopBase::GetActive();

    if( ( !loop || !wxTheApp || loop == wxTheApp->GetMainLoop() ) && m_frame->IsEnabled() )
        return static_cast<const EDA_DRAW_FRAME*>( m_frame )->BegunWork();

    const bool working = loop && loop->IsYielding();

    if( working )
    {
        if( std::optional<BEGUN_WORK> begun = static_cast<const EDA_DRAW_FRAME*>( m_frame )->BegunWork() )
            return begun;
    }

    BEGUN_WORK work{ "KiCad is busy and cannot respond to API requests right now", {} };

    // The last one that was opened is the one that can be used
    for( wxWindow* window : wxTopLevelWindows )
    {
        const DIALOG_SHIM* shim = dynamic_cast<DIALOG_SHIM*>( window );
        const wxDialog*    dialog = dynamic_cast<wxDialog*>( window );

        if( !dialog || !dialog->IsShown() )
            continue;

        const wxString title = dialog->GetTitle();

        if( working )
        {
            work.clause = fmt::format( "KiCad is busy ('{}'), which ends by itself", title.utf8_string() );
        }
        else if( dialog->IsModal() || ( shim && shim->IsQuasiModal() ) )
        {
            work.clause = fmt::format( "the dialog '{}' is open in KiCad: close it there", title.utf8_string() );
            work.until = wxString::Format( _( "the dialog '%s' is closed" ), title );

            for( wxWindow* parent = dialog->GetParent(); parent; parent = parent->GetParent() )
            {
                if( EDA_BASE_FRAME* frame = dynamic_cast<EDA_BASE_FRAME*>( parent ) )
                    aWhere = frame;
            }
        }
    }

    return work;
}


std::optional<ApiResponseStatus> API_HANDLER_EDITOR::checkForBusy( bool aReadOnly )
{
    if( !m_frame )
        return std::nullopt;

    EDA_BASE_FRAME*                 where = m_frame;
    const std::optional<BEGUN_WORK> work = whatIsInTheWay( where );
    REQUEST*                        request = m_requests.empty() ? nullptr : &m_requests.back();

    if( !work )
    {
        if( !aReadOnly && request && !request->leavesItems )
        {
            if( m_waitsNotice )
                m_waitsNotice->Done();

            if( !request->putDown )
                request->putDown = std::make_unique<TOOL_PUT_DOWN>( m_frame );
        }

        return std::nullopt;
    }

    // While a dialog waits in its loop, or a tool for the next event, the document is consistent: a read may go
    // through, not while an operation yields from inside its work.  Nor is there a whole document during a load.
    const bool          loading = m_frame->GetLiveFiles() && m_frame->GetLiveFiles()->IsLoading();
    wxEventLoopBase*    loop = wxEventLoopBase::GetActive();
    const TOOL_MANAGER* tools = m_frame->GetToolManager();
    const bool          waiting = loop && ( !loop->IsYielding() || ( m_frame->IsEnabled() && tools && tools->IsWaitingForTool() ) );

    if( aReadOnly && !loading && waiting )
        return std::nullopt;

    if( !aReadOnly && request && !request->leavesItems && !work->until.IsEmpty() )
    {
        if( !m_waitsNotice )
            m_waitsNotice = std::make_unique<AGENT_WAITS_NOTICE>();

        m_waitsNotice->Refused( *where, work->until );
    }

    return MakeResponseStatus( ApiStatusCode::AS_BUSY, work->clause );
}


/// @param aName is that of a request's type, without its package.
static bool leavesItems( const std::string& aName )
{
    // One missing here does no harm: the person's tool is put down and taken up again for nothing
    static const std::set<std::string> names = {
        "AddToSelection", "BeginCommit", "ClearSelection", "FocusOnItems", "InteractiveMoveItems", "RemoveFromSelection",
        "RunAction", "SetActiveLayer", "SetBoardEditorAppearanceSettings", "SetHighlightedNets", "SetVisibleLayers"
    };

    return aName.starts_with( "Get" ) || names.contains( aName );
}


void API_HANDLER_EDITOR::onRequestBegins( const std::string& aTypeName )
{
    m_requests.push_back( { leavesItems( aTypeName ), nullptr } );
}


bool API_HANDLER_EDITOR::MayTakeTime( const std::string& aTypeName ) const
{
    const std::string name = aTypeName.substr( aTypeName.rfind( '.' ) + 1 );

    // Reads as text need not wait
    return !leavesItems( name ) && !name.ends_with( "ToString" );
}


bool API_HANDLER_EDITOR::IsHandAtWork() const
{
    EDA_BASE_FRAME* where = m_frame;

    // With something begun an edit is refused, which takes no time
    if( !m_frame || !m_frame->IsActive() || whatIsInTheWay( where ) )
        return false;

    const wxMouseState     mouse = wxGetMouseState();
    const TOOL_DISPATCHER* dispatcher = m_frame->GetToolDispatcher();

    return mouse.LeftIsDown() || mouse.MiddleIsDown() || mouse.RightIsDown()
           || ( !m_frame->ToolStackIsEmpty() && dispatcher
                && wxGetLocalTimeMillis() - dispatcher->GetLastInputTime() < 300 );
}


void API_HANDLER_EDITOR::onRequestEnds()
{
    // First off the list, as this takes up the person's tool, which can handle events
    const REQUEST ended = std::move( m_requests.back() );
    m_requests.pop_back();
}


/// @return the positions of aItems, groups after everything else and after the groups they contain
static std::vector<int> stagingOrder( const google::protobuf::RepeatedPtrField<google::protobuf::Any>& aItems )
{
    std::vector<int>                                                    order;
    std::map<int, google::protobuf::RepeatedPtrField<types::KIID>>      members;     // of the group at a position
    std::multimap<std::string, int>                                     positions;   // of a group's id

    for( int ii = 0; ii < aItems.size(); ++ii )
    {
        kiapi::board::types::Group     boardGroup;
        kiapi::schematic::types::Group schematicGroup;

        if( aItems[ii].UnpackTo( &boardGroup ) )
        {
            members[ii] = boardGroup.items();
            positions.emplace( boardGroup.id().value(), ii );
        }
        else if( aItems[ii].UnpackTo( &schematicGroup ) )
        {
            members[ii] = schematicGroup.items();
            positions.emplace( schematicGroup.id().value(), ii );
        }
        else
        {
            order.push_back( ii );
        }
    }

    std::set<int> placed;

    std::function<void( int )> place =
            [&]( int aPosition )
            {
                if( !placed.insert( aPosition ).second )
                    return;

                for( const types::KIID& member : members[aPosition] )
                {
                    auto [begin, end] = positions.equal_range( member.value() );

                    for( auto it = begin; it != end; ++it )
                        place( it->second );
                }

                order.push_back( aPosition );
            };

    for( const auto& [id, position] : positions )
        place( position );

    return order;
}


HANDLER_RESULT<ItemRequestStatus> API_HANDLER_EDITOR::createUpdateItems( bool aCreate,
        const std::string& aClientName,
        const types::ItemHeader& aHeader,
        const google::protobuf::RepeatedPtrField<google::protobuf::Any>& aItems,
        std::vector<std::pair<ItemStatus, google::protobuf::Any>>& aResults,
        const API_CAPABILITY_SET& aActiveCapabilities )
{
    const std::vector<int>                                   order = stagingOrder( aItems );
    google::protobuf::RepeatedPtrField<google::protobuf::Any> items;
    size_t                                                   handled = 0;

    for( int position : order )
        items.Add()->CopyFrom( aItems[position] );

    aResults.resize( order.size() );

    return handleCreateUpdateItemsInternal( aCreate, aClientName, aHeader, items,
            [&]( const ItemStatus& aStatus, const google::protobuf::Any& aItem )
            {
                aResults[order[handled++]] = { aStatus, aItem };
            },
            aActiveCapabilities );
}


bool API_HANDLER_EDITOR::checkGroupMembers( EDA_GROUP* aGroup, const std::vector<EDA_ITEM*>& aMembers,
                                            const std::vector<std::string>& aLeftOut, ItemStatus& aStatus )
{
    for( EDA_GROUP* group = aGroup; group; group = group->AsEdaItem()->GetParentGroup() )
    {
        if( std::ranges::find( aMembers, group->AsEdaItem() ) != aMembers.end() )
        {
            aStatus.set_code( ItemStatusCode::ISC_INVALID_DATA );
            aStatus.set_error_message( fmt::format( "group {} would contain itself",
                                                    aGroup->AsEdaItem()->m_Uuid.AsStdString() ) );
            return false;
        }
    }

    if( !aLeftOut.empty() )
        aStatus.set_error_message( fmt::format( "left out, not in the document: {}", fmt::join( aLeftOut, ", " ) ) );

    return true;
}


HANDLER_RESULT<CreateItemsResponse> API_HANDLER_EDITOR::handleCreateItems(
        const HANDLER_CONTEXT<CreateItems>& aCtx )
{
    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    CreateItemsResponse response;

    // The dedicated CreateItems.container field (when set) overrides any container in the header
    types::ItemHeader header;
    header.CopyFrom( aCtx.Request.header() );

    if( aCtx.Request.container().value().length() )
        *header.mutable_container() = aCtx.Request.container();

    std::vector<std::pair<ItemStatus, google::protobuf::Any>> itemResults;

    HANDLER_RESULT<ItemRequestStatus> result = createUpdateItems( true, aCtx.ClientName, header, aCtx.Request.items(),
                                                                  itemResults, aCtx.ActiveCapabilities );

    if( !result.has_value() )
        return tl::unexpected( result.error() );

    for( const auto& [status, item] : itemResults )
    {
        ItemCreationResult* itemResult = response.add_created_items();
        itemResult->mutable_status()->CopyFrom( status );
        itemResult->mutable_item()->CopyFrom( item );
    }

    response.set_status( *result );
    return response;
}


HANDLER_RESULT<UpdateItemsResponse> API_HANDLER_EDITOR::handleUpdateItems(
        const HANDLER_CONTEXT<UpdateItems>& aCtx )
{
    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    UpdateItemsResponse response;

    std::vector<std::pair<ItemStatus, google::protobuf::Any>> itemResults;

    HANDLER_RESULT<ItemRequestStatus> result = createUpdateItems( false, aCtx.ClientName, aCtx.Request.header(),
                                                                  aCtx.Request.items(), itemResults,
                                                                  aCtx.ActiveCapabilities );

    if( !result.has_value() )
        return tl::unexpected( result.error() );

    for( const auto& [status, item] : itemResults )
    {
        ItemUpdateResult* itemResult = response.add_updated_items();
        itemResult->mutable_status()->CopyFrom( status );
        itemResult->mutable_item()->CopyFrom( item );
    }

    response.set_status( *result );
    return response;
}


HANDLER_RESULT<DeleteItemsResponse> API_HANDLER_EDITOR::handleDeleteItems(
        const HANDLER_CONTEXT<DeleteItems>& aCtx )
{
    if( !validateItemHeaderDocument( aCtx.Request.header() ) )
    {
        ApiResponseStatus e;
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    std::map<KIID, ItemDeletionStatus> itemsToDelete;

    for( const kiapi::common::types::KIID& kiidBuf : aCtx.Request.item_ids() )
    {
        if( !kiidBuf.value().empty() )
        {
            KIID kiid( kiidBuf.value() );
            itemsToDelete[kiid] = ItemDeletionStatus::IDS_NONEXISTENT;
        }
    }

    if( itemsToDelete.empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "no valid items to delete were given" );
        return tl::unexpected( e );
    }

    deleteItemsInternal( itemsToDelete, aCtx.ClientName );

    DeleteItemsResponse response;

    for( const auto& [id, status] : itemsToDelete )
    {
        ItemDeletionResult* result = response.add_deleted_items();
        result->mutable_id()->set_value( id.AsStdString() );
        result->set_status( status );
    }

    response.set_status( kiapi::common::types::ItemRequestStatus::IRS_OK );
    return response;
}


HANDLER_RESULT<HitTestResponse> API_HANDLER_EDITOR::handleHitTest(
        const HANDLER_CONTEXT<HitTest>& aCtx )
{
    if( !validateItemHeaderDocument( aCtx.Request.header() ) )
    {
        ApiResponseStatus e;
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    HitTestResponse response;

    std::optional<EDA_ITEM*> item = getItemFromDocument( aCtx.Request.header().document(),
                                                         KIID( aCtx.Request.id().value() ) );

    if( !item )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "the requested item ID is not present in the given document" );
        return tl::unexpected( e );
    }

    const EDA_IU_SCALE& scale = getIuScale();
    VECTOR2I posIu = UnpackVector2( aCtx.Request.position(), scale );
    int toleranceIu = scale.NmToIU( aCtx.Request.tolerance() );

    if( ( *item )->HitTest( posIu, toleranceIu ) )
        response.set_result( HitTestResult::HTR_HIT );
    else
        response.set_result( HitTestResult::HTR_NO_HIT );

    return response;
}


/// The document a request is about.  In requests to change a document their first field tells.
static std::optional<DocumentSpecifier> targetDocument( const ApiRequest& aRequest )
{
    using namespace google::protobuf;

    std::string fullName;

    if( !Any::ParseAnyTypeUrl( aRequest.message().type_url(), &fullName ) )
        return std::nullopt;

    const Descriptor* type = DescriptorPool::generated_pool()->FindMessageTypeByName( fullName );
    const Message*    prototype = type ? MessageFactory::generated_factory()->GetPrototype( type ) : nullptr;

    if( !prototype )
        return std::nullopt;

    std::unique_ptr<Message> request( prototype->New() );
    const FieldDescriptor*   first = type->FindFieldByNumber( 1 );

    if( !aRequest.message().UnpackTo( request.get() ) || !first || first->is_repeated()
        || first->cpp_type() != FieldDescriptor::CPPTYPE_MESSAGE
        || !request->GetReflection()->HasField( *request, first ) )
    {
        return std::nullopt;
    }

    const Message& target = request->GetReflection()->GetMessage( *request, first );

    if( const auto* document = dynamic_cast<const DocumentSpecifier*>( &target ) )
        return *document;

    if( const auto* header = dynamic_cast<const types::ItemHeader*>( &target ) )
        return header->document();

    return std::nullopt;
}


bool API_HANDLER_EDITOR::isReadOnly() const
{
    const std::vector<wxString> files = documentFiles();

    return !files.empty() && TRACKED_FILES::Instance().IsReadOnly( files.front() );
}


static ApiResponseStatus readOnlyError( const wxString& aPath )
{
    ApiResponseStatus e;
    e.set_status( ApiStatusCode::AS_BAD_REQUEST );
    e.set_error_message( fmt::format( "read-only: '{}' is in an older file format; ConvertDocument converts the "
                                      "document to the current one, after which it can be changed and saved, but "
                                      "no longer be opened by KiCad 10 or older builds",
                                      aPath.utf8_string() ) );
    return e;
}


std::optional<ApiResponseStatus> API_HANDLER_EDITOR::checkRequest( const std::string& aTypeName,
                                                                   const ApiRequest&  aRequest )
{
    // One missing here is not lost: the document's files are not written in any case
    static const std::set<std::string> changes = {
        "AddEmbeddedFiles", "AddVariant", "ApplyEdits", "AutoplaceFields", "BeginCommit", "ConnectPins", "CopyVariant",
        "CreateItems", "DeleteItems", "DeleteVariant", "FlipItems", "ImportNetlist", "ImportSpecctraSession", "InteractiveMoveItems",
        "MoveItems", "ParseAndCreateItemsFromString", "PlaceFootprintFromLibrary", "PlaceSymbolFromLibrary",
        "RefillZones", "RenameVariant", "SetBoardDesignRules", "SetBoardEnabledLayers", "SetBoardOrigin",
        "SetBoardPlotSettings", "SetCustomDesignRules", "SetEmbeddedFiles", "SetPageSettings", "SetTitleBlockInfo",
        "SetVariantDescription", "StartRefillZonesTask", "UpdateBoardFromSchematic", "UpdateBoardStackup",
        "UpdateFootprintsFromLibrary", "UpdateItems", "UpdateSchematicFromBoard", "UpdateSymbolsFromLibrary"
    };

    if( !changes.contains( aTypeName ) || !isReadOnly() )
        return std::nullopt;

    std::optional<DocumentSpecifier> document = targetDocument( aRequest );

    // One for another editor's document is left to that
    if( document && document->type() != thisDocumentType() )
        return std::nullopt;

    return readOnlyError( documentFiles().front() );
}


HANDLER_RESULT<google::protobuf::Empty>
API_HANDLER_EDITOR::handleConvertDocument( const HANDLER_CONTEXT<ConvertDocument>& aCtx )
{
    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() ); !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    wxString error;

    if( !convertDocument( error ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "could not convert the document: {}", error.utf8_string() ) );
        return tl::unexpected( e );
    }

    return google::protobuf::Empty();
}


std::optional<ApiResponseStatus> API_HANDLER_EDITOR::checkForSave() const
{
    ApiResponseStatus e;

    if( isReadOnly() )
        return readOnlyError( documentFiles().front() );

    if( HasOpenCommit() )
    {
        e.set_status( ApiStatusCode::AS_BUSY );
        e.set_error_message( "cannot save while a commit is open" );
        return e;
    }

    for( const wxString& path : documentFiles() )
    {
        TRACKED_FILES::STATE state = TRACKED_FILES::Instance().Check( path );

        // Without a window nobody can be asked, and a file that is gone can't be overwritten
        if( state == TRACKED_FILES::STATE::MISSING && !m_frame )
        {
            TRACKED_FILES::Instance().Track( path, std::nullopt );
            continue;
        }

        if( state == TRACKED_FILES::STATE::CHANGED || state == TRACKED_FILES::STATE::MISSING )
        {
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( fmt::format(
                    "file conflict: '{}' was {} by another program since it was read or saved, and has not been "
                    "overwritten; the user can choose which version to keep, or RevertDocument loads the file",
                    path.utf8_string(), state == TRACKED_FILES::STATE::MISSING ? "removed" : "changed" ) );
            return e;
        }
    }

    return std::nullopt;
}


DocumentModifiedState API_HANDLER_EDITOR::documentState( const std::vector<wxString>& aFiles, bool aModified ) const
{
    // A save may have failed after the document's own files
    if( m_frame && m_frame->GetLiveFiles() )
        aModified |= m_frame->GetLiveFiles()->Unsaved();

    // What loading repaired in a read-only document is no unsaved change
    switch( LIVE_FILES::Condition( aFiles, aModified && !isReadOnly() ) )
    {
    case LIVE_FILES::CONDITION::MODIFIED:     return DocumentModifiedState::DMS_MODIFIED;
    case LIVE_FILES::CONDITION::CONFLICT:     return DocumentModifiedState::DMS_CONFLICT;
    case LIVE_FILES::CONDITION::FILE_CHANGED: return DocumentModifiedState::DMS_FILE_CHANGED;
    default:                                  return DocumentModifiedState::DMS_UNMODIFIED;
    }
}


bool API_HANDLER_EDITOR::hasUnsavedChanges( bool aModified ) const
{
    const DocumentModifiedState state = documentState( documentFiles(), aModified );

    return state == DocumentModifiedState::DMS_MODIFIED || state == DocumentModifiedState::DMS_CONFLICT;
}


HANDLER_RESULT<GetDocumentModifiedStateResponse>
API_HANDLER_EDITOR::handleGetDocumentModifiedState( const HANDLER_CONTEXT<GetDocumentModifiedState>& aCtx )
{
    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() ); !documentValidation )
        return tl::unexpected( documentValidation.error() );

    GetDocumentModifiedStateResponse response;

    wxCHECK( m_frame, response );
    response.set_state( m_frame->IsContentModified() ? DocumentModifiedState::DMS_MODIFIED
                                                     : DocumentModifiedState::DMS_UNMODIFIED );
    return response;
}


std::vector<KICAD_T> API_HANDLER_EDITOR::parseRequestedItemTypes( const google::protobuf::RepeatedField<int>& aTypes )
{
    std::vector<KICAD_T> types;

    for( int typeRaw : aTypes )
    {
        auto typeMessage = static_cast<types::KiCadObjectType>( typeRaw );

        if( KICAD_T type = FromProtoEnum<KICAD_T>( typeMessage ); type != TYPE_NOT_INIT )
            types.emplace_back( type );
    }

    return types;
}


HANDLER_RESULT<types::TitleBlockInfo>
API_HANDLER_EDITOR::handleGetTitleBlockInfo( const HANDLER_CONTEXT<GetTitleBlockInfo>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    std::optional<TITLE_BLOCK*> optBlock = getTitleBlock( aCtx.Request.document() );

    if( !optBlock )
    {
        ApiResponseStatus e;
        e.set_status( AS_BAD_REQUEST );
        e.set_error_message( "this editor does not support a title block" );
        return tl::unexpected( e );
    }

    TITLE_BLOCK& block = **optBlock;

    types::TitleBlockInfo response;

    response.set_title( block.GetTitle().ToUTF8() );
    response.set_date( block.GetDate().ToUTF8() );
    response.set_revision( block.GetRevision().ToUTF8() );
    response.set_company( block.GetCompany().ToUTF8() );
    response.set_comment1( block.GetComment( 0 ).ToUTF8() );
    response.set_comment2( block.GetComment( 1 ).ToUTF8() );
    response.set_comment3( block.GetComment( 2 ).ToUTF8() );
    response.set_comment4( block.GetComment( 3 ).ToUTF8() );
    response.set_comment5( block.GetComment( 4 ).ToUTF8() );
    response.set_comment6( block.GetComment( 5 ).ToUTF8() );
    response.set_comment7( block.GetComment( 6 ).ToUTF8() );
    response.set_comment8( block.GetComment( 7 ).ToUTF8() );
    response.set_comment9( block.GetComment( 8 ).ToUTF8() );

    return response;
}


HANDLER_RESULT<google::protobuf::Empty>
API_HANDLER_EDITOR::handleSetTitleBlockInfo( const HANDLER_CONTEXT<SetTitleBlockInfo>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( !aCtx.Request.has_title_block() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "SetTitleBlockInfo requires title_block" );
        return tl::unexpected( e );
    }

    std::optional<TITLE_BLOCK*> optBlock = getTitleBlock( aCtx.Request.document() );

    if( !optBlock )
    {
        ApiResponseStatus e;
        e.set_status( AS_BAD_REQUEST );
        e.set_error_message( "this editor does not support a title block" );
        return tl::unexpected( e );
    }

    TITLE_BLOCK& block = **optBlock;

    const types::TitleBlockInfo& request = aCtx.Request.title_block();

    block.SetTitle( wxString::FromUTF8( request.title() ) );
    block.SetDate( wxString::FromUTF8( request.date() ) );
    block.SetRevision( wxString::FromUTF8( request.revision() ) );
    block.SetCompany( wxString::FromUTF8( request.company() ) );
    block.SetComment( 0, wxString::FromUTF8( request.comment1() ) );
    block.SetComment( 1, wxString::FromUTF8( request.comment2() ) );
    block.SetComment( 2, wxString::FromUTF8( request.comment3() ) );
    block.SetComment( 3, wxString::FromUTF8( request.comment4() ) );
    block.SetComment( 4, wxString::FromUTF8( request.comment5() ) );
    block.SetComment( 5, wxString::FromUTF8( request.comment6() ) );
    block.SetComment( 6, wxString::FromUTF8( request.comment7() ) );
    block.SetComment( 7, wxString::FromUTF8( request.comment8() ) );
    block.SetComment( 8, wxString::FromUTF8( request.comment9() ) );

    onModified();

    return google::protobuf::Empty();
}


HANDLER_RESULT<types::PageSettings> API_HANDLER_EDITOR::handleGetPageSettings(
        const HANDLER_CONTEXT<commands::GetPageSettings>& aCtx)
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    std::optional<PAGE_INFO> optPageInfo = getPageSettings( aCtx.Request.document() );

    if( !optPageInfo )
    {
        ApiResponseStatus e;
        e.set_status( AS_BAD_REQUEST );
        e.set_error_message( "this editor does not support page settings" );
        return tl::unexpected( e );
    }

    PAGE_INFO& pageInfo = *optPageInfo;

    types::PageSettings response;
    response.set_page_size( ToProtoEnum<PAGE_SIZE_TYPE, types::PageSize>( pageInfo.GetType() ) );

    if( pageInfo.IsCustom() )
        PackVector2( *response.mutable_user_page_size(), pageInfo.GetSizeIU( pcbIUScale.IU_PER_MILS ) );

    response.set_orientation( pageInfo.IsPortrait() ? types::PageOrientation::PO_PORTRAIT
                                                    : types::PageOrientation::PO_LANDSCAPE );
    response.set_drawing_sheet( getDrawingSheetFileName().ToUTF8() );

    return response;
}


HANDLER_RESULT<types::PageSettings> API_HANDLER_EDITOR::handleSetPageSettings(
        const HANDLER_CONTEXT<commands::SetPageSettings>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( !aCtx.Request.has_page_settings() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "SetPageSettings requires page_settings" );
        return tl::unexpected( e );
    }

    std::optional<PAGE_INFO> optPageInfo = getPageSettings( aCtx.Request.document() );

    if( !optPageInfo )
    {
        ApiResponseStatus e;
        e.set_status( AS_BAD_REQUEST );
        e.set_error_message( "this editor does not support page settings" );
        return tl::unexpected( e );
    }

    const types::PageSettings& request = aCtx.Request.page_settings();

    if( request.page_size() == types::PageSize::PS_UNKNOWN )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "SetPageSettings requires page_size" );
        return tl::unexpected( e );
    }

    PAGE_INFO pageInfo = *optPageInfo;
    PAGE_SIZE_TYPE pageSizeType = FromProtoEnum<PAGE_SIZE_TYPE>( request.page_size() );

    if( pageSizeType == PAGE_SIZE_TYPE::User )
    {
        if( !request.has_user_page_size() )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( "custom page size requires user_page_size" );
            return tl::unexpected( e );
        }

        VECTOR2D sizeIu = UnpackVector2( request.user_page_size() );
        PAGE_INFO::SetCustomWidthMils( pcbIUScale.IUToMils( sizeIu.x ) );
        PAGE_INFO::SetCustomHeightMils( pcbIUScale.IUToMils( sizeIu.y ) );

        pageInfo.SetType( PAGE_SIZE_TYPE::User );
    }
    else
    {
        bool portrait = ( request.orientation() == types::PageOrientation::PO_PORTRAIT );
        pageInfo.SetType( pageSizeType, portrait );
    }

    if( !setPageSettings( aCtx.Request.document(), pageInfo ) )
    {
        ApiResponseStatus e;
        e.set_status( AS_BAD_REQUEST );
        e.set_error_message( "this editor does not support page settings" );
        return tl::unexpected( e );
    }

    wxString drawingSheet( wxString::FromUTF8( request.drawing_sheet() ) );
    setDrawingSheetFileName( drawingSheet );

    onModified();

    types::PageSettings response;
    response.set_page_size( ToProtoEnum<PAGE_SIZE_TYPE, types::PageSize>( pageInfo.GetType() ) );

    if( pageInfo.IsCustom() )
        PackVector2( *response.mutable_user_page_size(), pageInfo.GetSizeIU( pcbIUScale.IU_PER_MILS ) );

    response.set_orientation( pageInfo.IsPortrait() ? types::PageOrientation::PO_PORTRAIT
                                                    : types::PageOrientation::PO_LANDSCAPE );
    response.set_drawing_sheet( getDrawingSheetFileName().ToUTF8() );

    return response;
}
