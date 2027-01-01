/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Jon Evans <jon@craftyjon.com>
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

#include <set>
#include <fmt/ranges.h>
#include <magic_enum.hpp>

#include <common.h>
#include <api/api_change_scope.h>
#include <api/api_handler_board.h>
#include <api/api_pcb_utils.h>
#include <api/api_enums.h>
#include <api/api_utils.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <constraints/pcb_constraint.h>
#include <footprint.h>
#include <kicad_clipboard.h>
#include <pad.h>
#include <pcb_base_edit_frame.h>
#include <pcb_field.h>
#include <pcb_group.h>
#include <generators/pcb_tuning_pattern.h>
#include <tools/generator_tool.h>
#include <pcb_track.h>
#include <router/pns_helpers.h>
#include <board_tables/generated_table_refresh.h>
#include <pcb_generated_table.h>
#include <pcb_table.h>
#include <pcb_tablecell.h>
#include <pcb_3d_body.h>

#include <layer_ids.h>
#include <project.h>
#include <tool/common_tools.h>
#include <tool/tool_manager.h>
#include <tools/pcb_actions.h>
#include <tools/pcb_selection_tool.h>
#include <widgets/appearance_controls.h>
#include <widgets/mdw_member_index.h>
#include <zone.h>

#include <api/common/types/base_types.pb.h>

using namespace kiapi::common::commands;
using types::CommandStatus;

using types::DocumentType;
using types::ItemRequestStatus;


API_HANDLER_BOARD::API_HANDLER_BOARD( std::shared_ptr<BOARD_CONTEXT> aContext,
                                      EDA_BASE_FRAME* aFrame ) :
        API_HANDLER_EDITOR( aFrame ),
        m_context( std::move( aContext ) )
{
    wxCHECK( m_context, /* void */ );

    registerHandler<RunAction, RunActionResponse>( &API_HANDLER_BOARD::handleRunAction );

    registerHandler<GetItemsById, GetItemsResponse>( &API_HANDLER_BOARD::handleGetItemsById );

    registerHandler<GetSelection, SelectionResponse>( &API_HANDLER_BOARD::handleGetSelection );
    registerHandler<ClearSelection, Empty>( &API_HANDLER_BOARD::handleClearSelection );
    registerHandler<AddToSelection, SelectionResponse>( &API_HANDLER_BOARD::handleAddToSelection );
    registerHandler<RemoveFromSelection, SelectionResponse>(
            &API_HANDLER_BOARD::handleRemoveFromSelection );
    registerHandler<FocusOnItems, Empty>( &API_HANDLER_BOARD::handleFocusOnItems );

    registerHandler<GetBoardStackup, BoardStackupResponse>( &API_HANDLER_BOARD::handleGetStackup );
    registerHandler<GetBoardEnabledLayers, BoardEnabledLayersResponse>(
        &API_HANDLER_BOARD::handleGetBoardEnabledLayers );
    registerHandler<GetGraphicsDefaults, GraphicsDefaultsResponse>(
            &API_HANDLER_BOARD::handleGetGraphicsDefaults );
    registerHandler<GetBoundingBox, GetBoundingBoxResponse>( &API_HANDLER_BOARD::handleGetBoundingBox );
    registerHandler<GetBoardBoundingBox, BoardBoundingBoxResponse>(
            &API_HANDLER_BOARD::handleGetBoardBoundingBox );
    registerHandler<GetPadShapeAsPolygon, PadShapeAsPolygonResponse>(
            &API_HANDLER_BOARD::handleGetPadShapeAsPolygon );
    registerHandler<CheckItemCollisions, ItemCollisionsResponse>(
            &API_HANDLER_BOARD::handleCheckItemCollisions );
    registerHandler<CheckPadstackPresenceOnLayers, PadstackPresenceResponse>(
            &API_HANDLER_BOARD::handleCheckPadstackPresenceOnLayers );
    registerHandler<ExpandTextVariables, ExpandTextVariablesResponse>(
            &API_HANDLER_BOARD::handleExpandTextVariables );

    registerHandler<InteractiveMoveItems, Empty>( &API_HANDLER_BOARD::handleInteractiveMoveItems );
    registerHandler<FlipItems, FlipItemsResponse>( &API_HANDLER_BOARD::handleFlipItems, false, true );

    registerHandler<SaveDocumentToString, SavedDocumentResponse>(
            &API_HANDLER_BOARD::handleSaveDocumentToString );
    registerHandler<SaveSelectionToString, SavedSelectionResponse>(
            &API_HANDLER_BOARD::handleSaveSelectionToString );
    registerHandler<ParseAndCreateItemsFromString, CreateItemsResponse>(
            &API_HANDLER_BOARD::handleParseAndCreateItemsFromString );
    registerHandler<GetVisibleLayers, BoardLayers>( &API_HANDLER_BOARD::handleGetVisibleLayers );
    registerHandler<SetVisibleLayers, Empty>( &API_HANDLER_BOARD::handleSetVisibleLayers );
    registerHandler<GetActiveLayer, BoardLayerResponse>( &API_HANDLER_BOARD::handleGetActiveLayer );
    registerHandler<SetActiveLayer, Empty>( &API_HANDLER_BOARD::handleSetActiveLayer );
}


std::optional<ApiResponseStatus> API_HANDLER_BOARD::checkForHeadless(
        const std::string& aCommandName ) const
{
    if( m_frame )
        return std::nullopt;

    ApiResponseStatus e;
    e.set_status( ApiStatusCode::AS_UNIMPLEMENTED );
    e.set_error_message( fmt::format( "{} is not available in headless mode", aCommandName ) );
    return e;
}


BOARD_ITEM_CONTAINER* API_HANDLER_BOARD::getDefaultContainer()
{
    return board();
}


void API_HANDLER_BOARD::pushCurrentCommit( const std::string& aClientName,
                                            const wxString& aMessage, int aCommitFlags )
{
    // A request whose every item was refused leaves an empty commit, which must not dirty the board
    auto       it = m_commits.find( aClientName );
    const bool changed = it != m_commits.end() && !it->second.second->Empty();

    PCB_SELECTION_TOOL* selectionTool = toolManager()->GetTool<PCB_SELECTION_TOOL>();
    std::vector<KIID>   selected;

    if( selectionTool )
    {
        for( const EDA_ITEM* item : selectionTool->GetSelection() )
            selected.push_back( item->m_Uuid );
    }

    API_HANDLER_EDITOR::pushCurrentCommit( aClientName, aMessage, aCommitFlags );

    // An update puts a new footprint in the place of the old one.  What the user had selected of that is selected in the new one
    bool replaced = false;

    for( const KIID& id : selected )
    {
        if( BOARD_ITEM* item = board()->ResolveItem( id, true ); item && !selectionTool->GetSelection().Contains( item ) )
        {
            selectionTool->AddItemToSel( item, true );
            replaced = true;
        }
    }

    if( replaced )
        toolManager()->PostEvent( EVENTS::SelectedEvent );   // After what the push has posted

    if( changed )
        onCommitPushed();
}


std::string API_HANDLER_BOARD::problemIn( const google::protobuf::Any& aResponse ) const
{
    FlipItemsResponse                   flipped;
    UpdateFootprintsFromLibraryResponse updated;

    if( aResponse.UnpackTo( &updated ) )
    {
        for( const FootprintUpdateResult& result : updated.footprints() )
        {
            if( !result.message().empty() )
                return fmt::format( "{}: {}", result.reference(), result.message() );
        }

        return {};
    }

    if( !aResponse.UnpackTo( &flipped ) )
        return API_HANDLER_EDITOR::problemIn( aResponse );

    for( const ItemFlipResult& result : flipped.flipped_items() )
    {
        if( result.status().code() != ItemStatusCode::ISC_OK )
            return result.status().error_message();
    }

    return {};
}


void API_HANDLER_BOARD::onCommitReverted()
{
    if( !m_frame )
        return;

    // The revert has posted events about the selection.  Without another one they would wait for the
    // person's next move of the mouse, and the point editor's handles stay on items that are gone
    toolManager()->ProcessEvent( { TC_MESSAGE, TA_MODEL_CHANGE, AS_GLOBAL } );
    m_frame->Refresh();
}


std::unique_ptr<COMMIT> API_HANDLER_BOARD::createCommit()
{
    if( m_frame )
        return std::make_unique<BOARD_COMMIT>( static_cast<EDA_DRAW_FRAME*>( m_frame ) );

    bool isFootprintEditor = thisDocumentType() == kiapi::common::types::DOCTYPE_FOOTPRINT;

    return std::make_unique<BOARD_COMMIT>( toolManager(), !isFootprintEditor, isFootprintEditor );
}


std::optional<BOARD_ITEM*> API_HANDLER_BOARD::getItemById( const KIID& aId ) const
{
    BOARD_ITEM* item = board()->ResolveItem( aId, true );

    if( !item )
        return std::nullopt;

    return item;
}


/// True if aItem or its footprint was added in aCommit: its edits are part of that addition
static bool isStagedAdd( BOARD_COMMIT* aCommit, BOARD_ITEM* aItem )
{
    return ( aCommit->GetStatus( aItem ) & CHT_TYPE ) == CHT_ADD;
}


static bool isStagedRemoval( BOARD_COMMIT* aCommit, BOARD_ITEM* aItem )
{
    return ( aCommit->GetStatus( aItem ) & CHT_TYPE ) == CHT_REMOVE;
}


