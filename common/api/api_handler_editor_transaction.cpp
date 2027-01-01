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

#include <api/api_enums.h>
#include <api/api_item_diff.h>
#include <api/api_utils.h>
#include <api/common/commands/library_commands.pb.h>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <google/protobuf/util/message_differencer.h>

#include <wx/modalhook.h>
#include <wx/msgdlg.h>

using namespace kiapi::common::commands;


/// How many ApplyEdits are remembered, in case that one is sent again
static constexpr size_t REMEMBERED_EDITS = 10;

/// How many differences of an item are told
static constexpr size_t TOLD_CHANGES = 10;


/**
 * While one exists no modal dialog opens: it would let the user edit in the middle of a transaction, or wait for an answer where
 * nobody is.  An edit that wants one can't be made; it should tell its problem in its response instead.
 */
class DIALOG_GUARD : public wxModalDialogHook
{
public:
    DIALOG_GUARD() { Register(); }

    /// @return what the first dialog since the last call said, empty if there was none
    std::string Take() { return std::exchange( m_text, {} ); }

protected:
    int Enter( wxDialog* aDialog ) override
    {
        if( m_text.empty() )
        {
            wxString text = aDialog->GetTitle();

            if( const auto* message = dynamic_cast<const wxMessageDialogBase*>( aDialog ) )
                text += wxS( ": " ) + message->GetMessage() + wxS( " " ) + message->GetExtendedMessage();

            m_text = "it wanted to open a dialog: " + text.utf8_string();
        }

        return wxID_CANCEL;
    }

private:
    std::string m_text;
};


/// A request within a request, from the same client
template <typename CONTEXT>
static ApiRequest innerRequest( const CONTEXT& aCtx )
{
    ApiRequest request;
    request.mutable_header()->set_client_name( aCtx.ClientName );

    for( kiapi::common::capabilities::ApiCapability capability : aCtx.ActiveCapabilities )
        request.mutable_header()->add_client_capabilities( capability );

    return request;
}


HANDLER_RESULT<std::vector<ItemChange>>
API_HANDLER_EDITOR::changedSince( const ItemsAsRead& aAsRead, const HANDLER_CONTEXT<ApplyEdits>& aCtx )
{
    using google::protobuf::Message;

    bool sheetIsGone = false;

    if( HANDLER_RESULT<std::optional<KIID>> valid = validateItemHeaderDocument( aAsRead.header() ); !valid )
    {
        types::ItemHeader withoutSheet = aAsRead.header();
        withoutSheet.mutable_document()->clear_sheet_path();

        if( valid.error().status() == ApiStatusCode::AS_UNHANDLED )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       "as_read has items of another document" ) );
        }

        if( !validateItemHeaderDocument( withoutSheet ) )
            return tl::unexpected( valid.error() );

        sheetIsGone = true;
    }

    GetItemsById                         query;
    std::vector<std::unique_ptr<Message>> items;

    *query.mutable_header() = aAsRead.header();

    for( const google::protobuf::Any& packed : aAsRead.items() )
    {
        std::unique_ptr<Message> item = UnpackAny( packed );

        if( !item || ItemId( *item ).empty() )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       fmt::format( "as_read has a {} that is no item with an ID",
                                                                    packed.type_url() ) ) );
        }

        if( !IsRemadeByItself( *item ) )
            query.add_items()->set_value( ItemId( *item ) );

        items.push_back( std::move( item ) );
    }

    std::map<std::string, const google::protobuf::Any*> now;
    GetItemsResponse                                    found;

    if( query.items_size() > 0 && !sheetIsGone )
    {
        ApiRequest request = innerRequest( aCtx );
        request.mutable_message()->PackFrom( query );

        API_RESULT result = Handle( request );

        // That is also the answer if none of them is left
        if( !result && result.error().status() != ApiStatusCode::AS_BAD_REQUEST )
            return tl::unexpected( result.error() );

        if( result )
            result->message().UnpackTo( &found );
    }

    for( const google::protobuf::Any& packed : found.items() )
    {
        if( std::unique_ptr<Message> item = UnpackAny( packed ) )
            now[ItemId( *item )] = &packed;
    }

    // Some files have several items with one ID, of which GetItemsById finds one
    std::map<KICAD_T, GetItemsResponse> all;

    auto isOneOfSeveral =
            [&]( const Message& aItem, const google::protobuf::Any& aPacked )
            {
                const std::optional<KICAD_T> type = TypeNameFromAny( aPacked );

                if( !type )
                    return false;

                auto [it, isNew] = all.try_emplace( *type );

                if( isNew )
                {
                    GetItems   ofType;
                    ApiRequest request = innerRequest( aCtx );

                    *ofType.mutable_header() = aAsRead.header();
                    ofType.add_types( ToProtoEnum<KICAD_T, types::KiCadObjectType>( *type ) );
                    request.mutable_message()->PackFrom( ofType );

                    if( API_RESULT result = Handle( request ) )
                        result->message().UnpackTo( &it->second );
                }

                return std::ranges::any_of( it->second.items(),
                                            [&]( const google::protobuf::Any& aOther )
                                            {
                                                const std::unique_ptr<Message> other = UnpackAny( aOther );

                                                return other && ItemId( *other ) == ItemId( aItem )
                                                       && DiffItems( aItem, *other ).empty();
                                            } );
            };

    std::vector<ItemChange> changes;

    for( int ii = 0; ii < aAsRead.items_size(); ++ii )
    {
        const Message& asRead = *items[ii];

        if( IsRemadeByItself( asRead ) )
            continue;

        auto           current = now.find( ItemId( asRead ) );
        ItemChange     change;

        if( current == now.end() )
        {
            change.set_deleted( true );
        }
        else
        {
            if( current->second->value() == aAsRead.items( ii ).value()
                && current->second->type_url() == aAsRead.items( ii ).type_url() )
            {
                continue;
            }

            const std::vector<FieldChange> fields = DiffItems( asRead, *UnpackAny( *current->second ) );

            if( fields.empty() || isOneOfSeveral( asRead, aAsRead.items( ii ) ) )
                continue;

            for( size_t jj = 0; jj < std::min( fields.size(), TOLD_CHANGES ); ++jj )
                *change.add_fields() = fields[jj];
        }

        change.mutable_item()->set_value( ItemId( asRead ) );
        change.set_description( DescribeItem( asRead ) );
        changes.push_back( std::move( change ) );
    }

    return changes;
}


