/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2016 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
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

#include <macros.h>
#include <pgm_base.h>
#include <settings/settings_manager.h>
#include <board.h>
#include <board_tables/generated_table_refresh.h>
#include <component_classes/component_class_manager.h>
#include <embedded_files_undo_item.h>
#include <footprint.h>
#include <lset.h>
#include <pad.h>
#include <pcb_generator.h>
#include <pcb_group.h>
#include <pcb_track.h>
#include <pcb_shape.h>
#include <tool/tool_manager.h>
#include <tools/pcb_selection_tool.h>
#include <tools/zone_filler_tool.h>
#include <view/view.h>
#include <board_commit.h>
#include <tools/pcb_tool_base.h>
#include <tools/pcb_actions.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/connectivity_algo.h>
#include <teardrop/teardrop.h>
#include <pcb_board_outline.h>
#include <pcb_drill_map.h>
#include <pcb_base_edit_frame.h>

#include <functional>
#include <unordered_set>
#include <project/project_file.h>
using namespace std::placeholders;


// A no-geometry board item (net metadata or a geometric constraint) is never pushed into the
// VIEW or the connectivity graph.  VIEW::Add early-returns on an empty layer set but still
// stamps the item's view private data, which a later VIEW::Remove would mis-index.
static bool isNoGeometryItem( const BOARD_ITEM* aItem )
{
    return aItem->Type() == PCB_NETINFO_T || aItem->Type() == PCB_CONSTRAINT_T
           || aItem->Type() == PCB_3D_BODY_T;
}


// Tools edit footprint polygons in place, but footprint transforms rebuild them from the library copy
static void syncLibPolys( BOARD_ITEM* aItem )
{
    if( aItem->Type() == PCB_SHAPE_T )
    {
        static_cast<PCB_SHAPE*>( aItem )->SyncLibPolyFromBoard();
    }
    else if( aItem->Type() == PCB_FOOTPRINT_T )
    {
        for( BOARD_ITEM* drawing : static_cast<FOOTPRINT*>( aItem )->GraphicalItems() )
        {
            if( drawing->Type() == PCB_SHAPE_T )
                static_cast<PCB_SHAPE*>( drawing )->SyncLibPolyFromBoard();
        }
    }
}


BOARD_COMMIT::BOARD_COMMIT( TOOL_BASE* aTool ) :
        COMMIT(),
        m_toolMgr( aTool->GetManager() ),
        m_isBoardEditor( false ),
        m_isFootprintEditor( false )
{
    if( PCB_TOOL_BASE* pcb_tool = dynamic_cast<PCB_TOOL_BASE*>( aTool ) )
    {
        m_isBoardEditor = pcb_tool->IsBoardEditor();
        m_isFootprintEditor = pcb_tool->IsFootprintEditor();
    }
}


BOARD_COMMIT::BOARD_COMMIT( EDA_DRAW_FRAME* aFrame ) :
        COMMIT(),
        m_toolMgr( aFrame->GetToolManager() ),
        m_isBoardEditor( aFrame->IsType( FRAME_PCB_EDITOR ) ),
        m_isFootprintEditor( aFrame->IsType( FRAME_FOOTPRINT_EDITOR ) )
{
}


BOARD_COMMIT::BOARD_COMMIT( TOOL_MANAGER* aMgr ) :
        COMMIT(),
        m_toolMgr( aMgr ),
        m_isBoardEditor( false ),
        m_isFootprintEditor( false )
{
    EDA_DRAW_FRAME* frame = dynamic_cast<EDA_DRAW_FRAME*>( aMgr->GetToolHolder() );

    if( frame && frame->IsType( FRAME_PCB_EDITOR ) )
        m_isBoardEditor = true;
    else if( frame && frame->IsType( FRAME_FOOTPRINT_EDITOR ) )
        m_isFootprintEditor = true;
}


BOARD_COMMIT::BOARD_COMMIT( TOOL_MANAGER* aMgr, bool aIsBoardEditor, bool aIsFootprintEditor ) :
        COMMIT(),
        m_toolMgr( aMgr ),
        m_isBoardEditor( aIsBoardEditor ),
        m_isFootprintEditor( aIsFootprintEditor )
{
}


BOARD_COMMIT::~BOARD_COMMIT()
{
}


BOARD* BOARD_COMMIT::GetBoard() const
{
    return static_cast<BOARD*>( m_toolMgr->GetModel() );
}


COMMIT& BOARD_COMMIT::Stage( EDA_ITEM* aItem, CHANGE_TYPE aChangeType, BASE_SCREEN* aScreen, RECURSE_MODE aRecurse )
{
    // A modified item is edited in place before the push tells the board, and a save can read it in between
    if( BOARD* board = GetBoard(); board && ( aChangeType & CHT_TYPE ) == CHT_MODIFY && aItem->IsBOARD_ITEM() )
        board->bumpDrillModelFor( { static_cast<BOARD_ITEM*>( aItem ) } );

    if( aRecurse == RECURSE_MODE::RECURSE )
    {
        if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( aItem ) )
        {
            for( EDA_ITEM* member : group->GetItems() )
                Stage( member, aChangeType, aScreen, aRecurse );
        }
    }

    if( m_isBoardEditor && ( aChangeType & CHT_TYPE ) == CHT_REMOVE
            && aItem->IsBOARD_ITEM()
            && static_cast<BOARD_ITEM*>( aItem )->GetParentFootprint() )
    {
        if( m_deletedItems.find( { aItem, aScreen } ) == m_deletedItems.end() )
            makeEntry( aItem, aChangeType, makeImage( aItem ), aScreen );

        return *this;
    }

    return COMMIT::Stage( aItem, aChangeType );
}


COMMIT& BOARD_COMMIT::Stage( std::vector<EDA_ITEM*>& container, CHANGE_TYPE aChangeType, BASE_SCREEN* aScreen )
{
    return COMMIT::Stage( container, aChangeType, aScreen );
}


COMMIT& BOARD_COMMIT::Stage( const PICKED_ITEMS_LIST& aItems, UNDO_REDO aModFlag, BASE_SCREEN* aScreen )
{
    return COMMIT::Stage( aItems, aModFlag, aScreen );
}


bool BOARD_COMMIT::RemoveOrDiscard( BOARD_ITEM* aItem )
{
    COMMIT_LINE* entry = findEntry( aItem );

    // An add already applied to the board has to be undone through it, so only pending adds are freed
    if( !entry || entry->m_type != CHT_ADD )
    {
        Remove( aItem );
        return false;
    }

    if( EDA_GROUP* parentGroup = aItem->GetParentGroup() )
        parentGroup->RemoveItem( aItem );

    if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( aItem ) )
        group->RemoveAll();

    Unstage( aItem, nullptr );
    return true;
}