/// Stages a change of the members of aItem's group.
/// @return the group; nullptr if there is none or the commit deletes it
static PCB_GROUP* modifyParentGroup( BOARD_COMMIT* aCommit, BOARD_ITEM* aItem )
{
    PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( aItem->GetParentGroup() );

    if( !group || isStagedRemoval( aCommit, group ) )
        return nullptr;

    aCommit->Modify( group );
    return group;
}


/**
 * While it lives, the board has the tracks, footprints, drawings and zones that it will have after the push of a commit.
 *
 * The router works on what is on the board.  Without this, a tuning pattern could neither be laid on what the commit adds nor
 * around it, and two patterns of one commit on the same track would each replace it.
 *
 * What the router takes out of the commit again, such as the tracks of a pattern laid before, is freed at the end: nobody has
 * it any more.
 */
class STAGED_BOARD
{
public:
    STAGED_BOARD( BOARD* aBoard, BOARD_COMMIT* aCommit ) :
            m_board( aBoard ),
            m_commit( aCommit )
    {
        std::unordered_set<const BOARD_ITEM*> removed;

        for( const auto& [staged, change] : aCommit->StagedItems() )
        {
            if( change == CHT_ADD )
                m_added.push_back( static_cast<BOARD_ITEM*>( staged ) );
            else if( change == CHT_REMOVE )
                removed.insert( static_cast<BOARD_ITEM*>( staged ) );
        }

        m_swapped = !m_added.empty() || !removed.empty();

        if( !m_swapped )
            return;

        auto isRemoved =
                [&]( const BOARD_ITEM* aItem )
                {
                    return removed.contains( aItem );
                };

        // In the order that BOARD::Add() gives them in a push: of two tracks that are as near, a pattern takes the first
        std::ranges::remove_copy_if( aBoard->Tracks(), std::back_inserter( m_tracks ), isRemoved );
        std::ranges::remove_copy_if( aBoard->Footprints(), std::back_inserter( m_footprints ), isRemoved );
        std::ranges::remove_copy_if( aBoard->Drawings(), std::back_inserter( m_drawings ), isRemoved );
        std::ranges::remove_copy_if( aBoard->Zones(), std::back_inserter( m_zones ), isRemoved );

        for( BOARD_ITEM* item : m_added )
        {
            switch( item->Type() )
            {
            case PCB_TRACE_T:
            case PCB_ARC_T:
            case PCB_VIA_T:       m_tracks.push_front( static_cast<PCB_TRACK*>( item ) );     break;
            case PCB_FOOTPRINT_T: m_footprints.push_front( static_cast<FOOTPRINT*>( item ) ); break;
            case PCB_ZONE_T:      m_zones.push_back( static_cast<ZONE*>( item ) );            break;

            // The board has these in other lists, which the router doesn't look at
            case PCB_GROUP_T:
            case PCB_GENERATOR_T:
            case PCB_CONSTRAINT_T:
            case PCB_MARKER_T:
            case PCB_POINT_T:
            case PCB_NETINFO_T:   break;

            default:              m_drawings.push_front( item );                              break;
            }
        }

        m_board->SwapItemLists( m_tracks, m_footprints, m_drawings, m_zones );
    }

    ~STAGED_BOARD()
    {
        if( !m_swapped )
            return;

        m_board->SwapItemLists( m_tracks, m_footprints, m_drawings, m_zones );

        std::unordered_set<const EDA_ITEM*> staged;

        for( const auto& [item, change] : m_commit->StagedItems() )
            staged.insert( item );

        std::erase_if( m_added,
                       [&]( const BOARD_ITEM* aItem )
                       {
                           return staged.contains( aItem );
                       } );

        for( BOARD_ITEM* item : m_added )
        {
            if( EDA_GROUP* parentGroup = item->GetParentGroup() )
                parentGroup->RemoveItem( item );

            if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( item ) )
                group->RemoveAll();
        }

        for( BOARD_ITEM* item : m_added )
            delete item;
    }

    STAGED_BOARD( const STAGED_BOARD& ) = delete;
    STAGED_BOARD& operator=( const STAGED_BOARD& ) = delete;

private:
    BOARD*                   m_board;
    BOARD_COMMIT*            m_commit;
    std::vector<BOARD_ITEM*> m_added;             ///< What the commit added before
    bool                     m_swapped = false;

    /// Those of the board as it will be, and while that has them, its own
    TRACKS                   m_tracks;
    FOOTPRINTS               m_footprints;
    DRAWINGS                 m_drawings;
    ZONES                    m_zones;
};


std::string API_HANDLER_BOARD::problemForRouter( BOARD_ITEM* aItem, BOARD_COMMIT* aCommit ) const
{
    PCB_TUNING_PATTERN* pattern = dynamic_cast<PCB_TUNING_PATTERN*>( aItem );
    GENERATOR_TOOL*     tool = pattern ? ensureGeneratorTool() : nullptr;

    if( !tool )
        return {};

    const STAGED_BOARD stagedBoard( board(), aCommit );
    PCB_TRACK*         track = nullptr;
    const VECTOR2I     origin = pattern->GetPosition();
    const VECTOR2I     snapped = PNS::HELPERS::SnapToNearestTrack( origin, board(), nullptr, &track, pattern->GetLayer() );

    // It would go to the nearest track, however far away.  The meanders of one that is there already aren't further from its
    // baseline than this
    const PNS::MEANDER_SETTINGS& settings = pattern->GetSettings();

    if( !track || origin.Distance( snapped ) > std::max( { track->GetWidth(), settings.m_maxAmplitude, settings.m_spacing } ) )
    {
        return "there is no track at the origin of this tuning pattern, on its layer";
    }

    tool->Router()->SyncWorld();
    return API_CHANGE_SCOPE::TakeProblem().utf8_string();
}


std::optional<BOARD_ITEM*> API_HANDLER_BOARD::getItemById( const KIID& aId, BOARD_COMMIT* aCommit ) const
{
    std::optional<BOARD_ITEM*> item = getItemById( aId );

    // Added in this commit: it comes to the board with the push
    if( !item )
    {
        KIID id( aId );

        if( EDA_ITEM* added = aCommit->ResolveItem( id ) )
            item = static_cast<BOARD_ITEM*>( added );

        return item;
    }

    if( !isStagedRemoval( aCommit, *item ) )
        return item;

    BOARD_ITEM* replaced = ( *item )->GetParentFootprint() ? ( *item )->GetParentFootprint() : *item;

    for( const auto& [staged, change] : aCommit->StagedItems() )
    {
        if( ( change & CHT_TYPE ) != CHT_ADD || staged->m_Uuid != replaced->m_Uuid )
            continue;

        BOARD_ITEM* replacement = static_cast<BOARD_ITEM*>( staged );

        if( replaced == *item )
            return replacement;

        item.reset();
        replacement->RunOnChildren(
                [&]( BOARD_ITEM* aChild )
                {
                    if( aChild->m_Uuid == aId )
                        item = aChild;
                },
                RECURSE_MODE::RECURSE );
        return item;
    }

    return item;
}


HANDLER_RESULT<std::unique_ptr<BOARD_ITEM>> API_HANDLER_BOARD::createItemForType( KICAD_T aType,
        BOARD_ITEM_CONTAINER* aContainer )
{
    if( !aContainer )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "Tried to create an item in a null container" );
        return tl::unexpected( e );
    }

    if( aType == PCB_PAD_T && !dynamic_cast<FOOTPRINT*>( aContainer ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "Tried to create a pad in {}, which is not a footprint",
                                          aContainer->GetFriendlyName().ToStdString() ) );
        return tl::unexpected( e );
    }
    else if( aType == PCB_FOOTPRINT_T && !dynamic_cast<BOARD*>( aContainer ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "Tried to create a footprint in {}, which is not a board",
                                          aContainer->GetFriendlyName().ToStdString() ) );
        return tl::unexpected( e );
    }

    if( dynamic_cast<FOOTPRINT*>( aContainer ) )
    {
        static const std::set<KICAD_T> s_footprintItemTypes = {
            PCB_FIELD_T, PCB_BARCODE_T, PCB_TEXT_T, PCB_TEXTBOX_T, PCB_SHAPE_T,
            PCB_REFERENCE_IMAGE_T, PCB_TABLE_T, PCB_PAD_T, PCB_ZONE_T, PCB_GROUP_T,
            PCB_CONSTRAINT_T, PCB_POINT_T, PCB_DIM_ALIGNED_T, PCB_DIM_LEADER_T,
            PCB_DIM_CENTER_T, PCB_DIM_RADIAL_T, PCB_DIM_ORTHOGONAL_T, PCB_3D_BODY_T
        };

        if( !s_footprintItemTypes.contains( aType ) )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( fmt::format( "items of type {} cannot be created in a footprint",
                                              magic_enum::enum_name( aType ) ) );
            return tl::unexpected( e );
        }
    }

    std::unique_ptr<BOARD_ITEM> created = CreateItemForType( aType, aContainer );

    if( !created )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "Tried to create an item of type {}, which is unhandled",
                                          magic_enum::enum_name( aType ) ) );
        return tl::unexpected( e );
    }

    return created;
}