/// @return what is wrong with the aIndex-th of aCount items, empty if nothing
static std::string problemOf( const ItemStatus& aStatus, int aIndex, int aCount )
{
    // Also if it is there, but not as it was asked for
    if( aStatus.code() == ItemStatusCode::ISC_OK && aStatus.error_message().empty() )
        return {};

    const std::string problem = aStatus.error_message().empty() ? ItemStatusCode_Name( aStatus.code() )
                                                                : aStatus.error_message();

    return aCount == 1 ? problem : fmt::format( "item {} of {}: {}", aIndex + 1, aCount, problem );
}


std::string API_HANDLER_EDITOR::problemIn( const google::protobuf::Any& aResponse ) const
{
    CreateItemsResponse      created;
    UpdateItemsResponse      updated;
    DeleteItemsResponse      deleted;
    PlaceFromLibraryResponse placed;

    if( aResponse.UnpackTo( &created ) )
    {
        for( int ii = 0; ii < created.created_items_size(); ++ii )
        {
            if( std::string problem = problemOf( created.created_items( ii ).status(), ii, created.created_items_size() );
                !problem.empty() )
            {
                return problem;
            }
        }

        return {};
    }

    if( aResponse.UnpackTo( &updated ) )
    {
        for( int ii = 0; ii < updated.updated_items_size(); ++ii )
        {
            if( std::string problem = problemOf( updated.updated_items( ii ).status(), ii, updated.updated_items_size() );
                !problem.empty() )
            {
                return problem;
            }
        }

        return {};
    }

    if( aResponse.UnpackTo( &deleted ) )
    {
        for( const ItemDeletionResult& result : deleted.deleted_items() )
        {
            if( result.status() != ItemDeletionStatus::IDS_OK )
            {
                return fmt::format( "item {} {}", result.id().value(),
                                    result.status() == ItemDeletionStatus::IDS_NONEXISTENT ? "does not exist"
                                                                                           : "can't be deleted, at least not by "
                                                                                             "the commit that changed it" );
            }
        }

        return {};
    }

    if( aResponse.UnpackTo( &placed ) )
        return {};

    return fmt::format( "no way to tell whether all went well from a {}", aResponse.type_url() );
}