void BOARD_COMMIT::swapWithImage( BOARD_ITEM* aItem, BOARD_ITEM* aImage,
                                  std::unordered_map<const EDA_ITEM*, EDA_ITEM*>& aReplaced )
{
    KIGFX::VIEW*                       view = m_toolMgr->GetView();   // null in headless sessions
    std::shared_ptr<CONNECTIVITY_DATA> connectivity = GetBoard()->GetConnectivity();

    if( view && !isNoGeometryItem( aItem ) )
        view->Remove( aItem );

    connectivity->Remove( aItem );
    aItem->SwapItemData( aImage );

    // Some items swap their flags too, and the live item is not owned by undo
    aItem->ClearFlags( UR_TRANSIENT );

    if( view && !isNoGeometryItem( aItem ) )
        view->Add( aItem );

    connectivity->Add( aItem );

    if( aItem->Type() == PCB_FOOTPRINT_T )
        NoteReplacedChildren( aItem, aImage, m_removedChildren, aReplaced );
}


void BOARD_COMMIT::NoteReplacedChildren( const BOARD_ITEM* aFootprint, const BOARD_ITEM* aImage,
                                         const std::vector<std::unique_ptr<BOARD_ITEM>>& aRemoved,
                                         std::unordered_map<const EDA_ITEM*, EDA_ITEM*>& aReplaced )
{
    std::unordered_map<KIID, BOARD_ITEM*> children;

    aFootprint->RunOnChildren(
            [&]( BOARD_ITEM* aChild )
            {
                children[aChild->m_Uuid] = aChild;
            },
            RECURSE_MODE::NO_RECURSE );

    auto noteReplaced =
            [&]( BOARD_ITEM* aChild )
            {
                if( auto it = children.find( aChild->m_Uuid ); it != children.end() )
                    aReplaced[aChild] = it->second;
            };

    aImage->RunOnChildren( noteReplaced, RECURSE_MODE::NO_RECURSE );

    for( const std::unique_ptr<BOARD_ITEM>& child : aRemoved )
        noteReplaced( child.get() );
}


void BOARD_COMMIT::RestoreItem( BOARD_ITEM* aItem )
{
    COMMIT_LINE* entry = findEntry( aItem );

    if( !entry || ( entry->m_type & CHT_TYPE ) != CHT_MODIFY )
        return;

    BOARD_ITEM* image = static_cast<BOARD_ITEM*>( entry->m_copy );

    // The children of now are freed with the image; those the commit removed are among the restored ones again
    std::erase_if( m_entries,
                   [&]( const COMMIT_LINE& line )
                   {
                       if( line.m_item == aItem || !line.m_item->IsBOARD_ITEM()
                           || static_cast<BOARD_ITEM*>( line.m_item )->GetParentFootprint() != aItem )
                       {
                           return false;
                       }

                       m_deletedItems.erase( { line.m_item, line.m_screen } );
                       delete line.m_copy;
                       return true;
                   } );

    // A member that has gone to another group stays there
    std::vector<std::pair<EDA_ITEM*, EDA_GROUP*>> elsewhere;

    if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( image ) )
    {
        for( EDA_ITEM* member : group->GetItems() )
        {
            if( member->GetParentGroup() && member->GetParentGroup() != static_cast<PCB_GROUP*>( aItem ) )
                elsewhere.emplace_back( member, member->GetParentGroup() );
        }
    }

    std::unordered_map<const EDA_ITEM*, EDA_ITEM*> replaced;

    swapWithImage( aItem, image, replaced );

    if( PCB_BASE_EDIT_FRAME* frame = dynamic_cast<PCB_BASE_EDIT_FRAME*>( m_toolMgr->GetToolHolder() ) )
        frame->ReplaceInUndoRedoLists( replaced );

    if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( image ) )
        group->RemoveAll();

    for( const auto& [member, group] : elsewhere )
        member->SetParentGroup( group );

    Unmodify( aItem, nullptr );

    if( PCB_SELECTION_TOOL* selTool = m_toolMgr->GetTool<PCB_SELECTION_TOOL>() )
        selTool->RebuildSelection();
}


void BOARD_COMMIT::RemoveFromFootprint( BOARD_ITEM* aItem )
{
    FOOTPRINT*   footprint = aItem->GetParentFootprint();
    KIGFX::VIEW* view = m_toolMgr->GetView();   // null in headless sessions

    wxCHECK( footprint, /* void */ );

    // The commit itself leaves out what it added
    Modify( footprint );

    if( aItem->Type() == PCB_FIELD_T )
    {
        static_cast<PCB_FIELD*>( aItem )->SetVisible( false );
        return;
    }

    if( aItem->IsSelected() )
    {
        if( PCB_SELECTION_TOOL* selTool = m_toolMgr->GetTool<PCB_SELECTION_TOOL>() )
        {
            selTool->RemoveItemFromSel( aItem, true /* quiet mode */ );
            m_toolMgr->ProcessEvent( EVENTS::UnselectedEvent );
        }
    }

    if( EDA_GROUP* parentGroup = aItem->GetParentGroup() )
        parentGroup->RemoveItem( aItem );

    if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( aItem ) )
        group->RemoveAll();

    if( view && view->HasItem( aItem ) )
        view->Remove( aItem );

    GetBoard()->GetConnectivity()->Remove( aItem );
    footprint->Remove( aItem );
    m_removedChildren.emplace_back( aItem );
}


void BOARD_COMMIT::propagateDamage( BOARD_ITEM* aChangedItem, std::vector<ZONE*>* aStaleZones,
                                    std::vector<BOX2I>& aStaleRuleAreas )
{
    wxCHECK( aChangedItem, /* void */ );

    if( aStaleZones && aChangedItem->Type() == PCB_ZONE_T )
        aStaleZones->push_back( static_cast<ZONE*>( aChangedItem ) );

    aChangedItem->RunOnChildren( std::bind( &BOARD_COMMIT::propagateDamage, this, _1, aStaleZones, aStaleRuleAreas ),
                                 RECURSE_MODE::NO_RECURSE );

    BOARD* board = static_cast<BOARD*>( m_toolMgr->GetModel() );
    BOX2I  damageBBox = aChangedItem->GetBoundingBox();
    LSET   damageLayers = aChangedItem->GetLayerSet();

    if( m_isBoardEditor && aChangedItem->Type() == PCB_ZONE_T )
    {
        // A named zone can have custom DRC rules targetting it.
        if( !static_cast<ZONE*>( aChangedItem )->GetZoneName().IsEmpty() )
            aStaleRuleAreas.push_back( damageBBox );
    }

    if( aStaleZones )
    {
        if( damageLayers.test( Edge_Cuts ) || damageLayers.test( Margin ) )
            damageLayers = LSET::PhysicalLayersMask();
        else
            damageLayers &= LSET::AllCuMask();

        if( damageLayers.any() )
        {
            for( ZONE* zone : board->Zones() )
            {
                if( zone->GetIsRuleArea() )
                    continue;

                if( ( zone->GetLayerSet() & damageLayers ).any() && zone->GetBoundingBox().Intersects( damageBBox ) )
                    aStaleZones->push_back( zone );
            }
        }
    }
}