void API_HANDLER_BOARD::deleteItemsInternal( std::map<KIID, ItemDeletionStatus>& aItemsToDelete,
                                              const std::string& aClientName )
{
    BOARD_COMMIT* commit = static_cast<BOARD_COMMIT*>( getCurrentCommit( aClientName ) );
    std::vector<KIID> validatedItems;   // no pointers: restoring a footprint frees the children it has

    for( std::pair<const KIID, ItemDeletionStatus> pair : aItemsToDelete )
    {
        if( BOARD_ITEM* item = getItemById( pair.first, commit ).value_or( nullptr ) )
        {
            // A footprint without its mandatory fields is not a state the editor can load or
            // render; the const field accessors return nullptr and callers dereference them
            if( item->Type() == PCB_FIELD_T && static_cast<PCB_FIELD*>( item )->IsMandatory() )
            {
                aItemsToDelete[pair.first] = ItemDeletionStatus::IDS_IMMUTABLE;
                continue;
            }

            // A generated table writes its own cells, so there is nothing a client could clear
            if( IsGeneratedTableCell( item ) )
            {
                aItemsToDelete[pair.first] = ItemDeletionStatus::IDS_IMMUTABLE;
                continue;
            }

            // Undo would need the pattern as it was before the commit changed it, the router as it is now
            if( dynamic_cast<PCB_TUNING_PATTERN*>( item ) && ( commit->GetStatus( item ) & CHT_TYPE ) == CHT_MODIFY )
            {
                aItemsToDelete[pair.first] = ItemDeletionStatus::IDS_IMMUTABLE;
                continue;
            }

            validatedItems.push_back( pair.first );
            aItemsToDelete[pair.first] = ItemDeletionStatus::IDS_OK;
        }

        // Note: we don't currently support locking items from API modification, but here is where
        // to add it in the future (and return IDS_IMMUTABLE)
    }

    std::set<KIID> deletedIds;

    for( const KIID& id : validatedItems )
    {
        BOARD_ITEM* item = getItemById( id, commit ).value_or( nullptr );

        // A child goes with its footprint
        if( !item || isStagedRemoval( commit, item ) )
            continue;

        deletedIds.insert( id );

        if( item->Type() == PCB_FOOTPRINT_T )
        {
            item->RunOnChildren(
                    [&]( BOARD_ITEM* aChild )
                    {
                        deletedIds.insert( aChild->m_Uuid );
                    },
                    RECURSE_MODE::RECURSE );
        }

        if( item->Type() == PCB_TABLECELL_T )
        {
            // Cells are owned by their table; the commit removal path doesn't handle them.
            // Match the GUI delete: clear the cell contents.
            commit->Modify( item );
            static_cast<PCB_TABLECELL*>( item )->SetText( wxEmptyString );
        }
        else if( item->GetParentFootprint() && thisDocumentType() == types::DocumentType::DOCTYPE_PCB )
        {
            commit->RemoveFromFootprint( item );
        }
        else
        {
            // Out of its group now, not at the push: a later edit of the group must not meet it
            if( PCB_GROUP* parentGroup = modifyParentGroup( commit, item ) )
                parentGroup->RemoveItem( item );

            if( item->Type() == PCB_GENERATOR_T && ensureGeneratorTool() )
            {
                PCB_GENERATOR*              generator = static_cast<PCB_GENERATOR*>( item );
                std::vector<BOARD_ITEM*>    made;
                std::optional<STAGED_BOARD> stagedBoard;

                // An update of it in this commit goes first, with the vias that made
                for( BOARD_ITEM* member : generator->GetBoardItems() )
                {
                    if( isStagedAdd( commit, member ) )
                        made.push_back( member );
                    else
                        commit->RestoreItem( member );
                }

                commit->RestoreItem( generator );

                if( dynamic_cast<PCB_TUNING_PATTERN*>( generator ) )
                {
                    // It puts the straight track in the place of the ones it made
                    stagedBoard.emplace( board(), commit );
                }
                else
                {
                    for( BOARD_ITEM* member : made )
                        commit->RemoveOrDiscard( member );
                }

                toolManager()->RunSynchronousAction<PCB_GENERATOR*>( PCB_ACTIONS::genRemove, commit, generator );
            }
            else
            {
                commit->RestoreItem( item );
                commit->RemoveOrDiscard( item );
            }
        }
    }

    // As in the editor, constraints go with the last of their members
    std::map<KIID, ItemDeletionStatus> orphans;

    auto isGone =
            [&]( const CONSTRAINT_MEMBER& aMember )
            {
                std::optional<BOARD_ITEM*> item = getItemById( aMember.m_item, commit );
                return !item || isStagedRemoval( commit, *item );
            };

    auto findOrphans =
            [&]( const CONSTRAINTS& aConstraints )
            {
                for( PCB_CONSTRAINT* constraint : aConstraints )
                {
                    if( !isStagedRemoval( commit, constraint )
                        && std::ranges::any_of( constraint->GetMembers(),
                                                [&]( const CONSTRAINT_MEMBER& aMember )
                                                {
                                                    return deletedIds.contains( aMember.m_item );
                                                } )
                        && std::ranges::all_of( constraint->GetMembers(), isGone ) )
                    {
                        orphans[constraint->m_Uuid] = ItemDeletionStatus::IDS_UNKNOWN;
                    }
                }
            };

    findOrphans( board()->Constraints() );

    for( FOOTPRINT* footprint : board()->Footprints() )
        findOrphans( footprint->Constraints() );

    if( !orphans.empty() )
        deleteItemsInternal( orphans, aClientName );   // Pushes the commit, too
    else if( !m_activeClients.count( aClientName ) )
        pushCurrentCommit( aClientName, _( "Deleted items via API" ) );
}


GENERATOR_TOOL* API_HANDLER_BOARD::ensureGeneratorTool() const
{
    TOOL_MANAGER* mgr = toolManager();

    if( !mgr->FindTool( GENERATOR_TOOL_NAME ) )
    {
        mgr->RegisterTool( new GENERATOR_TOOL );
        mgr->ResetTools( TOOL_BASE::RUN );
    }

    return mgr->GetTool<GENERATOR_TOOL>();
}


void API_HANDLER_BOARD::regenerateGenerators( GENERATOR_TOOL* aTool, BOARD_COMMIT* aCommit,
                                              const std::vector<PCB_GENERATOR*>& aGenerators,
                                              std::function<void( const KIID&, ItemStatus )> aResultHandler ) const
{
    BOARD* board = this->board();

    for( PCB_GENERATOR* generator : aGenerators )
    {
        ItemStatus                  status;
        std::optional<STAGED_BOARD> stagedBoard;

        if( dynamic_cast<PCB_TUNING_PATTERN*>( generator ) )
            stagedBoard.emplace( board, aCommit );

        try
        {
            generator->EditStart( aTool, board, aCommit );
            bool ok = generator->Update( aTool, board, aCommit );

            if( ok )
                generator->EditFinish( aTool, board, aCommit );
            else
                generator->EditCancel( aTool, board, aCommit );

            status.set_code( ok ? ItemStatusCode::ISC_OK : ItemStatusCode::ISC_INVALID_DATA );

            if( !ok )
            {
                status.set_error_message( "the generator reported an update failure; a tuning pattern needs a track from its "
                                          "origin to its end, on its layer" );
            }
        }
        catch( const std::exception& exc )
        {
            status.set_code( ItemStatusCode::ISC_INVALID_DATA );
            status.set_error_message( fmt::format( "regeneration exception: {}", exc.what() ) );
        }

        if( aResultHandler )
            aResultHandler( generator->m_Uuid, status );
    }
}


std::optional<EDA_ITEM*> API_HANDLER_BOARD::getItemFromDocument(
        const DocumentSpecifier& aDocument, const KIID& aId )
{
    if( !validateDocument( aDocument ) )
        return std::nullopt;

    return getItemById( aId );
}