std::vector<google::protobuf::Any> API_HANDLER_EDITOR::responsesIfUnchanged( const HANDLER_CONTEXT<ApplyEdits>& aCtx )
{
    using google::protobuf::Message;
    using google::protobuf::util::MessageDifferencer;

    std::vector<google::protobuf::Any> responses;

    // The answer to the update of the first aCount items, if they all are what the document has
    auto answer =
            [&]( const UpdateItems& aUpdate, int aCount ) -> std::optional<UpdateItemsResponse>
            {
                std::vector<std::unique_ptr<Message>> items;
                GetItemsById                          query;

                *query.mutable_header() = aUpdate.header();

                for( int ii = 0; ii < aCount; ++ii )
                {
                    items.push_back( UnpackAny( aUpdate.items( ii ) ) );

                    if( !items.back() || ItemId( *items.back() ).empty() )
                        return std::nullopt;

                    query.add_items()->set_value( ItemId( *items.back() ) );
                }

                ApiRequest request = innerRequest( aCtx );
                request.mutable_message()->PackFrom( query );

                API_RESULT       result = Handle( request );
                GetItemsResponse found;

                if( !result || !result->message().UnpackTo( &found ) )
                    return std::nullopt;

                std::map<std::string, std::unique_ptr<Message>> now;

                for( const google::protobuf::Any& packed : found.items() )
                {
                    if( std::unique_ptr<Message> item = UnpackAny( packed ) )
                        now[ItemId( *item )] = std::move( item );
                }

                UpdateItemsResponse response;
                response.set_status( types::ItemRequestStatus::IRS_OK );

                for( int ii = 0; ii < aCount; ++ii )
                {
                    auto current = now.find( ItemId( *items[ii] ) );

                    if( current == now.end() || current->second->GetDescriptor() != items[ii]->GetDescriptor()
                        || !MessageDifferencer::Equals( *current->second, *items[ii] ) )
                    {
                        return std::nullopt;
                    }

                    ItemUpdateResult* updated = response.add_updated_items();
                    updated->mutable_status()->set_code( ItemStatusCode::ISC_OK );
                    *updated->mutable_item() = aUpdate.items( ii );
                }

                return response;
            };

    for( const google::protobuf::Any& edit : aCtx.Request.edits() )
    {
        UpdateItems update;

        // Most edits change the first item already: no need to read all then
        if( !edit.UnpackTo( &update ) || update.items().empty() || !answer( update, 1 ) )
            return {};

        std::optional<UpdateItemsResponse> response = answer( update, update.items_size() );

        if( !response )
            return {};

        responses.emplace_back().PackFrom( *response );
    }

    return responses;
}