void BOARD_COMMIT::updateBoardEmbeddedFiles( PICKED_ITEMS_LIST& aUndoList, int aCommitFlags )
{
    if( m_isFootprintEditor )
        return;

    std::map<KIID, const FOOTPRINT*>                                   removed;
    std::map<wxString, std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>> changedFiles;

    for( const COMMIT_LINE& entry : m_entries )
    {
        if( !entry.m_item || entry.m_item->Type() != PCB_FOOTPRINT_T )
            continue;

        const FOOTPRINT* footprint = static_cast<const FOOTPRINT*>( entry.m_item );
        const FOOTPRINT* before = nullptr;

        switch( entry.m_type & CHT_TYPE )
        {
        case CHT_REMOVE: removed[footprint->m_Uuid] = footprint; break;
        case CHT_MODIFY: before = static_cast<const FOOTPRINT*>( entry.m_copy ); break;

        // ExchangeFootprint() removes the old footprint, then adds the new one with the same uuid
        case CHT_ADD: before = removed[footprint->m_Uuid]; break;
        }

        if( !before )
            continue;

        for( const auto& [name, file] : footprint->EmbeddedFileMap() )
        {
            const EMBEDDED_FILES::EMBEDDED_FILE* oldFile = before->GetEmbeddedFile( name );

            // The board embeds its own fonts
            if( file->type == EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::FONT )
                continue;

            if( !oldFile || oldFile->data_hash != file->data_hash )
                changedFiles[name] = file;
        }
    }

    if( changedFiles.empty() )
        return;

    auto undoItem = std::make_unique<EMBEDDED_FILES_SWAP_ITEM>( std::move( changedFiles ) );
    undoItem->Toggle( GetBoard() );

    if( !( aCommitFlags & SKIP_UNDO ) )
    {
        ITEM_PICKER itemWrapper( nullptr, undoItem.release(), UNDO_REDO::EMBEDDED_FILES );
        itemWrapper.SetFlags( UR_TRANSIENT );
        aUndoList.PushItem( itemWrapper );
    }
}