HANDLER_RESULT<ItemRequestStatus> API_HANDLER_BOARD::handleCreateUpdateItemsInternal( bool aCreate,
        const std::string& aClientName,
        const types::ItemHeader &aHeader,
        const google::protobuf::RepeatedPtrField<google::protobuf::Any>& aItems,
        std::function<void( ItemStatus, google::protobuf::Any )> aItemHandler,
        const API_CAPABILITY_SET& aActiveCapabilities )
{
    ApiResponseStatus e;

    auto containerResult = validateItemHeaderDocument( aHeader );

    if( !containerResult && containerResult.error().status() == ApiStatusCode::AS_UNHANDLED )
    {
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }
    else if( !containerResult )
    {
        e.CopyFrom( containerResult.error() );
        return tl::unexpected( e );
    }

    BOARD* board = this->board();
    BOARD_ITEM_CONTAINER* container = getDefaultContainer();
    BOARD_COMMIT*         commit = static_cast<BOARD_COMMIT*>( getCurrentCommit( aClientName ) );

    if( containerResult->has_value() )
    {
        const KIID& containerId = **containerResult;
        std::optional<BOARD_ITEM*> optItem = getItemById( containerId, commit );

        if( optItem && !isStagedRemoval( commit, *optItem ) )
        {
            container = dynamic_cast<BOARD_ITEM_CONTAINER*>( *optItem );

            if( !container )
            {
                e.set_status( ApiStatusCode::AS_BAD_REQUEST );
                e.set_error_message( fmt::format( "The requested container {} is not a valid board item container",
                                                  containerId.AsStdString() ) );
                return tl::unexpected( e );
            }
        }
        else
        {
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( fmt::format( "The requested container {} does not exist in this document",
                                              containerId.AsStdString() ) );
            return tl::unexpected( e );
        }
    }

    // All are unpacked before any is staged: what a request staged cannot be taken back out of an open commit
    // for sure, as staging may discard what the commit had before
    struct UNPACKED_ITEM
    {
        ItemStatus                  status;     ///< Why there is no item
        std::unique_ptr<FOOTPRINT>  scratch;
        std::unique_ptr<BOARD_ITEM> item;
    };

    std::vector<UNPACKED_ITEM> unpackedItems;

    for( const google::protobuf::Any& anyItem : aItems )
    {
        UNPACKED_ITEM& unpackedItem = unpackedItems.emplace_back();
        ItemStatus&    status = unpackedItem.status;
        std::optional<KICAD_T> type = TypeNameFromAny( anyItem );

        if( !type )
        {
            status.set_code( ItemStatusCode::ISC_INVALID_TYPE );
            status.set_error_message( fmt::format( "Could not decode a valid type from {}", anyItem.type_url() ) );
            continue;
        }

        if( type == PCB_DIMENSION_T )
        {
            board::types::Dimension dimension;

            if( !anyItem.UnpackTo( &dimension ) )
            {
                status.set_code( ItemStatusCode::ISC_INVALID_TYPE );
                status.set_error_message( "Failed to unpack dimension" );
                continue;
            }

            type = DimensionTypeFromProto( dimension );
        }

        if( *type == PCB_SHAPE_T )
        {
            board::types::BoardGraphicShape shape;

            if(! anyItem.UnpackTo( &shape ) )
            {
                status.set_code( ItemStatusCode::ISC_INVALID_TYPE );
                status.set_error_message( "Failed to unpack shape" );
                continue;
            }

            if( shape.has_pad_custom_shape_options() )
            {
                status.set_code( ItemStatusCode::ISC_INVALID_DATA );
                status.set_error_message( "pad_custom_shape_options are only valid on shapes inside a pad's "
                                          "padstack custom shapes" );
                continue;
            }
        }

        // An update names no container, and these cannot be made outside of a footprint: unpack them in a
        // scratch one to learn which item is meant, they are unpacked again under its real parent below.
        // The item points at it until then.
        std::unique_ptr<FOOTPRINT>& scratch = unpackedItem.scratch;

        if( !aCreate && container->Type() != PCB_FOOTPRINT_T
            && ( *type == PCB_FIELD_T || *type == PCB_PAD_T || *type == PCB_3D_BODY_T ) )
        {
            scratch = std::make_unique<FOOTPRINT>( board );
        }

        HANDLER_RESULT<std::unique_ptr<BOARD_ITEM>> creationResult =
                [&]() -> HANDLER_RESULT<std::unique_ptr<BOARD_ITEM>>
                {
                    if( *type == PCB_GENERATOR_T )
                    {
                        std::optional<wxString> generatorType = GeneratorTypeFromAny( anyItem );

                        if( !generatorType )
                        {
                            ApiResponseStatus genError;
                            genError.set_error_message( fmt::format( "could not decode a generator from {}",
                                                                     anyItem.type_url() ) );
                            return tl::unexpected( genError );
                        }

                        std::unique_ptr<BOARD_ITEM> genItem = CreateGeneratorForType( *generatorType, container );

                        if( !genItem )
                        {
                            ApiResponseStatus genError;
                            genError.set_error_message( fmt::format( "generator type {} is not registered",
                                                                     generatorType->ToStdString() ) );
                            return tl::unexpected( genError );
                        }

                        return HANDLER_RESULT<std::unique_ptr<BOARD_ITEM>>( std::move( genItem ) );
                    }

                    return createItemForType( *type, scratch ? scratch.get() : container );
                }();

        if( !creationResult )
        {
            status.set_code( ItemStatusCode::ISC_INVALID_TYPE );
            status.set_error_message( creationResult.error().error_message() );
            continue;
        }

        std::unique_ptr<BOARD_ITEM>& item = unpackedItem.item;
        item = std::move( *creationResult );

        bool unpacked = false;

        if( item->Type() == PCB_GENERATOR_T )
            unpacked = item->Deserialize( anyItem );
        else if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( item.get() ) )
            unpacked = group->DeserializeGroup( anyItem, commit );
        else
            unpacked = DeserializeApiItem( *item, anyItem, aActiveCapabilities );

        if( !unpacked )
        {
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( fmt::format( "could not unpack {} from request",
                                              item->GetClass().ToStdString() ) );
            return tl::unexpected( e );
        }
    }

    // What the commit has yet to put on the board, with its children: a search through the commit for each item takes long
    std::unordered_set<KIID> stagedIds;

    auto noteStaged =
            [&]( BOARD_ITEM* aItem )
            {
                stagedIds.insert( aItem->m_Uuid );
                aItem->RunOnChildren(
                        [&]( BOARD_ITEM* aChild )
                        {
                            stagedIds.insert( aChild->m_Uuid );
                        },
                        RECURSE_MODE::RECURSE );
            };

    for( const auto& [staged, change] : commit->StagedItems() )
    {
        if( ( change & CHT_TYPE ) == CHT_ADD )
            noteStaged( static_cast<BOARD_ITEM*>( staged ) );
    }

    for( int ii = 0; ii < aItems.size(); ++ii )
    {
        const google::protobuf::Any& anyItem = aItems[ii];
        std::unique_ptr<BOARD_ITEM>  item = std::move( unpackedItems[ii].item );
        ItemStatus                   status;

        if( !item )
        {
            aItemHandler( unpackedItems[ii].status, anyItem );
            continue;
        }

        // The message's cells were written under its old metadata, so they must be regenerated to match the new.
        // An update only carries settings, which are applied to the live table below
        if( aCreate && IsGeneratedTableType( item->Type() ) )
            static_cast<PCB_GENERATED_TABLE*>( item.get() )->RebuildCells( *board );

        if( std::vector<wxString> removed = item->RemoveConflictingCustomProperties(); !removed.empty() )
        {
            auto as_str =
                    []( const wxString& aIn )
                    {
                        return std::string( aIn.ToUTF8() );
                    };

            status.set_code( ItemStatusCode::ISC_INVALID_DATA );
            status.set_error_message( fmt::format( "Invalid custom properties for item {}: property name(s) '{}' "
                                                   "already in use",
                                                   item->m_Uuid.AsStdString(),
                                                   fmt::join( std::views::transform( removed, as_str ), ", " ) ) );

            aItemHandler( status, anyItem );
            continue;
        }

        std::optional<BOARD_ITEM*> optItem = getItemById( item->m_Uuid );

        if( optItem || stagedIds.contains( item->m_Uuid ) )
            optItem = getItemById( item->m_Uuid, commit );

        // Deleted earlier in this commit: staging a modification would cancel that, and its ID is free again
        if( optItem && isStagedRemoval( commit, *optItem ) )
            optItem.reset();

        if( aCreate && optItem )
        {
            status.set_code( ItemStatusCode::ISC_EXISTING );
            status.set_error_message( fmt::format( "an item with UUID {} already exists",
                                                   item->m_Uuid.AsStdString() ) );
            aItemHandler( status, anyItem );
            continue;
        }
        else if( !aCreate && !optItem )
        {
            status.set_code( ItemStatusCode::ISC_NONEXISTENT );
            status.set_error_message( fmt::format( "an item with UUID {} does not exist",
                                                   item->m_Uuid.AsStdString() ) );
            aItemHandler( status, anyItem );
            continue;
        }

        if( !aCreate && ( *optItem )->Type() != item->Type() )
        {
            status.set_code( ItemStatusCode::ISC_INVALID_TYPE );
            status.set_error_message( fmt::format( "item {} is of type {}, not {}",
                                                   item->m_Uuid.AsStdString(),
                                                   magic_enum::enum_name( ( *optItem )->Type() ),
                                                   magic_enum::enum_name( item->Type() ) ) );
            aItemHandler( status, anyItem );
            continue;
        }

        // A generated table rewrites its cells from the board, and a new cell would be a row with no key
        if( item->Type() == PCB_TABLECELL_T
            && ( aCreate ? IsGeneratedTableType( container->Type() ) : IsGeneratedTableCell( *optItem ) ) )
        {
            status.set_code( ItemStatusCode::ISC_IMMUTABLE );
            status.set_error_message( fmt::format( "cells of generated table {} cannot be modified",
                                                   ( aCreate ? container->m_Uuid : ( *optItem )->GetParent()->m_Uuid )
                                                           .AsStdString() ) );
            aItemHandler( status, anyItem );
            continue;
        }

        if( aCreate
            && !item->FitsEnabledLayers( board->GetEnabledLayers(), board->GetCopperLayerCount() ) )
        {
            status.set_code( ItemStatusCode::ISC_INVALID_DATA );
            status.set_error_message( "attempted to add item with no overlapping layers with the board" );
            aItemHandler( status, anyItem );
            continue;
        }

        status.set_code( ItemStatusCode::ISC_OK );
        google::protobuf::Any newItem;

        auto noteResult =
                [&]( const KIID&, const ItemStatus& aResult )
                {
                    status = aResult;
                };

        if( item->Type() == PCB_GROUP_T )
        {
            // An update changes the group in place: its members, its own group and the undo list point at it
            PCB_GROUP*             incoming = static_cast<PCB_GROUP*>( item.get() );
            PCB_GROUP*             group = aCreate ? incoming : static_cast<PCB_GROUP*>( *optItem );
            board::types::Group    proto;
            std::vector<EDA_ITEM*> members;

            std::vector<std::string> leftOut;

            anyItem.UnpackTo( &proto );

            // As this commit has them: the replacements of those it updated, none it deletes
            for( const types::KIID& memberId : proto.items() )
            {
                KIID      kiid( memberId.value() );
                EDA_ITEM* member = getItemById( kiid, commit ).value_or( nullptr );

                if( !member )
                    member = commit->ResolveItem( kiid );

                if( member && !isStagedRemoval( commit, static_cast<BOARD_ITEM*>( member ) ) )
                    members.push_back( member );
                else
                    leftOut.push_back( memberId.value() );
            }

            if( !checkGroupMembers( group, members, leftOut, status ) )
            {
                aItemHandler( status, anyItem );
                continue;
            }

            if( !aCreate )
            {
                commit->Modify( group );
                group->SetName( incoming->GetName() );
                group->SetLocked( incoming->IsLocked() );
                group->SetCustomProperties( incoming->GetCustomProperties() );

                if( proto.has_lib_id() )
                    group->SetDesignBlockLibId( incoming->GetDesignBlockLibId() );
            }

            group->ReplaceItems( members, *commit );
        }

        if( aCreate )
        {
            if( item->Type() == PCB_TABLECELL_T )
            {
                PCB_TABLE* table = dynamic_cast<PCB_TABLE*>( container );

                if( !table )
                {
                    status.set_code( ItemStatusCode::ISC_INVALID_DATA );
                    status.set_error_message( "a table cell must target a table container" );
                    aItemHandler( status, anyItem );
                    continue;
                }

                PCB_TABLECELL* cell = static_cast<PCB_TABLECELL*>( item.release() );
                commit->Modify( table );
                table->AddCell( cell );
                cell->Serialize( newItem );
            }
            else if( container->Type() == PCB_FOOTPRINT_T && thisDocumentType() == types::DocumentType::DOCTYPE_PCB )
            {
                // On a board a commit knows whole footprints only: an addition to one is its modification
                if( !isStagedAdd( commit, container ) )
                    commit->Modify( container );

                BOARD_ITEM* child = item.release();
                container->Add( child );

                if( KIGFX::VIEW* view = toolManager()->GetView(); view && !isStagedAdd( commit, container ) )
                    view->Add( child );

                SerializeApiItem( *child, newItem, aActiveCapabilities );
            }
            else if( std::string problem = problemForRouter( item.get(), commit ); !problem.empty() )
            {
                status.set_code( ItemStatusCode::ISC_INVALID_DATA );
                status.set_error_message( problem );
                aItemHandler( status, anyItem );
                continue;
            }
            else
            {
                if( item->Type() == PCB_FOOTPRINT_T || BaseType( item->Type() ) == PCB_TABLE_T )
                {
                    // Ensure children have unique identifiers; in case the API client created
                    // this new item by cloning an existing one and only changing the parent UUID.
                    std::map<KIID, KIID> newIds;

                    item->RunOnChildren(
                            [&]( BOARD_ITEM* aChild )
                            {
                                KIID id = aChild->m_Uuid;
                                aChild->ResetUuid();
                                newIds[id] = aChild->m_Uuid;
                            },
                            RECURSE );

                    // Constraints name their members by them
                    item->RunOnChildren(
                            [&]( BOARD_ITEM* aChild )
                            {
                                aChild->RemapKIIDs( newIds );
                            },
                            RECURSE );
                }

                BOARD_ITEM* newBoardItem = item.get();
                SerializeApiItem( *item, newItem, aActiveCapabilities );
                commit->Add( item.release() );
                noteStaged( newBoardItem );

                if( newBoardItem->Type() == PCB_GENERATOR_T )
                {
                    if( GENERATOR_TOOL* genTool = ensureGeneratorTool() )
                        regenerateGenerators( genTool, commit, { static_cast<PCB_GENERATOR*>( newBoardItem ) }, noteResult );

                    if( status.code() != ItemStatusCode::ISC_OK )
                    {
                        commit->RemoveOrDiscard( newBoardItem );
                        aItemHandler( status, anyItem );
                        continue;
                    }

                    // The regeneration may have added members
                    newBoardItem->Serialize( newItem );
                }
            }
        }
        else
        {
            BOARD_ITEM* boardItem = *optItem;

            if( boardItem->Type() == PCB_GENERATOR_T )
            {
                boardItem->Serialize( newItem );

                // Regenerating replaces its tracks: not for a generator that is sent back as it was read
                if( newItem.value() != anyItem.value() )
                {
                    if( std::string problem = problemForRouter( item.get(), commit ); !problem.empty() )
                    {
                        status.set_code( ItemStatusCode::ISC_INVALID_DATA );
                        status.set_error_message( problem );
                        aItemHandler( status, anyItem );
                        continue;
                    }

                    PCB_GENERATOR*                  generator = static_cast<PCB_GENERATOR*>( boardItem );
                    std::unordered_set<BOARD_ITEM*> members = generator->GetBoardItems();
                    const google::protobuf::Any     before = newItem;
                    const bool                      isStaged = commit->GetStatus( generator ) != 0;

                    auto setTo =
                            [&]( const google::protobuf::Any& aState )
                            {
                                generator->Deserialize( aState );

                                // It replaces the members it had, also those that are not on the board yet
                                for( BOARD_ITEM* member : members )
                                    generator->AddItem( member );
                            };

                    commit->Modify( generator );
                    setTo( anyItem );

                    if( GENERATOR_TOOL* genTool = ensureGeneratorTool() )
                        regenerateGenerators( genTool, commit, { generator }, noteResult );

                    if( status.code() != ItemStatusCode::ISC_OK )
                    {
                        if( isStaged )
                            setTo( before );
                        else
                            commit->RestoreItem( generator );

                        aItemHandler( status, anyItem );
                        continue;
                    }

                    generator->Serialize( newItem );
                }
            }

            // A client cannot format generated cells, so the live cells hold the only formatting and a copy would
            // drop it. The message's settings are applied to the live table instead
            else if( IsGeneratedTableType( boardItem->Type() ) )
            {
                PCB_GENERATED_TABLE* table = static_cast<PCB_GENERATED_TABLE*>( boardItem );

                commit->Modify( table );
                table->ApplySettings( *static_cast<PCB_GENERATED_TABLE*>( item.get() ) );
                table->RebuildCells( *board );
                table->Serialize( newItem );
            }

            // Footprints can't be modified by CopyFrom at the moment because the commit system
            // doesn't currently know what to do with a footprint that has had its children
            // replaced with other children; which results in things like the view not having its
            // cached geometry for footprint children updated when you move a footprint around.
            else if( boardItem->Type() == PCB_FOOTPRINT_T )
            {
                // The new footprint takes the place of the old one in its group now, not at the push: a
                // later edit of the group must not meet both
                PCB_GROUP* parentGroup = modifyParentGroup( commit, boardItem );

                if( parentGroup )
                    parentGroup->RemoveItem( boardItem );

                // The message of a copy may still have the children's ids of the footprint it was made from
                std::set<KIID>       own;
                std::map<KIID, KIID> newIds;

                boardItem->RunOnChildren(
                        [&]( BOARD_ITEM* aChild )
                        {
                            own.insert( aChild->m_Uuid );
                        },
                        RECURSE );

                item->RunOnChildren(
                        [&]( BOARD_ITEM* aChild )
                        {
                            const KIID id = aChild->m_Uuid;

                            if( own.contains( id ) )
                                return;

                            const BOARD_ITEM* used = getItemById( id ).value_or( nullptr );
                            const FOOTPRINT*  user = used ? used->GetParentFootprint() : nullptr;

                            // One that this commit has deleted may come back
                            if( used ? !user || user->m_Uuid != boardItem->m_Uuid : stagedIds.contains( id ) )
                            {
                                aChild->ResetUuid();
                                newIds[id] = aChild->m_Uuid;
                            }
                        },
                        RECURSE );

                if( !newIds.empty() )
                {
                    item->RunOnChildren(
                            [&]( BOARD_ITEM* aChild )
                            {
                                aChild->RemapKIIDs( newIds );
                            },
                            RECURSE );
                }

                noteStaged( item.get() );
                commit->RestoreItem( boardItem );
                commit->RemoveOrDiscard( boardItem );
                SerializeApiItem( *item, newItem, aActiveCapabilities );

                BOARD_ITEM* newBoardItem = item.release();
                commit->Add( newBoardItem );

                if( parentGroup )
                    parentGroup->AddItem( newBoardItem );
            }
            else if( boardItem->Type() == PCB_GROUP_T )
            {
                SerializeApiItem( *boardItem, newItem, aActiveCapabilities );   // changed above
            }
            else
            {
                EDA_GROUP*  parentGroup = boardItem->GetParentGroup();
                BOARD_ITEM* parent = boardItem->GetParent();

                // Footprint children store geometry in the footprint frame, so unpack again under the real parent
                if( parent && item->GetParent() != parent )
                {
                    item->SetParent( parent );

                    if( !DeserializeApiItem( *item, anyItem, aActiveCapabilities ) )
                    {
                        status.set_code( ItemStatusCode::ISC_INVALID_DATA );
                        status.set_error_message( "could not unpack the item under its parent" );
                        aItemHandler( status, anyItem );
                        continue;
                    }
                }

                if( !isStagedAdd( commit, boardItem ) )
                    commit->Modify( boardItem );

                // It may be selected, and hidden in the view for that
                const EDA_ITEM_FLAGS flags = boardItem->GetFlags();

                boardItem->CopyFrom( item.get() );
                boardItem->ClearFlags();
                boardItem->SetFlags( flags );

                if( parentGroup )
                    boardItem->SetParentGroup( parentGroup );

                if( parent )
                    boardItem->SetParent( parent );

                SerializeApiItem( *boardItem, newItem, aActiveCapabilities );
            }
        }

        aItemHandler( status, newItem );
    }

    if( !m_activeClients.count( aClientName ) )
    {
        pushCurrentCommit( aClientName, aCreate ? _( "Created items via API" )
                                                : _( "Modified items via API" ) );
    }

    return ItemRequestStatus::IRS_OK;
}