HANDLER_RESULT<ApplyEditsResponse> API_HANDLER_EDITOR::handleApplyEdits( const HANDLER_CONTEXT<ApplyEdits>& aCtx )
{
    if( HANDLER_RESULT<std::optional<KIID>> valid = validateItemHeaderDocument( aCtx.Request.header() ); !valid )
        return tl::unexpected( valid.error() );

    const std::string& client = aCtx.ClientName;
    const wxString     requestedId = wxString::FromUTF8( aCtx.Request.id().value() );

    if( !KIID::SniffTest( requestedId ) || KIID( requestedId ) == niluuid )
        return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST, "id must be a new UUID" ) );

    const KIID id( requestedId );

    auto remembered =
            [&]()
            {
                return std::ranges::find( m_appliedEdits, id, &std::pair<KIID, std::optional<ApplyEditsResponse>>::first );
            };

    if( auto it = remembered(); it != m_appliedEdits.end() )
    {
        // Filling zones shows its progress, and in the meantime other requests come in
        if( !it->second )
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BUSY, "these edits are being made" ) );

        ApplyEditsResponse response = *it->second;
        response.set_status( ApplyEditsStatus::AES_ALREADY_APPLIED );
        response.set_zones_stale( ( aCtx.Request.refill_zones() || aCtx.Request.mark_zones() ) && zonesStale() );
        return response;
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( m_commits.contains( client ) )
    {
        return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                   fmt::format( "the client {} has a commit in progress: end it first",
                                                                client ) ) );
    }

    if( !m_commits.empty() )
    {
        return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BUSY,
                                                   fmt::format( "the client {} has a commit in progress",
                                                                m_commits.begin()->first ) ) );
    }

    for( int ii = 0; ii < aCtx.Request.edits_size(); ++ii )
    {
        std::string typeName;
        google::protobuf::Any::ParseAnyTypeUrl( aCtx.Request.edits( ii ).type_url(), &typeName );

        if( auto it = m_handlers.find( typeName ); it == m_handlers.end() || !it->second.AllowedInApplyEdits )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       fmt::format( "edit {}: '{}' can't be a part of ApplyEdits here", ii,
                                                                    typeName ) ) );
        }
    }

    ApplyEditsResponse response;

    for( int ii = 0; ii < aCtx.Request.as_read_size(); ++ii )
    {
        HANDLER_RESULT<std::vector<ItemChange>> changes = changedSince( aCtx.Request.as_read( ii ), aCtx );

        if( !changes )
            return tl::unexpected( changes.error() );

        for( ItemChange& change : *changes )
        {
            change.set_as_read( ii );
            *response.add_changed_items() = change;
        }
    }

    if( response.changed_items_size() )
    {
        response.set_status( ApplyEditsStatus::AES_ITEMS_CHANGED );
        response.set_message( fmt::format( "changed since they were read: {} items, the first is {}",
                                           response.changed_items_size(), response.changed_items( 0 ).description() ) );
        return response;
    }

    if( const std::string& since = aCtx.Request.unchanged_since(); !since.empty() )
    {
        const std::string revision = documentRevision();

        if( revision.empty() )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       "unchanged_since is for boards only" ) );
        }

        if( since != revision )
        {
            response.set_status( ApplyEditsStatus::AES_DOCUMENT_CHANGED );
            response.set_message( "the document was changed, or opened again, since the revision in unchanged_since" );
            return response;
        }
    }

    if( !aCtx.Request.allow_new_nets() )
    {
        const std::set<std::string> unknown = unknownNets( aCtx.Request.edits(), true );

        if( !unknown.empty() )
        {
            for( const std::string& net : unknown )
                response.add_unknown_nets( net );

            response.set_status( ApplyEditsStatus::AES_UNKNOWN_NETS );
            response.set_message( fmt::format( "nothing in the document is on these nets: {}", fmt::join( unknown, ", " ) ) );
            return response;
        }
    }

    auto remember =
            [&]( const std::optional<ApplyEditsResponse>& aResponse )
            {
                m_appliedEdits.emplace_back( id, aResponse );

                if( m_appliedEdits.size() > REMEMBERED_EDITS )
                    m_appliedEdits.pop_front();
            };

    // An undo step in which nothing changes would cost the person what they could redo
    if( std::vector<google::protobuf::Any> responses = responsesIfUnchanged( aCtx ); !responses.empty() )
    {
        for( const google::protobuf::Any& unchanged : responses )
            *response.add_responses() = unchanged;

        response.set_zones_stale( ( aCtx.Request.refill_zones() || aCtx.Request.mark_zones() ) && zonesStale() );
        response.set_status( ApplyEditsStatus::AES_OK );
        remember( response );
        return response;
    }

    const std::set<std::string> newNets = unknownNets( aCtx.Request.edits(), false );

    beginCommit( client, id );

    auto drop =
            [&]()
            {
                m_activeClients.erase( client );
                dropCommit( client );
                removeNets( newNets );
            };

    std::optional<DIALOG_GUARD> guard( std::in_place );

    for( int ii = 0; ii < aCtx.Request.edits_size(); ++ii )
    {
        ApiRequest request = innerRequest( aCtx );
        *request.mutable_message() = aCtx.Request.edits( ii );

        // Doesn't throw, and leaves the commit alone if it fails
        API_RESULT              result = Handle( request );
        const ApiResponseStatus status = result ? result->status() : result.error();
        std::string             problem;

        if( status.status() == ApiStatusCode::AS_BUSY )
        {
            drop();
            return tl::unexpected( status );
        }

        if( status.status() == ApiStatusCode::AS_UNHANDLED )
        {
            problem = "its header is for another document, or for a sheet that is not there";
        }
        else if( status.status() != ApiStatusCode::AS_OK )
        {
            problem = status.error_message().empty() ? ApiStatusCode_Name( status.status() ) : status.error_message();
        }
        else
        {
            *response.add_responses() = result->message();
            problem = problemIn( result->message() );
        }

        if( std::string dialog = guard->Take(); problem.empty() )
            problem = dialog;

        if( !problem.empty() )
        {
            drop();
            response.set_status( ApplyEditsStatus::AES_EDIT_FAILED );
            response.set_failed_edit( ii );
            response.set_message( problem );
            return response;
        }
    }

    guard.reset();

    response.set_status( ApplyEditsStatus::AES_OK );
    response.set_changed( !m_commits.at( client ).second->Empty() );

    // The same request that comes in while this one shows its progress is told so
    remember( std::nullopt );

    const wxString message = wxString::FromUTF8( aCtx.Request.message() );

    try
    {
        if( !aCtx.Request.refill_zones() && !aCtx.Request.mark_zones() )
        {
            pushCurrentCommit( client, message );
        }
        else if( std::optional<bool> filled = pushAndRefillZones( client, message, !aCtx.Request.refill_zones() ) )
        {
            response.set_zones_stale( !*filled );
        }
        else
        {
            m_appliedEdits.erase( remembered() );
            drop();
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST, "refill_zones and mark_zones are for boards only" ) );
        }
    }
    catch( const std::exception& )
    {
        if( auto it = remembered(); it != m_appliedEdits.end() )
            m_appliedEdits.erase( it );

        throw;
    }

    if( auto it = remembered(); it != m_appliedEdits.end() )
        it->second = response;

    return response;
}