void BOARD_COMMIT::Push( const wxString& aMessage, int aCommitFlags )
{
    KIGFX::PCB_VIEW*    view = static_cast<KIGFX::PCB_VIEW*>( m_toolMgr->GetView() );
    BOARD*              board = static_cast<BOARD*>( m_toolMgr->GetModel() );
    PCB_BASE_FRAME*     frame = dynamic_cast<PCB_BASE_FRAME*>( m_toolMgr->GetToolHolder() );
    PCB_SELECTION_TOOL* selTool = m_toolMgr->GetTool<PCB_SELECTION_TOOL>();
    PCB_GROUP*          enteredGroup = selTool && !( aCommitFlags & SKIP_ENTERED_GROUP ) ? selTool->GetEnteredGroup()
                                                                                         : nullptr;
    // Notification info
    PICKED_ITEMS_LIST   undoList;
    bool                itemsDeselected = false;
    bool                selectedModified = false;

    std::unordered_set<EDA_ITEM*> removedItems;

    // Dirty flags and lists
    bool                     solderMaskDirty = false;
    bool                     autofillZones = false;
    bool                     updateBoardBoundingBox = false;
    std::vector<BOARD_ITEM*> staleTeardropPadsAndVias;
    std::set<PCB_TRACK*>     staleTeardropTracks;
    std::vector<BOARD_ITEM*> dirtyCopper;
    std::set<BOARD_ITEM*>    dirtyCopperSeen;
    std::vector<ZONE*>       staleZonesStorage;
    std::vector<ZONE*>*      staleZones = nullptr;
    std::vector<BOX2I>       staleRuleAreas;

    m_pushStagedSideEffects = false;

    if( Empty() )
        return;

    // Dialogs and the properties panel edit past the tools' checks, so a locked part is put back here. A tool
    // still holds what it added, so a commit adding anything goes through and the save refuses it instead.
    // Markers and the like are no edit.
    if( frame && frame->IsContentReadOnly() && !( aCommitFlags & SKIP_SET_DIRTY )
        && std::none_of( m_entries.begin(), m_entries.end(),
                         []( const COMMIT_LINE& aEntry )
                         {
                             return ( aEntry.m_type & CHT_TYPE ) == CHT_ADD;
                         } ) )
    {
        Revert();
        wxBell();
        frame->ShowReadOnlyRefusal();
        return;
    }

    const size_t callerEntryCount = m_entries.size();
    bool         containsDrillMap = false;
    bool         containsGeneratedTable = false;

    for( const COMMIT_LINE& entry : m_entries )
    {
        if( !entry.m_item || !entry.m_item->IsBOARD_ITEM() )
            continue;

        BOARD_ITEM* item = static_cast<BOARD_ITEM*>( entry.m_item );

        containsDrillMap |= item->Type() == PCB_DRILL_MAP_T;
        containsGeneratedTable |= IsGeneratedTableType( item->Type() );
    }

    undoList.SetDescription( aMessage );

    // Copies handed in through Modified() were not made by makeImage(), but the undo stack owns them all
    for( const COMMIT_LINE& entry : m_entries )
    {
        if( entry.m_copy )
            entry.m_copy->SetFlags( UR_TRANSIENT );
    }

    TEARDROP_MANAGER                   teardropMgr( board, m_toolMgr );
    std::shared_ptr<CONNECTIVITY_DATA> connectivity = board->GetConnectivity();

    // Note: frame == nullptr happens in QA tests

    if( !frame )
        aCommitFlags |= SKIP_UNDO;

    std::vector<BOARD_ITEM*> bulkAddedItems;
    std::vector<BOARD_ITEM*> bulkRemovedItems;
    std::vector<BOARD_ITEM*> itemsChanged;

    // Without a frame (headless API, QA) nothing refills: the zones hit are only marked as needing it
    if( m_isBoardEditor && !( aCommitFlags & ZONE_FILL_OP )
                        && ( !frame || frame->GetPcbNewSettings()->m_AutoRefillZones
                             || ( aCommitFlags & CALLER_FILLS_ZONES ) ) )
    {
        autofillZones = frame != nullptr;
        staleZones = &staleZonesStorage;

        for( ZONE* zone : board->Zones() )
            zone->CacheBoundingBox();
    }

    bool updateTeardrops = false;

    if( m_isBoardEditor && !( aCommitFlags & SKIP_TEARDROPS ) )
    {
        std::vector<BOARD_ITEM*> pendingItems;

        for( const COMMIT_LINE& entry : m_entries )
        {
            if( entry.m_item && entry.m_item->IsBOARD_ITEM() )
                pendingItems.push_back( static_cast<BOARD_ITEM*>( entry.m_item ) );
        }

        updateTeardrops = teardropMgr.InUse( pendingItems );
    }

    for( COMMIT_LINE& entry : m_entries )
    {
        if( !entry.m_item || !entry.m_item->IsBOARD_ITEM() )
            continue;

        BOARD_ITEM* boardItem = static_cast<BOARD_ITEM*>( entry.m_item );

        if( m_isBoardEditor )
        {
            BOARD_ITEM* preEditItem = nullptr;

            if( entry.m_copy && entry.m_copy->IsBOARD_ITEM() )
                preEditItem = static_cast<BOARD_ITEM*>( entry.m_copy );

            if( boardItem->Type() == PCB_VIA_T || boardItem->Type() == PCB_FOOTPRINT_T
                    || boardItem->IsOnLayer( F_Mask )
                    || boardItem->IsOnLayer( B_Mask )
                    || ( preEditItem && preEditItem->IsOnLayer( F_Mask ) )
                    || ( preEditItem && preEditItem->IsOnLayer( B_Mask ) ) )
            {
                solderMaskDirty = true;
            }

            if( boardItem->IsOnLayer( Edge_Cuts )
                    || ( preEditItem && preEditItem->IsOnLayer( Edge_Cuts ) ) )
            {
                updateBoardBoundingBox = true;
            }

            if( updateTeardrops )
            {
                // Teardrops are fitted to the copper around them, so any changed copper item
                // can invalidate one, not only what a teardrop connects to.
                auto collectCopper =
                        [&]( BOARD_ITEM* aItem )
                        {
                            // Pours are the filler's business.  Containers have no copper of
                            // their own and their boxes sweep far more than they occupy.
                            if( aItem->Type() == PCB_ZONE_T
                                || aItem->Type() == PCB_FOOTPRINT_T
                                || aItem->Type() == PCB_GROUP_T
                                || aItem->Type() == PCB_GENERATOR_T )
                            {
                                return;
                            }

                            // These sit on copper layers but carry no copper, and a DRC marker
                            // would otherwise retire and rebuild the teardrops it lands near
                            if( aItem->Type() == PCB_MARKER_T
                                || aItem->Type() == PCB_REFERENCE_IMAGE_T
                                || aItem->Type() == PCB_POINT_T )
                            {
                                return;
                            }

                            // A group and its members can both be in the commit.
                            if( ( aItem->GetLayerSet() & LSET::AllCuMask() ).any()
                                && dirtyCopperSeen.insert( aItem ).second )
                            {
                                dirtyCopper.push_back( aItem );
                            }
                        };

                collectCopper( boardItem );
                boardItem->RunOnChildren( collectCopper, RECURSE_MODE::RECURSE );

                // boardItem already carries the edit, so it cannot show where the item was.
                // The pre-edit clone is still ours here and answers a bounding box.
                if( entry.m_copy && entry.m_copy->IsBOARD_ITEM() )
                {
                    BOARD_ITEM* copy = static_cast<BOARD_ITEM*>( entry.m_copy );

                    collectCopper( copy );
                    copy->RunOnChildren( collectCopper, RECURSE_MODE::RECURSE );
                }

                if( boardItem->Type() == PCB_FOOTPRINT_T )
                {
                    for( PAD* pad : static_cast<FOOTPRINT*>( boardItem )->Pads() )
                        staleTeardropPadsAndVias.push_back( pad );
                }
                else if( boardItem->Type() == PCB_PAD_T || boardItem->Type() == PCB_VIA_T )
                {
                    staleTeardropPadsAndVias.push_back( boardItem );
                }
                else if( boardItem->Type() == PCB_TRACE_T || boardItem->Type() == PCB_ARC_T )
                {
                    PCB_TRACK* track = static_cast<PCB_TRACK*>( boardItem );

                    staleTeardropTracks.insert( track );

                    std::vector<PAD*>     connectedPads;
                    std::vector<PCB_VIA*> connectedVias;

                    connectivity->GetConnectedPadsAndVias( track, &connectedPads, &connectedVias );

                    for( PAD* pad : connectedPads )
                        staleTeardropPadsAndVias.push_back( pad );

                    for( PCB_VIA* via : connectedVias )
                        staleTeardropPadsAndVias.push_back( via );
                }
            }
        }

        if( boardItem->IsSelected() || ( m_isFootprintEditor && boardItem == board->GetFirstFootprint() ) )
            selectedModified = true;
    }

    // Old teardrops must be removed before connectivity is rebuilt
    if( !staleTeardropPadsAndVias.empty() || !staleTeardropTracks.empty() || !dirtyCopper.empty() )
        teardropMgr.RemoveTeardrops( *this, &staleTeardropPadsAndVias, &staleTeardropTracks, &dirtyCopper );

    auto updateComponentClasses =
            [this]( BOARD_ITEM* boardItem )
            {
                if( boardItem->Type() != PCB_FOOTPRINT_T )
                    return;

                FOOTPRINT* footprint = static_cast<FOOTPRINT*>( boardItem );
                GetBoard()->GetComponentClassManager().RebuildRequiredCaches( footprint );
            };

    // Stage emptied generators while they still have the members that undo has to restore
    if( m_isBoardEditor )
    {
        for( PCB_GENERATOR* generator : board->Generators() )
        {
            if( generator->RequiresMembers() && !generator->HasFlag( IN_EDIT )
                && std::ranges::all_of( generator->GetItems(),
                                        [&]( EDA_ITEM* aMember )
                                        {
                                            return IsRemoved( aMember );
                                        } ) )
            {
                // An image taken before the members left still has them
                if( COMMIT_LINE* entry = findEntry( generator ); entry && entry->m_type == CHT_MODIFY )
                    entry->m_type = CHT_REMOVE;
                else
                    Remove( generator );
            }
        }
    }

    // We don't know that anything will be added to the entered group, but it does no harm to
    // add it to the commit anyway (well, as long as we're not trying to remove it).
    if( enteredGroup && GetStatus( enteredGroup ) == 0 )
        Modify( enteredGroup );

    // Before the loop, which hands the copies over to the undo list
    updateBoardEmbeddedFiles( undoList, aCommitFlags );

    for( COMMIT_LINE& entry : m_entries )
    {
        if( !entry.m_item || !entry.m_item->IsBOARD_ITEM() )
            continue;

        BOARD_ITEM* boardItem = static_cast<BOARD_ITEM*>( entry.m_item );
        int         changeType = entry.m_type & CHT_TYPE;
        int         changeFlags = entry.m_type & CHT_FLAGS;

        switch( changeType )
        {
        case CHT_ADD:
            if( enteredGroup && boardItem->IsGroupableType() && !boardItem->GetParentGroup() )
                enteredGroup->AddItem( boardItem );

            if( !( aCommitFlags & SKIP_UNDO ) )
                undoList.PushItem( ITEM_PICKER( nullptr, boardItem, UNDO_REDO::NEWITEM ) );

            if( !( changeFlags & CHT_DONE ) )
            {
                // Markers are always stored at the board level, even in the footprint editor
                if( m_isFootprintEditor && boardItem->Type() != PCB_MARKER_T )
                {
                    if( FOOTPRINT* parentFP = board->GetFirstFootprint() )
                        parentFP->Add( boardItem );
                }
                else if( FOOTPRINT* parentFP = boardItem->GetParentFootprint() )
                {
                    parentFP->Add( boardItem );
                }
                else
                {
                    board->Add( boardItem, ADD_MODE::BULK_INSERT ); // handles connectivity
                    bulkAddedItems.push_back( boardItem );
                }
            }

            if( boardItem->Type() != PCB_MARKER_T )
                propagateDamage( boardItem, staleZones, staleRuleAreas );

            if( view && !isNoGeometryItem( boardItem ) )
                view->Add( boardItem );

            updateComponentClasses( boardItem );

            break;

        case CHT_REMOVE:
        {
            EDA_GROUP*  parentGroup = boardItem->GetParentGroup();
            BOARD_ITEM* preEditImage = entry.m_copyIsPreEdit ? static_cast<BOARD_ITEM*>( entry.m_copy ) : nullptr;

            if( !( aCommitFlags & SKIP_UNDO ) )
            {
                UNDO_REDO   status = boardItem->Type() == PCB_FIELD_T ? UNDO_REDO::CHANGED : UNDO_REDO::DELETED;
                ITEM_PICKER itemWrapper( nullptr, boardItem, status );
                itemWrapper.SetLink( entry.m_copy );
                entry.m_copy = nullptr;   // We've transferred ownership to the undo list
                undoList.PushItem( itemWrapper );
            }

            if( boardItem->IsSelected() )
            {
                if( selTool )
                    selTool->RemoveItemFromSel( boardItem, true /* quiet mode */ );

                // In an undo we're going to re-create from the item, not the image.  That seems wrong, but
                // it would be a big risky change to make it use the image, so let's just reset the selection
                // flag for now (so that on undo it comes back selected).
                boardItem->SetFlags( SELECTED );

                itemsDeselected = true;
            }

            removedItems.insert( boardItem );

            if( parentGroup && !( parentGroup->AsEdaItem()->GetFlags() & STRUCT_DELETED ) )
                parentGroup->RemoveItem( boardItem );

            if( boardItem->Type() != PCB_MARKER_T )
                propagateDamage( boardItem, staleZones, staleRuleAreas );

            switch( boardItem->Type() )
            {
            case PCB_FIELD_T:
                static_cast<PCB_FIELD*>( boardItem )->SetVisible( false );

                if( view )
                    view->Update( boardItem );

                break;

            case PCB_TEXT_T:
            case PCB_PAD_T:
            case PCB_SHAPE_T:
            case PCB_REFERENCE_IMAGE_T:
            case PCB_GENERATOR_T:
            case PCB_TEXTBOX_T:
            case PCB_BARCODE_T:
            case PCB_TABLE_T:
            case PCB_DRILL_CHART_T:
            case PCB_DRILL_MAP_T:
            case PCB_STACKUP_TABLE_T:
            case PCB_TRACE_T:
            case PCB_ARC_T:
            case PCB_VIA_T:
            case PCB_DIM_ALIGNED_T:
            case PCB_DIM_CENTER_T:
            case PCB_DIM_RADIAL_T:
            case PCB_DIM_ORTHOGONAL_T:
            case PCB_DIM_LEADER_T:
            case PCB_TARGET_T:
            case PCB_POINT_T:
            case PCB_ZONE_T:
            case PCB_GRID_ITEM_T:
            case PCB_FOOTPRINT_T:
            case PCB_GROUP_T:
                if( view )
                    view->Remove( boardItem );

                if( !( changeFlags & CHT_DONE ) )
                {
                    if( m_isFootprintEditor && boardItem->Type() != PCB_MARKER_T )
                    {
                        if( FOOTPRINT* parentFP = board->GetFirstFootprint() )
                        {
                            parentFP->Remove( boardItem );
                            connectivity->Remove( boardItem );
                            itemsChanged.push_back( parentFP );
                        }
                    }
                    else if( FOOTPRINT* parentFP = boardItem->GetParentFootprint() )
                    {
                        parentFP->Remove( boardItem );
                        connectivity->Remove( boardItem );
                        itemsChanged.push_back( parentFP );
                    }
                    else
                    {
                        board->Remove( boardItem, REMOVE_MODE::BULK );
                        bulkRemovedItems.push_back( boardItem );
                    }
                }

                break;

            case PCB_MARKER_T:
                if( view )
                    view->Remove( boardItem );

                if( !( changeFlags & CHT_DONE ) )
                {
                    // Markers are always stored at the board level, even in the footprint editor
                    board->Remove( boardItem, REMOVE_MODE::BULK );
                    bulkRemovedItems.push_back( boardItem );
                }

                break;

            // No-geometry items: never in the view, so skip view->Remove.
            case PCB_CONSTRAINT_T:
            case PCB_3D_BODY_T:
                if( !( changeFlags & CHT_DONE ) )
                {
                    if( m_isFootprintEditor )
                    {
                        if( FOOTPRINT* parentFP = board->GetFirstFootprint() )
                        {
                            parentFP->Remove( boardItem );
                            itemsChanged.push_back( parentFP );
                        }
                    }
                    else if( FOOTPRINT* parentFP = boardItem->GetParentFootprint() )
                    {
                        parentFP->Remove( boardItem );
                        itemsChanged.push_back( parentFP );
                    }
                    else
                    {
                        board->Remove( boardItem, REMOVE_MODE::BULK );
                        bulkRemovedItems.push_back( boardItem );
                    }
                }

                break;

            // Metadata items
            case PCB_NETINFO_T:
                board->Remove( boardItem, REMOVE_MODE::BULK );
                bulkRemovedItems.push_back( boardItem );
                break;

            default:                // other types do not need to (or should not) be handled
                wxASSERT( false );
                break;
            }

            if( preEditImage )
            {
                restorePreEditState( boardItem, preEditImage );

                // The board held the item in its pre-edit state before this commit
                if( boardItem->Type() != PCB_MARKER_T )
                    propagateDamage( boardItem, staleZones, staleRuleAreas );
            }

            // Removed items are owned by undo/redo, but a hidden field still belongs to its footprint
            if( boardItem->Type() != PCB_FIELD_T )
                boardItem->SetFlags( UR_TRANSIENT );

            break;
        }

        case CHT_MODIFY:
        {
            BOARD_ITEM* boardItemCopy = static_cast<BOARD_ITEM*>( entry.m_copy );

            syncLibPolys( boardItem );

            if( !( aCommitFlags & SKIP_UNDO ) )
            {
                ITEM_PICKER itemWrapper( nullptr, boardItem, UNDO_REDO::CHANGED );
                itemWrapper.SetLink( entry.m_copy );
                entry.m_copy = nullptr;   // We've transferred ownership to the undo list
                undoList.PushItem( itemWrapper );
            }

            if( !( aCommitFlags & SKIP_CONNECTIVITY ) && !isNoGeometryItem( boardItem ) )
            {
                connectivity->MarkItemNetAsDirty( boardItemCopy );
                connectivity->Update( boardItem );
            }

            if( boardItem->Type() != PCB_MARKER_T )
            {
                propagateDamage( boardItemCopy, staleZones, staleRuleAreas );   // before
                propagateDamage( boardItem, staleZones, staleRuleAreas );       // after
            }

            updateComponentClasses( boardItem );

            if( view && !isNoGeometryItem( boardItem ) )
                view->Update( boardItem );

            itemsChanged.push_back( boardItem );
            break;
        }

        default:
            UNIMPLEMENTED_FOR( boardItem->GetClass() );
            break;
        }

        // Delete any copies we still have ownership of
        delete entry.m_copy;
        entry.m_copy = nullptr;

        boardItem->ClearEditFlags();
        boardItem->RunOnChildren(
                [&]( BOARD_ITEM* item )
                {
                    item->ClearEditFlags();
                },
                RECURSE_MODE::RECURSE );

        // Members that stay must not point at a group the undo list frees one day; undo links them again
        if( changeType == CHT_REMOVE )
        {
            if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( boardItem ) )
                group->RemoveAll();
        }
    } // ... and regenerate them.

    // Deselection above keys off the SELECTED flag on the removed item itself, but the selection
    // may separately hold an owned descendant such as a pad, field or table cell.  Descendants
    // are freed along with the removed parent, so prune them here or the selection keeps a
    // dangling pointer that the next repaint dereferences.
    if( selTool && !removedItems.empty() )
    {
        for( EDA_ITEM* selectedItem : selTool->GetSelection().GetItems() )
        {
            for( EDA_ITEM* ancestor = selectedItem; ancestor; ancestor = ancestor->GetParent() )
            {
                if( removedItems.count( ancestor ) )
                {
                    selTool->RemoveItemFromSel( selectedItem, true /* quiet mode */ );
                    itemsDeselected = true;
                    break;
                }
            }
        }
    }

    // Invalidate component classes
    board->GetComponentClassManager().InvalidateComponentClasses();

    if( m_isBoardEditor )
    {
        size_t originalCount = m_entries.size();

        if( aCommitFlags & SKIP_CONNECTIVITY )
        {
            connectivity->ClearRatsnest();
            connectivity->ClearLocalRatsnest();
        }
        else
        {
            connectivity->RecalculateRatsnest( this );
            board->UpdateRatsnestExclusions();
            connectivity->ClearLocalRatsnest();

            if( frame )
                frame->GetCanvas()->RedrawRatsnest();

            board->OnRatsnestChanged();
        }

        if( solderMaskDirty )
        {
            if( frame )
                frame->HideSolderMask();
        }

        if( updateBoardBoundingBox )
        {
            if( PCB_BOARD_OUTLINE* outline = board->BoardOutline() )
            {
                board->UpdateBoardOutline();

                if( view )
                {
                    if( view->HasItem( outline ) )
                        view->Update( outline );
                    else
                        view->Add( outline );
                }
            }

            RefreshDrillMapOutlines( *board, view );
        }

        if( PCBNEW_SETTINGS* cfg = GetAppSettings<PCBNEW_SETTINGS>( "pcbnew" ) )
        {
            if( !staleRuleAreas.empty()
                && ( cfg->m_Display.m_TrackClearance == SHOW_WITH_VIA_ALWAYS || cfg->m_ViewersDisplay.m_PadClearance ) )
            {
                if( view )
                    view->UpdateCollidingItems( staleRuleAreas, { PCB_TRACE_T, PCB_ARC_T, PCB_VIA_T, PCB_PAD_T } );
            }
        }

        if( !staleTeardropPadsAndVias.empty() || !staleTeardropTracks.empty() )
        {
            size_t entriesBeforeTeardrops = m_entries.size();

            teardropMgr.UpdateTeardrops( *this, &staleTeardropPadsAndVias, &staleTeardropTracks );

            // UpdateTeardrops() can modify the ratsnest data. So rebuild this ratsnest data
            if( m_entries.size() != entriesBeforeTeardrops )
                connectivity->RecalculateRatsnest( this );
        }

        // Log undo items for any connectivity or teardrop changes
        for( size_t i = originalCount; i < m_entries.size(); ++i )
        {
            COMMIT_LINE& entry = m_entries[i];
            BOARD_ITEM*  boardItem = nullptr;
            BOARD_ITEM*  boardItemCopy = nullptr;

            if( entry.m_item && entry.m_item->IsBOARD_ITEM() )
                boardItem = static_cast<BOARD_ITEM*>( entry.m_item );

            if( entry.m_copy && entry.m_copy->IsBOARD_ITEM() )
                boardItemCopy = static_cast<BOARD_ITEM*>( entry.m_copy );

            wxCHECK2( boardItem, continue );

            // Listeners such as the net inspector must see a net the ratsnest update changed, and the zones around it
            // must keep away from it or connect to it now
            if( ( entry.m_type & CHT_TYPE ) == CHT_MODIFY )
            {
                itemsChanged.push_back( boardItem );
                propagateDamage( boardItem, staleZones, staleRuleAreas );
            }

            if( !( aCommitFlags & SKIP_UNDO ) )
            {
                ITEM_PICKER itemWrapper( nullptr, boardItem, convert( entry.m_type & CHT_TYPE ) );
                itemWrapper.SetLink( boardItemCopy );
                undoList.PushItem( itemWrapper );
            }
            else
            {
                delete entry.m_copy;
            }

            if( view && !isNoGeometryItem( boardItem ) )
            {
                if( ( entry.m_type & CHT_TYPE ) == CHT_ADD )
                    view->Add( boardItem );
                else if( ( entry.m_type & CHT_TYPE ) == CHT_REMOVE )
                    view->Remove( boardItem );
                else
                    view->Update( boardItem );
            }
        }
    }

    if( bulkAddedItems.size() > 0 || bulkRemovedItems.size() > 0 || itemsChanged.size() > 0 )
        board->OnItemsCompositeUpdate( bulkAddedItems, bulkRemovedItems, itemsChanged );

    // A shrinking table deletes the cells past its new end and the selection holds those
    // cells directly, so it has to be resolved again from what is still on the board
    if( containsGeneratedTable && selTool )
        selTool->RebuildSelection();

    if( staleZones && ( aCommitFlags & MARK_ZONES ) )
    {
        // Found by address, as the list holds zones of copies, too
        const std::unordered_set<ZONE*> stale( staleZones->begin(), staleZones->end() );
        std::unordered_set<EDA_ITEM*>   added;

        for( const COMMIT_LINE& entry : m_entries )
        {
            if( ( entry.m_type & CHT_TYPE ) == CHT_ADD )
                added.insert( entry.m_item );
        }

        staleZones->clear();

        for( ZONE* zone : board->Zones() )
        {
            // Of teardrops only the new ones wait for a fill: what could change that of another has had it made anew
            if( zone->IsTeardropArea() ? !added.contains( zone ) : zone->GetIsRuleArea() || !stale.contains( zone ) )
                continue;

            staleZones->push_back( zone );

            if( !( aCommitFlags & SKIP_UNDO ) && !undoList.ContainsItem( zone ) )
            {
                ITEM_PICKER itemWrapper( nullptr, zone, UNDO_REDO::CHANGED );
                itemWrapper.SetLink( makeImage( zone ) );
                undoList.PushItem( itemWrapper );
            }

            zone->SetNeedRefill( true );
        }
    }

    if( frame )
    {
        if( !( aCommitFlags & SKIP_UNDO ) )
        {
            if( aCommitFlags & APPEND_UNDO )
                frame->AppendCopyToUndoList( undoList, UNDO_REDO::UNSPECIFIED );
            else
                frame->SaveCopyInUndoList( undoList, UNDO_REDO::UNSPECIFIED );
        }
    }

    m_toolMgr->PostEvent( { TC_MESSAGE, TA_MODEL_CHANGE, AS_GLOBAL } );

    if( itemsDeselected )
        m_toolMgr->PostEvent( EVENTS::UnselectedEvent );

    if( autofillZones )
    {
        ZONE_FILLER_TOOL* zoneFillerTool = m_toolMgr->GetTool<ZONE_FILLER_TOOL>();

        for( ZONE* zone : *staleZones )
            zoneFillerTool->DirtyZone( zone );

        if( !( aCommitFlags & CALLER_FILLS_ZONES ) )
            m_toolMgr->PostAction( PCB_ACTIONS::zoneFillDirty );
    }
    else if( staleZones )
    {
        // The list also holds zones of the pre-edit copies, deleted by now (no undo without a frame):
        // only the board's own zones are marked, found by address, never through the list
        const std::unordered_set<ZONE*> stale( staleZones->begin(), staleZones->end() );

        for( ZONE* zone : board->Zones() )
        {
            if( !zone->GetIsRuleArea() && stale.contains( zone ) )
                zone->SetNeedRefill( true );
        }
    }

    // Rehatching only refreshes cached view geometry (consumers regenerate it lazily), and
    // dispatching it headlessly makes the tool manager query the platform cursor position
    if( view )
        m_toolMgr->PostAction( PCB_ACTIONS::rehatchShapes );

    if( frame )
    {
        if( !( aCommitFlags & SKIP_SET_DIRTY ) )
            frame->OnModify();
        else
            frame->Update3DView( true, frame->GetPcbNewSettings()->m_Display.m_Live3DRefresh );

        // Ensure the message panel is updated after committing changes.
        // By default (i.e. if no event posted), display the updated board info
        if( !itemsDeselected && !autofillZones && !selectedModified )
        {
            std::vector<MSG_PANEL_ITEM> msg_list;
            board->GetMsgPanelInfo( frame, msg_list );
            frame->SetMsgPanel( msg_list );
        }
    }

    // After OnModify(), which is to see this commit's undo step: the zone fill posted above runs in here, and pushes, too
    if( selectedModified )
        m_toolMgr->ProcessEvent( EVENTS::SelectedItemsModified );

    if( containsDrillMap && frame )
        frame->RefreshDrillSymbols( KIGFX::LAYERS | KIGFX::GEOMETRY | KIGFX::REPAINT );

    m_pushStagedSideEffects = m_entries.size() != callerEntryCount;
    clear();
}