std::vector<KICAD_T> API_HANDLER_BOARD::parseRequestedItemTypes(
        const google::protobuf::RepeatedField<int>& aTypes )
{
    std::vector<KICAD_T> types;

    for( int typeRaw : aTypes )
    {
        auto typeMessage = static_cast<common::types::KiCadObjectType>( typeRaw );
        KICAD_T type = FromProtoEnum<KICAD_T>( typeMessage );

        if( type != TYPE_NOT_INIT )
            types.emplace_back( type );
    }

    return types;
}


HANDLER_RESULT<RunActionResponse> API_HANDLER_BOARD::handleRunAction(
        const HANDLER_CONTEXT<RunAction>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "RunAction" ) )
        return tl::unexpected( *headless );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    RunActionResponse response;
    MDW_SILENT_SAVE silent;

    if( toolManager()->RunAction( aCtx.Request.action() ) )
        response.set_status( RunActionStatus::RAS_OK );
    else
        response.set_status( RunActionStatus::RAS_INVALID );

    return response;
}


HANDLER_RESULT<GetItemsResponse> API_HANDLER_BOARD::handleGetItemsById(
        const HANDLER_CONTEXT<GetItemsById>& aCtx )
{
    if( !validateItemHeaderDocument( aCtx.Request.header() ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    GetItemsResponse response;

    std::vector<BOARD_ITEM*> items;

    for( const kiapi::common::types::KIID& id : aCtx.Request.items() )
    {
        if( std::optional<BOARD_ITEM*> item = getItemById( KIID( id.value() ) ) )
            items.emplace_back( *item );
    }

    if( items.empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "none of the requested IDs were found or valid" );
        return tl::unexpected( e );
    }

    for( const BOARD_ITEM* item : items )
    {
        google::protobuf::Any itemBuf;
        SerializeApiItem( *item, itemBuf, aCtx.ActiveCapabilities );
        response.mutable_items()->Add( std::move( itemBuf ) );
    }

    response.set_status( ItemRequestStatus::IRS_OK );
    return response;
}


HANDLER_RESULT<SelectionResponse> API_HANDLER_BOARD::handleGetSelection(
            const HANDLER_CONTEXT<GetSelection>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "GetSelection" ) )
        return tl::unexpected( *headless );

    if( !validateItemHeaderDocument( aCtx.Request.header() ) )
    {
        ApiResponseStatus e;
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    std::set<KICAD_T> filter;

    for( KICAD_T type : parseRequestedItemTypes( aCtx.Request.types() ) )
    {
        filter.insert( type );

        if( type == PCB_DIMENSION_T )
        {
            filter.insert( PCB_DIM_ALIGNED_T );
            filter.insert( PCB_DIM_ORTHOGONAL_T );
            filter.insert( PCB_DIM_RADIAL_T );
            filter.insert( PCB_DIM_LEADER_T );
            filter.insert( PCB_DIM_CENTER_T );
        }
    }

    TOOL_MANAGER* mgr = toolManager();
    PCB_SELECTION_TOOL* selectionTool = mgr->GetTool<PCB_SELECTION_TOOL>();

    SelectionResponse response;

    for( EDA_ITEM* item : selectionTool->GetSelection() )
    {
        if( filter.empty() || filter.contains( item->Type() ) )
            SerializeApiItem( *item, *response.add_items(), aCtx.ActiveCapabilities );
    }

    return response;
}


HANDLER_RESULT<Empty> API_HANDLER_BOARD::handleClearSelection(
        const HANDLER_CONTEXT<ClearSelection>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "ClearSelection" ) )
        return tl::unexpected( *headless );

    if( !validateItemHeaderDocument( aCtx.Request.header() ) )
    {
        ApiResponseStatus e;
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    TOOL_MANAGER* mgr = toolManager();
    mgr->RunAction( ACTIONS::selectionClear );
    m_frame->Refresh();

    return Empty();
}


HANDLER_RESULT<SelectionResponse> API_HANDLER_BOARD::handleAddToSelection(
        const HANDLER_CONTEXT<AddToSelection>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "AddToSelection" ) )
        return tl::unexpected( *headless );

    if( !validateItemHeaderDocument( aCtx.Request.header() ) )
    {
        ApiResponseStatus e;
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    TOOL_MANAGER* mgr = toolManager();
    PCB_SELECTION_TOOL* selectionTool = mgr->GetTool<PCB_SELECTION_TOOL>();

    std::vector<EDA_ITEM*> toAdd;

    for( const types::KIID& id : aCtx.Request.items() )
    {
        if( std::optional<BOARD_ITEM*> item = getItemById( KIID( id.value() ) ) )
            toAdd.emplace_back( *item );
    }

    selectionTool->AddItemsToSel( &toAdd );
    m_frame->Refresh();

    SelectionResponse response;

    for( EDA_ITEM* item : selectionTool->GetSelection() )
        SerializeApiItem( *item, *response.add_items(), aCtx.ActiveCapabilities );

    return response;
}


HANDLER_RESULT<Empty> API_HANDLER_BOARD::handleFocusOnItems( const HANDLER_CONTEXT<FocusOnItems>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "FocusOnItems" ) )
        return tl::unexpected( *headless );

    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() ); !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( aCtx.Request.items().empty() )
        return tl::unexpected( MakeResponseStatus( AS_BAD_REQUEST, "no items were given to focus on" ) );

    std::optional<BOX2I>     bbox;
    std::optional<BOX2I>     bodies;    // The same without the texts of footprints
    std::vector<std::string> missing;

    for( const types::KIID& idMsg : aCtx.Request.items() )
    {
        std::optional<BOARD_ITEM*> item = getItemById( KIID( idMsg.value() ) );

        if( !item )
        {
            missing.push_back( idMsg.value() );
            continue;
        }

        const BOX2I itemBox = ( *item )->GetBoundingBox();
        const BOX2I body = ( *item )->Type() == PCB_FOOTPRINT_T
                                   ? static_cast<FOOTPRINT*>( *item )->GetBoundingBox( false )
                                   : itemBox;

        if( bbox )
        {
            bbox->Merge( itemBox );
            bodies->Merge( body );
        }
        else
        {
            bbox = itemBox;
            bodies = body;
        }
    }

    if( !missing.empty() )
    {
        return tl::unexpected(
                MakeResponseStatus( AS_BAD_REQUEST, fmt::format( "the items {} are not in the requested document",
                                                                 fmt::join( missing, ", " ) ) ) );
    }

    bbox = CenterBoxOn( *bbox, bodies->Centre() );

    if( aCtx.Request.has_margin() )
        bbox->Inflate( UnpackDistance( aCtx.Request.margin() ) );

    toolManager()->GetTool<COMMON_TOOLS>()->ZoomFitBox( *bbox );

    return Empty();
}


HANDLER_RESULT<SelectionResponse> API_HANDLER_BOARD::handleRemoveFromSelection(
        const HANDLER_CONTEXT<RemoveFromSelection>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "RemoveFromSelection" ) )
        return tl::unexpected( *headless );

    if( !validateItemHeaderDocument( aCtx.Request.header() ) )
    {
        ApiResponseStatus e;
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    TOOL_MANAGER* mgr = toolManager();
    PCB_SELECTION_TOOL* selectionTool = mgr->GetTool<PCB_SELECTION_TOOL>();

    std::vector<EDA_ITEM*> toRemove;

    for( const types::KIID& id : aCtx.Request.items() )
    {
        if( std::optional<BOARD_ITEM*> item = getItemById( KIID( id.value() ) ) )
            toRemove.emplace_back( *item );
    }

    selectionTool->RemoveItemsFromSel( &toRemove );
    m_frame->Refresh();

    SelectionResponse response;

    for( EDA_ITEM* item : selectionTool->GetSelection() )
        SerializeApiItem( *item, *response.add_items(), aCtx.ActiveCapabilities );

    return response;
}


HANDLER_RESULT<BoardStackupResponse> API_HANDLER_BOARD::handleGetStackup(
        const HANDLER_CONTEXT<GetBoardStackup>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    BoardStackupResponse response;

    board::PackBoardStackup( *board(), *response.mutable_stackup() );

    return response;
}


HANDLER_RESULT<BoardEnabledLayersResponse> API_HANDLER_BOARD::handleGetBoardEnabledLayers(
        const HANDLER_CONTEXT<GetBoardEnabledLayers>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    BoardEnabledLayersResponse response;

    BOARD* board = this->board();
    int copperLayerCount = board->GetCopperLayerCount();

    response.set_copper_layer_count( copperLayerCount );

    LSET enabled = board->GetEnabledLayers();

    // The Rescue layer is an internal detail and should be hidden from the API
    enabled.reset( Rescue );

    // Just in case this is out of sync; the API should always return the expected copper layers
    enabled |= LSET::AllCuMask( copperLayerCount );

    board::PackLayerSet( *response.mutable_layers(), enabled );

    return response;
}


HANDLER_RESULT<GraphicsDefaultsResponse> API_HANDLER_BOARD::handleGetGraphicsDefaults(
        const HANDLER_CONTEXT<GetGraphicsDefaults>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    const BOARD_DESIGN_SETTINGS& bds = board()->GetDesignSettings();
    GraphicsDefaultsResponse response;

    // TODO: This should change to be an enum class
    constexpr std::array<kiapi::board::BoardLayerClass, LAYER_CLASS_COUNT> classOrder = {
        kiapi::board::BLC_SILKSCREEN,
        kiapi::board::BLC_COPPER,
        kiapi::board::BLC_EDGES,
        kiapi::board::BLC_COURTYARD,
        kiapi::board::BLC_FABRICATION,
        kiapi::board::BLC_OTHER
    };

    for( int i = 0; i < LAYER_CLASS_COUNT; ++i )
    {
        kiapi::board::BoardLayerGraphicsDefaults* l = response.mutable_defaults()->add_layers();

        l->set_layer( classOrder[i] );
        l->mutable_line_thickness()->set_value_nm( bds.m_LineThickness[i] );

        kiapi::common::types::TextAttributes* text = l->mutable_text();
        text->mutable_size()->set_x_nm( bds.m_TextSize[i].x );
        text->mutable_size()->set_y_nm( bds.m_TextSize[i].y );
        text->mutable_stroke_width()->set_value_nm( bds.m_TextThickness[i] );
        text->set_italic( bds.m_TextItalic[i] );
        text->set_keep_upright( bds.m_TextUpright[i] );
    }

    return response;
}