EDA_ITEM* BOARD_COMMIT::undoLevelItem( EDA_ITEM* aItem ) const
{
    // Easiest way to disallow both a parent and one of its children appearing in the list
    // is to only ever add the parent when either can be legal (ie: in the board editor).
    if( m_isBoardEditor && aItem->IsBOARD_ITEM() )
    {
        if( FOOTPRINT* footprint = static_cast<BOARD_ITEM*>( aItem )->GetParentFootprint() )
            return footprint;
    }

    EDA_ITEM* parent = aItem->GetParent();

    if( parent && BaseType( parent->Type() ) == PCB_TABLE_T )
        return parent;

    return aItem;
}


EDA_ITEM* BOARD_COMMIT::makeImage( EDA_ITEM* aItem ) const
{
    return MakeImage( aItem );
}


EDA_ITEM* BOARD_COMMIT::MakeImage( EDA_ITEM* aItem )
{
    EDA_ITEM* clone = aItem->Clone();
    clone->SetFlags( UR_TRANSIENT );

    return clone;
}


bool BOARD_COMMIT::canRestorePreEditState( EDA_ITEM* aItem ) const
{
    // A group emptied by this commit has no members left to count, but would re-adopt them
    // A marker's report is shared with the DRC dialog, which would lose track of it
    if( !aItem->IsBOARD_ITEM() || aItem->Type() == PCB_FIELD_T || aItem->Type() == PCB_MARKER_T
            || dynamic_cast<EDA_GROUP*>( aItem ) )
    {
        return false;
    }

    bool hasChildren = false;

    static_cast<BOARD_ITEM*>( aItem )->RunOnChildren(
            [&]( BOARD_ITEM* )
            {
                hasChildren = true;
            },
            RECURSE_MODE::NO_RECURSE );

    return !hasChildren;
}