HANDLER_RESULT<GetBoundingBoxResponse> API_HANDLER_BOARD::handleGetBoundingBox(
        const HANDLER_CONTEXT<GetBoundingBox>& aCtx )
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

    GetBoundingBoxResponse response;
    bool includeText = aCtx.Request.mode() == BoundingBoxMode::BBM_ITEM_AND_CHILD_TEXT;

    for( const types::KIID& idMsg : aCtx.Request.items() )
    {
        KIID id( idMsg.value() );
        std::optional<BOARD_ITEM*> optItem = getItemById( id );

        if( !optItem )
            continue;

        BOARD_ITEM* item = *optItem;
        BOX2I bbox;

        if( item->Type() == PCB_FOOTPRINT_T )
            bbox = static_cast<FOOTPRINT*>( item )->GetBoundingBox( includeText );
        else
            bbox = item->GetBoundingBox();

        response.add_items()->set_value( idMsg.value() );
        PackBox2( *response.add_boxes(), bbox );
    }

    return response;
}


HANDLER_RESULT<BoardBoundingBoxResponse>
API_HANDLER_BOARD::handleGetBoardBoundingBox( const HANDLER_CONTEXT<GetBoardBoundingBox>& aCtx )
{
    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() ); !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    BoardBoundingBoxResponse response;
    BOX2I                    bbox;

    switch( aCtx.Request.mode() )
    {
    case BoardBoundingBoxMode::BBBM_ALL_ITEMS:            bbox = board()->ComputeBoundingBox( false, false ); break;
    case BoardBoundingBoxMode::BBBM_PHYSICAL_LAYERS_ONLY: bbox = board()->ComputeBoundingBox( false, true );  break;
    case BoardBoundingBoxMode::BBBM_BOARD_EDGES_ONLY:     bbox = board()->GetBoardEdgesBoundingBox();         break;
    default:
        return tl::unexpected( MakeResponseStatus( AS_BAD_REQUEST, "invalid bounding box mode requested" ) );
    }

    PackBox2( *response.mutable_box(), bbox );

    return response;
}


HANDLER_RESULT<PadShapeAsPolygonResponse> API_HANDLER_BOARD::handleGetPadShapeAsPolygon(
        const HANDLER_CONTEXT<GetPadShapeAsPolygon>& aCtx )
{
    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );
        !documentValidation )
    {
        return tl::unexpected( documentValidation.error() );
    }

    PadShapeAsPolygonResponse response;
    PCB_LAYER_ID layer = FromProtoEnum<PCB_LAYER_ID, board::types::BoardLayer>( aCtx.Request.layer() );

    if( !IsValidLayer( layer ) )
        return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST, "a valid layer is required" ) );

    for( const types::KIID& padRequest : aCtx.Request.pads() )
    {
        KIID id( padRequest.value() );
        std::optional<BOARD_ITEM*> optPad = getItemById( id );

        if( !optPad || ( *optPad )->Type() != PCB_PAD_T )
            continue;

        PAD* pad = static_cast<PAD*>( *optPad );

        // EffectiveLayerFor maps any layer to one the pad has: a pad not on the layer has no shape there
        if( !pad->IsOnLayer( layer ) )
            continue;

        response.add_pads()->set_value( padRequest.value() );

        SHAPE_POLY_SET poly;
        pad->TransformShapeToPolygon( poly, pad->Padstack().EffectiveLayerFor( layer ), 0,
                                      pad->GetMaxError(), ERROR_INSIDE );

        types::PolygonWithHoles* polyMsg = response.mutable_polygons()->Add();

        if( poly.OutlineCount() > 0 )
        {
            const SHAPE_POLY_SET::POLYGON& outline = poly.Polygon( 0 );
            PackPolyLine( *polyMsg->mutable_outline(), outline.front() );

            for( size_t hole = 1; hole < outline.size(); ++hole )
                PackPolyLine( *polyMsg->mutable_holes()->Add(), outline[hole] );
        }

        PackPolySet( *response.add_shapes(), poly );
    }

    return response;
}


HANDLER_RESULT<PadstackPresenceResponse> API_HANDLER_BOARD::handleCheckPadstackPresenceOnLayers(
        const HANDLER_CONTEXT<CheckPadstackPresenceOnLayers>& aCtx )
{
    using board::types::BoardLayer;

    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );
        !documentValidation )
    {
        return tl::unexpected( documentValidation.error() );
    }

    PadstackPresenceResponse response;

    LSET layers;

    for( const int layer : aCtx.Request.layers() )
    {
        PCB_LAYER_ID pcbLayer = FromProtoEnum<PCB_LAYER_ID, BoardLayer>( static_cast<BoardLayer>( layer ) );

        if( pcbLayer < 0 || pcbLayer >= PCB_LAYER_ID_COUNT )
            continue;

        layers.set( pcbLayer );
    }

    for( const types::KIID& padRequest : aCtx.Request.items() )
    {
        KIID id( padRequest.value() );
        std::optional<BOARD_ITEM*> optItem = getItemById( id );

        if( !optItem )
            continue;

        switch( ( *optItem )->Type() )
        {
        case PCB_PAD_T:
        {
            PAD* pad = static_cast<PAD*>( *optItem );

            for( PCB_LAYER_ID layer : layers )
            {
                PadstackPresenceEntry* entry = response.add_entries();
                entry->mutable_item()->set_value( pad->m_Uuid.AsStdString() );
                entry->set_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( layer ) );
                entry->set_presence( pad->FlashLayer( layer ) ? PSP_PRESENT : PSP_NOT_PRESENT );
            }

            break;
        }

        case PCB_VIA_T:
        {
            PCB_VIA* via = static_cast<PCB_VIA*>( *optItem );

            for( PCB_LAYER_ID layer : layers )
            {
                PadstackPresenceEntry* entry = response.add_entries();
                entry->mutable_item()->set_value( via->m_Uuid.AsStdString() );
                entry->set_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( layer ) );
                entry->set_presence( via->FlashLayer( layer ) ? PSP_PRESENT : PSP_NOT_PRESENT );
            }

            break;
        }

        default:
            break;
        }
    }

    return response;
}


HANDLER_RESULT<ExpandTextVariablesResponse> API_HANDLER_BOARD::handleExpandTextVariables(
    const HANDLER_CONTEXT<ExpandTextVariables>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    ExpandTextVariablesResponse reply;
    BOARD* board = this->board();

    std::function<bool( wxString* )> textResolver =
            [&]( wxString* token ) -> bool
            {
                // Handles m_board->GetTitleBlock() *and* m_board->GetProject()
                return board->ResolveTextVar( token, 0 );
            };

    for( const std::string& textMsg : aCtx.Request.text() )
    {
        wxString text = ExpandTextVars( wxString::FromUTF8( textMsg ), &textResolver, INTERNAL );

        if( aCtx.Request.expand_env_vars() )
            text = ExpandEnvVarSubstitutions( text, board->GetProject() );

        reply.add_text( text.ToUTF8() );
    }

    return reply;
}


HANDLER_RESULT<Empty> API_HANDLER_BOARD::handleInteractiveMoveItems(
        const HANDLER_CONTEXT<InteractiveMoveItems>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "InteractiveMoveItems" ) )
        return tl::unexpected( *headless );

    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    TOOL_MANAGER* mgr = toolManager();
    std::vector<EDA_ITEM*> toSelect;

    for( const kiapi::common::types::KIID& id : aCtx.Request.items() )
    {
        if( std::optional<BOARD_ITEM*> item = getItemById( KIID( id.value() ) ) )
            toSelect.emplace_back( static_cast<EDA_ITEM*>( *item ) );
    }

    if( toSelect.empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "None of the given items exist on the board" );
        return tl::unexpected( e );
    }

    PCB_SELECTION_TOOL* selectionTool = mgr->GetTool<PCB_SELECTION_TOOL>();
    selectionTool->GetSelection().SetReferencePoint( toSelect[0]->GetPosition() );

    mgr->RunAction( ACTIONS::selectionClear );
    mgr->RunAction<EDA_ITEMS*>( ACTIONS::selectItems, &toSelect );

    COMMIT* commit = getCurrentCommit( aCtx.ClientName );
    mgr->PostAPIAction( PCB_ACTIONS::move, commit );

    return Empty();
}


HANDLER_RESULT<FlipItemsResponse> API_HANDLER_BOARD::handleFlipItems( const HANDLER_CONTEXT<FlipItems>& aCtx )
{
    auto containerResult = validateItemHeaderDocument( aCtx.Request.header() );

    if( !containerResult && containerResult.error().status() == ApiStatusCode::AS_UNHANDLED )
    {
        // No message needed for AS_UNHANDLED; this is an internal flag for the API server
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }
    else if( !containerResult )
    {
        return tl::unexpected( containerResult.error() );
    }

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    FLIP_DIRECTION flipDirection = FromProtoEnum<FLIP_DIRECTION, BoardFlipDirection>( aCtx.Request.direction() );

    FlipItemsResponse response;
    response.mutable_header()->CopyFrom( aCtx.Request.header() );

    BOARD_COMMIT* commit = static_cast<BOARD_COMMIT*>( getCurrentCommit( aCtx.ClientName ) );

    std::vector<KIID> itemIds;

    for( const types::KIID& id : aCtx.Request.items() )
        itemIds.push_back( KIID( id.value() ) );

    for( const KIID id : itemIds )
    {
        ItemFlipResult* result = response.add_flipped_items();

        std::optional<BOARD_ITEM*> optItem = getItemById( id, commit );

        if( !optItem || isStagedRemoval( commit, *optItem ) )
        {
            result->mutable_status()->set_code( ItemStatusCode::ISC_NONEXISTENT );
            result->mutable_status()->set_error_message( fmt::format( "an item with UUID {} does not exist",
                                                                      id.AsStdString() ) );
            continue;
        }

        BOARD_ITEM* boardItem = *optItem;
        PCB_GROUP*  parentGroup = static_cast<PCB_GROUP*>( boardItem->GetParentGroup() );
        bool        skipGroupChild = false;

        while( parentGroup )
        {
            if( alg::contains( itemIds, parentGroup->m_Uuid ) )
            {
                skipGroupChild = true;
                break;
            }

            parentGroup = static_cast<PCB_GROUP*>( parentGroup->GetParentGroup() );
        }

        if( skipGroupChild )
        {
            result->mutable_status()->set_code( ItemStatusCode::ISC_INVALID_DATA );
            result->mutable_status()->set_error_message( "Cannot flip both an item and its parent group" );
            continue;
        }

        static const std::set<KICAD_T> flippableTypes = {
            PCB_FOOTPRINT_T,
            PCB_PAD_T,
            PCB_SHAPE_T,
            PCB_REFERENCE_IMAGE_T,
            PCB_FIELD_T,
            PCB_GENERATOR_T,
            PCB_TEXT_T,
            PCB_TEXTBOX_T,
            PCB_TABLE_T,
            PCB_DRILL_CHART_T,
            PCB_STACKUP_TABLE_T,
            PCB_DRILL_MAP_T,
            PCB_TRACE_T,
            PCB_VIA_T,
            PCB_ARC_T,
            PCB_ZONE_T,
            PCB_GROUP_T,
            PCB_BARCODE_T,
            PCB_GRID_ITEM_T,
            PCB_MARKER_T,
            PCB_POINT_T,
            PCB_TARGET_T,
            PCB_DIM_ALIGNED_T,
            PCB_DIM_LEADER_T,
            PCB_DIM_CENTER_T,
            PCB_DIM_RADIAL_T,
            PCB_DIM_ORTHOGONAL_T,
        };

        KICAD_T itemType = boardItem->Type();

        if( !flippableTypes.contains( itemType ) )
        {
            result->mutable_status()->set_code( ItemStatusCode::ISC_INVALID_TYPE );
            result->mutable_status()->set_error_message( fmt::format( "items of type {} cannot be flipped",
                                                                      magic_enum::enum_name( itemType ) ) );
            continue;
        }

        // The members of a new group may be old; the commit itself leaves out what it added
        if( boardItem->Type() == PCB_GROUP_T || !isStagedAdd( commit, boardItem ) )
            commit->Modify( boardItem, nullptr, RECURSE_MODE::RECURSE );

        boardItem->Flip( boardItem->GetPosition(), flipDirection );
        boardItem->Normalize();

        // Maybe this should be in FOOTPRINT::Normalize?
        if( boardItem->Type() == PCB_FOOTPRINT_T )
            static_cast<FOOTPRINT*>( boardItem )->InvalidateComponentClassCache();

        google::protobuf::Any itemBuf;
        SerializeApiItem( *boardItem, itemBuf, aCtx.ActiveCapabilities );
        *result->mutable_item() = std::move( itemBuf );

        result->mutable_status()->set_code( ItemStatusCode::ISC_OK );
    }

    response.set_status( ItemRequestStatus::IRS_OK );

    if( !m_activeClients.count( aCtx.ClientName ) )
        pushCurrentCommit( aCtx.ClientName, _( "Flipped items via API" ) );

    return response;
}


HANDLER_RESULT<SavedDocumentResponse> API_HANDLER_BOARD::handleSaveDocumentToString(
        const HANDLER_CONTEXT<SaveDocumentToString>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    SavedDocumentResponse response;
    response.mutable_document()->CopyFrom( aCtx.Request.document() );

    CLIPBOARD_IO io;
    io.SetWriter(
        [&]( const wxString& aData )
        {
            response.set_contents( aData.ToUTF8() );
        } );

    io.SaveBoard( wxEmptyString, *board(), nullptr );

    return response;
}


HANDLER_RESULT<SavedSelectionResponse> API_HANDLER_BOARD::handleSaveSelectionToString(
        const HANDLER_CONTEXT<SaveSelectionToString>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "SaveSelectionToString" ) )
        return tl::unexpected( *headless );

    RefreshGeneratedTables( *board() );

    SavedSelectionResponse response;

    TOOL_MANAGER* mgr = toolManager();
    PCB_SELECTION_TOOL* selectionTool = mgr->GetTool<PCB_SELECTION_TOOL>();
    PCB_SELECTION& selection = selectionTool->GetSelection();

    CLIPBOARD_IO io;
    io.SetWriter(
        [&]( const wxString& aData )
        {
            response.set_contents( aData.ToUTF8() );
        } );

    io.SetBoard( board() );
    io.SaveSelection( selection, thisDocumentType() == kiapi::common::types::DOCTYPE_FOOTPRINT );

    return response;
}


HANDLER_RESULT<CreateItemsResponse> API_HANDLER_BOARD::handleParseAndCreateItemsFromString(
        const HANDLER_CONTEXT<ParseAndCreateItemsFromString>& aCtx )
{
    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.document() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    CreateItemsResponse response;
    return response;
}


HANDLER_RESULT<BoardLayers> API_HANDLER_BOARD::handleGetVisibleLayers( const HANDLER_CONTEXT<GetVisibleLayers>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "GetVisibleLayers" ) )
        return tl::unexpected( *headless );

    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    BoardLayers response;

    for( PCB_LAYER_ID layer : LSET( board()->GetEnabledLayers() & board()->GetVisibleLayers() ) )
        response.add_layers( ToProtoEnum<PCB_LAYER_ID, board::types::BoardLayer>( layer ) );

    return response;
}


HANDLER_RESULT<Empty> API_HANDLER_BOARD::handleSetVisibleLayers( const HANDLER_CONTEXT<SetVisibleLayers>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "SetVisibleLayers" ) )
        return tl::unexpected( *headless );

    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    LSET visible;
    LSET enabled = board()->GetEnabledLayers();

    for( int layerIdx : aCtx.Request.layers() )
    {
        PCB_LAYER_ID layer =
                FromProtoEnum<PCB_LAYER_ID>( static_cast<board::types::BoardLayer>( layerIdx ) );

        if( enabled.Contains( layer ) )
            visible.set( layer );
    }

    board()->SetVisibleLayers( visible );

    PCB_BASE_EDIT_FRAME* editFrame = static_cast<PCB_BASE_EDIT_FRAME*>( m_frame );
    editFrame->GetAppearancePanel()->OnBoardChanged();
    editFrame->GetCanvas()->SyncLayersVisibility( board() );
    editFrame->Refresh();
    return Empty();
}


std::string API_HANDLER_BOARD::describeView( EditorViewResponse& aView )
{
    const PCB_LAYER_ID layer = static_cast<PCB_BASE_EDIT_FRAME*>( m_frame )->GetActiveLayer();

    aView.set_active_layer( board()->GetLayerName( layer ).utf8_string() );
    return fmt::format( "Active layer: {}\n", aView.active_layer() );
}


HANDLER_RESULT<BoardLayerResponse> API_HANDLER_BOARD::handleGetActiveLayer(
        const HANDLER_CONTEXT<GetActiveLayer>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "GetActiveLayer" ) )
        return tl::unexpected( *headless );

    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    PCB_BASE_EDIT_FRAME* editFrame = static_cast<PCB_BASE_EDIT_FRAME*>( m_frame );

    BoardLayerResponse response;
    response.set_layer(
            ToProtoEnum<PCB_LAYER_ID, board::types::BoardLayer>( editFrame->GetActiveLayer() ) );

    return response;
}


HANDLER_RESULT<Empty> API_HANDLER_BOARD::handleSetActiveLayer(
        const HANDLER_CONTEXT<SetActiveLayer>& aCtx )
{
    if( std::optional<ApiResponseStatus> headless = checkForHeadless( "SetActiveLayer" ) )
        return tl::unexpected( *headless );

    HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() );

    if( !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    PCB_LAYER_ID layer = FromProtoEnum<PCB_LAYER_ID>( aCtx.Request.layer() );

    if( !board()->GetEnabledLayers().Contains( layer ) )
    {
        ApiResponseStatus err;
        err.set_status( ApiStatusCode::AS_BAD_REQUEST );
        err.set_error_message( fmt::format( "Layer {} is not a valid layer for the given board",
                                            magic_enum::enum_name( layer ) ) );
        return tl::unexpected( err );
    }

    PCB_BASE_EDIT_FRAME* editFrame = static_cast<PCB_BASE_EDIT_FRAME*>( m_frame );
    editFrame->SetActiveLayer( layer );
    return Empty();
}