void BOARD_COMMIT::takeDisplayState( EDA_ITEM* aImage, const EDA_ITEM* aItem ) const
{
    COMMIT::takeDisplayState( aImage, aItem );

    if( auto* connected = dynamic_cast<const BOARD_CONNECTED_ITEM*>( aItem ) )
    {
        if( auto* image = dynamic_cast<BOARD_CONNECTED_ITEM*>( aImage ) )
            image->SetLocalRatsnestVisible( connected->GetLocalRatsnestVisible() );
    }
}


void BOARD_COMMIT::swapImage( EDA_ITEM* aItem, EDA_ITEM* aImage ) const
{
    wxCHECK( aItem->IsBOARD_ITEM() && aImage->IsBOARD_ITEM() && aItem->Type() == aImage->Type(), /* void */ );

    static_cast<BOARD_ITEM*>( aItem )->SwapItemData( static_cast<BOARD_ITEM*>( aImage ) );
}


void BOARD_COMMIT::Revert()
{
    RevertToCheckpoint( 0 );
    clear();

    // A save during the commit may have rebuilt tables from the edits just discarded
    RefreshGeneratedTables( *GetBoard() );
}


void BOARD_COMMIT::RevertToCheckpoint( int aCheckpoint )
{
    PICKED_ITEMS_LIST                  undoList;
    std::vector<std::unique_ptr<EDA_ITEM>> revertedImages;
    KIGFX::VIEW*                       view = m_toolMgr->GetView();   // null in headless sessions
    BOARD*                             board = (BOARD*) m_toolMgr->GetModel();
    std::shared_ptr<CONNECTIVITY_DATA> connectivity = board->GetConnectivity();

    board->IncrementTimeStamp();   // clear caches

    auto updateComponentClasses =
            [this]( BOARD_ITEM* boardItem )
            {
                if( boardItem->Type() != PCB_FOOTPRINT_T )
                    return;

                FOOTPRINT* footprint = static_cast<FOOTPRINT*>( boardItem );
                GetBoard()->GetComponentClassManager().RebuildRequiredCaches( footprint );
            };

    std::vector<BOARD_ITEM*> bulkAddedItems;
    std::vector<BOARD_ITEM*> bulkRemovedItems;
    std::vector<BOARD_ITEM*> itemsChanged;
    std::vector<BOARD_ITEM*> itemsToDelete;
    std::vector<PCB_GROUP*>  groups;
    bool                     containsDrillMap = false;

    std::unordered_map<const EDA_ITEM*, EDA_ITEM*> replaced;

    // Restored one at a time, two groups could contain each other for a moment
    for( int ii = aCheckpoint; ii < (int) m_entries.size(); ++ii )
    {
        if( ( m_entries[ii].m_type & CHT_TYPE ) != CHT_MODIFY )
            continue;

        if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( m_entries[ii].m_item ) )
            group->RemoveAll();
    }

    for( int ii = aCheckpoint; ii < (int) m_entries.size(); ++ii )
    {
        COMMIT_LINE& entry = m_entries[ii];

        if( !entry.m_item || !entry.m_item->IsBOARD_ITEM() )
            continue;

        BOARD_ITEM*  boardItem = static_cast<BOARD_ITEM*>( entry.m_item );
        int          changeType = entry.m_type & CHT_TYPE;
        int          changeFlags = entry.m_type & CHT_FLAGS;

        if( boardItem->Type() == PCB_DRILL_CHART_T || boardItem->Type() == PCB_DRILL_MAP_T )
        {
            containsDrillMap |= boardItem->Type() == PCB_DRILL_MAP_T;
        }

        // A pending removal of a modified item is still on the board with its edits
        if( entry.m_copyIsPreEdit && !( changeFlags & CHT_DONE ) )
            changeType = CHT_MODIFY;

        if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( boardItem ); group && changeType != CHT_ADD )
            groups.push_back( group );

        switch( changeType )
        {
        case CHT_ADD:
            if( changeFlags & CHT_DONE )
            {
                if( view && !isNoGeometryItem( boardItem ) )
                    view->Remove( boardItem );

                connectivity->Remove( boardItem );

                if( m_isFootprintEditor )
                {
                    if( FOOTPRINT* parentFP = board->GetFirstFootprint() )
                    {
                        parentFP->Remove( boardItem );
                        itemsChanged.push_back( parentFP );
                    }
                }
                else if( FOOTPRINT* parentFP = boardItem->GetParentFootprint() )
                {
                    parentFP->Remove( boardItem );
                    itemsChanged.push_back( parentFP );
                }
                else
                {
                    board->Remove( boardItem, REMOVE_MODE::BULK );
                    bulkRemovedItems.push_back( boardItem );
                }
            }

            if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( boardItem ) )
                group->RemoveAll();

            // Defer deletion until after OnItemsCompositeUpdate so that
            // board listeners do not receive dangling pointers.
            itemsToDelete.push_back( boardItem );
            entry.m_item = nullptr;
            continue;

        case CHT_REMOVE:
        {
            if( !( changeFlags & CHT_DONE ) )
                break;

            if( view && !isNoGeometryItem( boardItem ) )
                view->Add( boardItem );

            if( m_isFootprintEditor )
            {
                if( FOOTPRINT* parentFP = board->GetFirstFootprint() )
                {
                    parentFP->Add( boardItem, ADD_MODE::INSERT );
                    connectivity->Add( boardItem );
                    itemsChanged.push_back( parentFP );
                }
            }
            else if( FOOTPRINT* parentFP = boardItem->GetParentFootprint() )
            {
                parentFP->Add( boardItem, ADD_MODE::INSERT );
                connectivity->Add( boardItem );
                itemsChanged.push_back( parentFP );
            }
            else
            {
                board->Add( boardItem, ADD_MODE::INSERT );
                bulkAddedItems.push_back( boardItem );
            }

            updateComponentClasses( boardItem );
            break;
        }

        case CHT_MODIFY:
        {
            wxASSERT( entry.m_copy && entry.m_copy->IsBOARD_ITEM() );
            BOARD_ITEM* image = static_cast<BOARD_ITEM*>( entry.m_copy );

            // An image held for a removal predates display changes the caller made since
            if( entry.m_copyIsPreEdit )
                takeDisplayState( image, boardItem );

            swapWithImage( boardItem, image, replaced );

            // Members the commit had added
            if( PCB_GROUP* group = dynamic_cast<PCB_GROUP*>( image ) )
                group->RemoveAll();

            itemsChanged.push_back( boardItem );

            updateComponentClasses( boardItem );
            break;
        }

        default:
            UNIMPLEMENTED_FOR( boardItem->GetClass() );
            break;
        }

        // A swap can hand a later entry's item, such as a pad, to this copy
        revertedImages.emplace_back( std::exchange( entry.m_copy, nullptr ) );

        boardItem->ClearEditFlags();
    }

    // Whatever the order of the entries, a member belongs to the group that lists it now
    for( PCB_GROUP* group : groups )
    {
        for( EDA_ITEM* member : group->GetItems() )
            member->SetParentGroup( group );
    }

    // A group in it may have had no members yet when it was put back
    for( PCB_GROUP* group : groups )
    {
        if( view )
            view->Update( group );
    }

    if( PCB_BASE_EDIT_FRAME* frame = dynamic_cast<PCB_BASE_EDIT_FRAME*>( m_toolMgr->GetToolHolder() ) )
        frame->ReplaceInUndoRedoLists( replaced );

    // Invalidate component classes
    board->GetComponentClassManager().InvalidateComponentClasses();

    if( bulkAddedItems.size() > 0 || bulkRemovedItems.size() > 0 || itemsChanged.size() > 0 )
        board->OnItemsCompositeUpdate( bulkAddedItems, bulkRemovedItems, itemsChanged );

    if( m_isBoardEditor )
    {
        for( BOARD_ITEM* item : itemsToDelete )
            connectivity->Remove( item );

        auto isZone =
                []( const BOARD_ITEM* aItem )
                {
                    return aItem->Type() == PCB_ZONE_T;
                };

        // A fill, even one that was cancelled, has changed it without the commit
        if( std::ranges::any_of( itemsChanged, isZone ) || std::ranges::any_of( bulkAddedItems, isZone ) )
        {
            for( BOARD_CONNECTED_ITEM* item : ZONE_FILLER::UpdateFlashing( board ) )
            {
                connectivity->Update( item );

                if( view )
                    view->Update( item, KIGFX::ALL );
            }
        }
    }

    for( BOARD_ITEM* item : itemsToDelete )
        delete item;

    if( m_isBoardEditor )
    {
        connectivity->RecalculateRatsnest();
        board->UpdateRatsnestExclusions();
        board->OnRatsnestChanged();
    }

    if( PCB_SELECTION_TOOL* selTool = m_toolMgr->GetTool<PCB_SELECTION_TOOL>() )
        selTool->RebuildSelection();

    // Property panel needs to know about the reselect
    m_toolMgr->PostEvent( EVENTS::SelectedItemsModified );

    if( containsDrillMap )
    {
        if( PCB_BASE_FRAME* frame = dynamic_cast<PCB_BASE_FRAME*>( m_toolMgr->GetToolHolder() ) )
        {
            frame->RefreshDrillSymbols( KIGFX::LAYERS | KIGFX::GEOMETRY | KIGFX::REPAINT );
        }
    }

    dropEntriesAfter( aCheckpoint );
}


EDA_ITEM* BOARD_COMMIT::ResolveItem( KIID& aID )
{
    if( aID == niluuid )
        return nullptr;

    for( COMMIT_LINE& entry : m_entries )
    {
        if( entry.m_item && entry.m_item->IsBOARD_ITEM() && entry.m_item->m_Uuid == aID )
            return entry.m_item;
    }

    return nullptr;
}
