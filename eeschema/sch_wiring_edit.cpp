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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <sch_wiring_edit.h>

#include <algorithm>
#include <iterator>
#include <map>

#include <core/kicad_algo.h>
#include <sch_commit.h>
#include <sch_edit_frame.h>
#include <sch_group.h>
#include <sch_junction.h>
#include <sch_line.h>
#include <sch_screen.h>
#include <sch_sheet_path.h>
#include <sch_wire_router.h>
#include <schematic.h>
#include <tool/tool_manager.h>
#include <tools/sch_actions.h>
#include <tools/sch_selection_tool.h>
#include <trigo.h>


SCH_WIRING_EDIT::SCH_WIRING_EDIT( SCH_COMMIT& aCommit, SCH_SCREEN* aScreen, SCH_EDIT_FRAME* aFrame ) :
        m_commit( aCommit ),
        m_screen( aScreen ),
        m_frame( aFrame )
{
}


void SCH_WIRING_EDIT::Add( SCH_ITEM* aItem )
{
    if( m_frame )
        m_frame->AddToScreen( aItem, m_screen );
    else
        m_screen->Append( aItem );

    m_commit.Added( aItem, m_screen );
}


void SCH_WIRING_EDIT::Remove( SCH_ITEM* aItem )
{
    if( m_frame )
        m_frame->RemoveFromScreen( aItem, m_screen );
    else
        m_screen->Remove( aItem );

    m_commit.RemovedForCleanup( aItem, m_screen );
}


SCH_LINE* SCH_WIRING_EDIT::BreakLine( SCH_LINE* aLine, const VECTOR2I& aPoint )
{
    m_commit.Modify( aLine, m_screen );

    SCH_LINE* rest = aLine->BreakAt( &m_commit, aPoint );

    aLine->SetFlags( IS_CHANGED | IS_BROKEN );
    rest->SetFlags( IS_NEW | IS_BROKEN );
    m_screen->Update( aLine );
    Add( rest );

    return rest;
}


std::vector<SCH_LINE*> SCH_WIRING_EDIT::SquareLines( const std::vector<SCH_LINE*>& aLines, int aGrid )
{
    std::vector<std::pair<VECTOR2I, VECTOR2I>> ends;
    std::vector<SCH_LINE*>                     parts;

    if( std::ranges::all_of( aLines,
                             []( const SCH_LINE* aLine )
                             {
                                 return aLine->GetStartPoint().x == aLine->GetEndPoint().x
                                        || aLine->GetStartPoint().y == aLine->GetEndPoint().y;
                             } ) )
    {
        return parts;
    }

    for( const SCH_LINE* line : aLines )
        ends.emplace_back( line->GetStartPoint(), line->GetEndPoint() );

    const SCH_SHEET_PATH  sheet = m_screen->Schematic()->Hierarchy().FindSheetForScreen( m_screen );
    const SCH_WIRE_ROUTER router( *m_screen, sheet, aGrid, aLines, true );
    const auto            routes = router.RouteAll( ends );

    for( size_t ii = 0; ii < aLines.size(); ++ii )
    {
        SCH_LINE*                    line = aLines[ii];
        const std::vector<VECTOR2I>& corners = routes[ii].points;

        if( !routes[ii].problem.empty() )
            continue;

        if( corners.empty() )
        {
            Remove( line );
            continue;
        }

        m_commit.Modify( line, m_screen );
        line->SetStartPoint( corners.front() );
        line->SetEndPoint( corners.back() );
        m_screen->Update( line );

        for( size_t corner = 1; corner + 1 < corners.size(); ++corner )
        {
            line = BreakLine( line, corners[corner] );
            parts.push_back( line );
        }
    }

    return parts;
}


std::vector<SCH_LINE*> SCH_WIRING_EDIT::AddWires( const std::vector<VECTOR2I>& aCorners )
{
    std::vector<SCH_LINE*> wires;

    for( size_t ii = 1; ii < aCorners.size(); ++ii )
    {
        SCH_LINE* wire = new SCH_LINE( aCorners[ii - 1], LAYER_WIRE );
        wire->SetEndPoint( aCorners[ii] );
        Add( wire );
        wires.push_back( wire );
    }

    return wires;
}


void SCH_WIRING_EDIT::AddJunction( const VECTOR2I& aPoint )
{
    SCH_JUNCTION* junction = new SCH_JUNCTION( aPoint );

    if( m_screen->GetBus( aPoint ) )
        junction->SetLayer( LAYER_BUS_JUNCTION );

    Add( junction );

    for( SCH_LINE* line : m_screen->GetBusesAndWires( aPoint, true ) )
        BreakLine( line, aPoint );
}


void SCH_WIRING_EDIT::AddNeededJunctions( const std::deque<EDA_ITEM*>& aItems, const std::set<VECTOR2I>& aExcept )
{
    for( const VECTOR2I& point : m_screen->GetNeededJunctions( aItems ) )
    {
        if( !aExcept.contains( point ) )
            AddJunction( point );
    }
}


void SCH_WIRING_EDIT::TrimWires( const std::vector<SCH_ITEM*>& aItems )
{
    for( SCH_ITEM* item : aItems )
    {
        if( !item->IsConnectable() || item->Type() == SCH_LINE_T )
            continue;

        const std::vector<VECTOR2I> points = item->GetConnectionPoints();
        std::vector<SCH_LINE*>      wires;

        for( SCH_ITEM* wire : m_screen->Items().Overlapping( SCH_LINE_T, item->GetBoundingBox() ) )
        {
            if( wire->GetLayer() == LAYER_WIRE && !( wire->GetEditFlags() & ( STRUCT_DELETED | IS_MOVING ) ) )
                wires.push_back( static_cast<SCH_LINE*>( wire ) );
        }

        for( SCH_LINE* wire : wires )
        {
            std::vector<VECTOR2I> on;

            for( const VECTOR2I& point : points )
            {
                if( IsPointOnSegment( wire->GetStartPoint(), wire->GetEndPoint(), point ) )
                    on.push_back( point );
            }

            // Not a wire laid from the one point to the other on purpose
            if( on.size() != 2 || on[0] == on[1] || ( wire->IsEndPoint( on[0] ) && wire->IsEndPoint( on[1] ) ) )
                continue;

            if( ( on[1] - on[0] ).Dot( wire->GetEndPoint() - wire->GetStartPoint() ) < 0 )
                std::swap( on[0], on[1] );

            SCH_LINE* middle = wire->GetStartPoint() == on[0] ? wire : BreakLine( wire, on[0] );

            if( middle->GetEndPoint() != on[1] )
                BreakLine( middle, on[1] );

            Remove( middle );
        }
    }
}


void SCH_COMMIT::ApplyStaged()
{
    SCH_EDIT_FRAME*     frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );
    SCH_SELECTION_TOOL* selTool = m_toolMgr->GetTool<SCH_SELECTION_TOOL>();
    SCHEMATIC*          changedHierarchy = nullptr;

    if( !m_unfinished )
        return;

    std::set<SCH_SCREEN*> screens;

    for( COMMIT_LINE& entry : m_entries )
    {
        SCH_ITEM*   item = static_cast<SCH_ITEM*>( entry.m_item );
        SCH_SCREEN* screen = static_cast<SCH_SCREEN*>( entry.m_screen );

        // SCH_ITEM::Duplicate() stages groups without one
        if( !screen )
            continue;

        screens.insert( screen );

        if( ( entry.m_type & CHT_TYPE ) != CHT_REMOVE )
            updateOnScreen( item, screen );

        if( entry.m_type & CHT_DONE )
            continue;

        if( item->Type() == SCH_SHEET_T && ( entry.m_type & CHT_TYPE ) != CHT_MODIFY )
            changedHierarchy = screen->Schematic();

        if( ( entry.m_type & CHT_TYPE ) == CHT_ADD )
        {
            if( frame )
                frame->AddToScreen( item, screen );
            else
                screen->Append( item );
        }
        else if( ( entry.m_type & CHT_TYPE ) == CHT_REMOVE )
        {
            if( selTool && item->IsSelected() )
                selTool->RemoveItemFromSel( item, true /* quiet mode */ );

            if( frame )
                frame->RemoveFromScreen( item, screen );
            else
                screen->Remove( item );

            // As COMMIT::Stage() does for a removal that is already done
            if( entry.m_copyIsPreEdit )
            {
                restoreRemovedItem( item, entry.m_copy );
                entry.m_copyIsPreEdit = false;
            }
        }
        else
        {
            continue;
        }

        entry.m_type = entry.m_type | CHT_DONE;
    }

    if( changedHierarchy )
        sheetsChanged( changedHierarchy );

    SCH_COMMIT finish( m_toolMgr );
    finish.finishEdit( m_entries, unmovedItems() );

    for( SCH_SCREEN* screen : screens )
    {
        screen->Schematic()->CleanUp( &finish, screen );

        for( SCH_ITEM* item : screen->Items() )
            item->ClearEditFlags();
    }

    Absorb( finish );
    m_unfinished = false;
}


void SCH_COMMIT::updateOnScreen( SCH_ITEM* aItem, SCH_SCREEN* aScreen )
{
    if( !aScreen->CheckIfOnDrawList( aItem ) )
        return;

    SCH_EDIT_FRAME* frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );

    if( frame && frame->GetScreen() == aScreen )
        frame->UpdateItem( aItem, false, true );
    else
        aScreen->Update( aItem );
}


void SCH_COMMIT::stageRemovedGroups()
{
    // Modify() appends to m_entries, so collect before staging group changes.
    std::vector<std::pair<EDA_GROUP*, BASE_SCREEN*>> removedItemGroups;

    for( COMMIT_LINE& entry : m_entries )
    {
        SCH_ITEM* schItem = dynamic_cast<SCH_ITEM*>( entry.m_item );
        int       changeType = entry.m_type & CHT_TYPE;

        wxCHECK2( schItem, continue );

        // A modification of a group that goes too would cancel its removal
        if( EDA_GROUP* group = schItem->GetParentGroup();
            group && changeType == CHT_REMOVE
            && ( GetStatus( group->AsEdaItem(), entry.m_screen ) & CHT_TYPE ) != CHT_REMOVE )
        {
            removedItemGroups.emplace_back( group, entry.m_screen );
        }
    }

    for( const auto& [group, screen] : removedItemGroups )
        Modify( group->AsEdaItem(), screen );
}


bool SCH_COMMIT::HandOver( const wxString& aDescription )
{
    SCH_EDIT_FRAME*        frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );
    SCHEMATIC*             schematic = nullptr;
    PICKED_ITEMS_LIST      undoList;
    std::vector<SCH_ITEM*> added;
    std::vector<SCH_ITEM*> removed;
    std::vector<SCH_ITEM*> changed;
    std::set<SCH_SCREEN*>  screens;

    m_onNewEntry = nullptr;

    // What a staged group has taken from another, or what was taken out of one to be deleted
    std::set<EDA_ITEM*> taken;

    for( const COMMIT_LINE& entry : m_entries )
    {
        if( ( entry.m_type & CHT_TYPE ) == CHT_MODIFY || ( entry.m_type & CHT_DONE ) )
            continue;

        SCH_GROUP* group = dynamic_cast<SCH_GROUP*>( entry.m_item );

        if( ( entry.m_type & CHT_TYPE ) == CHT_REMOVE )
        {
            taken.insert( entry.m_item );
        }
        else if( group )
        {
            taken.insert( group->GetItems().begin(), group->GetItems().end() );

            for( COMMIT_LINE& other : m_entries )
            {
                if( other.m_copy && other.m_copy->GetParentGroup() == group )
                    other.m_copy->SetParentGroup( nullptr );
            }
        }
    }

    // Nobody has seen these
    std::erase_if( m_entries,
                   []( COMMIT_LINE& aEntry )
                   {
                       if( ( aEntry.m_type & CHT_TYPE ) == CHT_MODIFY || ( aEntry.m_type & CHT_DONE ) )
                           return false;

                       // It stays on the sheet with what was edited before
                       if( aEntry.m_copyIsPreEdit )
                       {
                           aEntry.m_type = CHT_MODIFY;
                           aEntry.m_copyIsPreEdit = false;
                           aEntry.m_copyFromRemoval = true;
                           return false;
                       }

                       if( ( aEntry.m_type & CHT_TYPE ) == CHT_ADD )
                       {
                           if( SCH_GROUP* group = dynamic_cast<SCH_GROUP*>( aEntry.m_item ) )
                               group->RemoveAll();

                           if( EDA_GROUP* group = aEntry.m_item->GetParentGroup() )
                               group->RemoveItem( aEntry.m_item );

                           delete aEntry.m_item;
                       }

                       delete aEntry.m_copy;
                       return true;
                   } );

    // It goes back, and a group that is as before then was not changed
    std::erase_if( m_entries,
                   [&]( const COMMIT_LINE& aEntry )
                   {
                       SCH_GROUP* group = dynamic_cast<SCH_GROUP*>( aEntry.m_item );
                       SCH_GROUP* image = dynamic_cast<SCH_GROUP*>( aEntry.m_copy );
                       bool       given = false;

                       if( !group || !image || ( aEntry.m_type & CHT_TYPE ) != CHT_MODIFY )
                           return false;

                       for( EDA_ITEM* member : image->GetItems() )
                       {
                           if( taken.contains( member ) && !member->GetParentGroup() )
                           {
                               group->AddItem( member );
                               given = true;
                           }
                       }

                       if( !given || group->GetItems() != image->GetItems() || group->GetName() != image->GetName()
                           || group->IsLocked() != image->IsLocked()
                           || group->GetCustomProperties() != image->GetCustomProperties() )
                       {
                           return false;
                       }

                       delete image;
                       return true;
                   } );

    // Brings the sets up to date
    dropEntriesAfter( m_entries.size() );
    stageRemovedGroups();

    for( COMMIT_LINE& entry : m_entries )
    {
        SCH_ITEM*   item = static_cast<SCH_ITEM*>( entry.m_item );
        SCH_SCREEN* screen = static_cast<SCH_SCREEN*>( entry.m_screen );
        UNDO_REDO   change = UNDO_REDO::CHANGED;

        if( !screen )
            continue;

        // Else somebody has deleted it since
        const bool there = screen->CheckIfOnDrawList( item );

        schematic = screen->Schematic();
        screens.insert( screen );

        switch( entry.m_type & CHT_TYPE )
        {
        case CHT_ADD:
            change = UNDO_REDO::NEWITEM;

            if( there )
                added.push_back( item );

            break;

        case CHT_REMOVE:
            change = UNDO_REDO::DELETED;
            removed.push_back( item );

            if( EDA_GROUP* group = item->GetParentGroup() )
                group->RemoveItem( item );

            if( SCH_GROUP* group = dynamic_cast<SCH_GROUP*>( item ) )
                group->RemoveAll();

            break;

        default:
            if( there )
            {
                changed.push_back( item );
                updateOnScreen( item, screen );
            }

            break;
        }

        item->ClearEditFlags();

        if( frame )
        {
            ITEM_PICKER picker( screen, item, change );
            picker.SetLink( entry.m_copy );
            entry.m_copy = nullptr;   // now the undo list's
            undoList.PushItem( picker );
        }
    }

    if( !schematic )
        return false;

    undoList.SetDescription( aDescription );

    if( frame )
        frame->SaveCopyInUndoList( undoList, UNDO_REDO::UNSPECIFIED, false );

    for( SCH_SCREEN* screen : screens )
        screen->SetContentModified();

    if( !added.empty() )
        schematic->OnItemsAdded( added );

    if( !removed.empty() )
        schematic->OnItemsRemoved( removed );

    if( !changed.empty() )
        schematic->OnItemsChanged( changed );

    if( frame )
        frame->RecalculateConnections( nullptr, NO_CLEANUP );

    return true;
}


void SCH_COMMIT::Absorb( SCH_COMMIT& aOther )
{
    const bool unfinished = m_unfinished;

    for( COMMIT_LINE& entry : aOther.m_entries )
    {
        SCH_ITEM*   item = static_cast<SCH_ITEM*>( entry.m_item );
        SCH_SCREEN* screen = static_cast<SCH_SCREEN*>( entry.m_screen );

        switch( entry.m_type & CHT_TYPE )
        {
        case CHT_ADD:
            wxASSERT( entry.m_type & CHT_DONE );
            Added( item, screen );
            break;

        case CHT_REMOVE:
            wxASSERT( entry.m_type & CHT_DONE );
            delete entry.m_copy;
            RemovedForCleanup( item, screen );
            break;

        default:
            // An older image, or none for an item that this one has added, goes further back
            if( GetStatus( item, screen ) )
                delete entry.m_copy;
            else
            {
                Modified( item, entry.m_copy, screen );
                m_entries.back().m_copyFromRemoval = entry.m_copyFromRemoval;
            }

            break;
        }
    }

    aOther.clear();
    m_unfinished = unfinished;
}


void SCH_COMMIT::sheetsChanged( SCHEMATIC* aSchematic )
{
    aSchematic->RefreshHierarchy();

    SCH_EDIT_FRAME* frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );

    if( !frame )
        return;

    const SCH_SHEET_LIST hierarchy = aSchematic->Hierarchy();
    SCH_SHEET_PATH       path = frame->GetCurrentSheet();

    while( path.size() > 1 && !alg::contains( hierarchy, path ) )
        path.pop_back();

    if( path != frame->GetCurrentSheet() )
        m_toolMgr->RunAction<SCH_SHEET_PATH*>( SCH_ACTIONS::changeSheet, &path );

    frame->UpdateHierarchyNavigator();
}


std::set<const EDA_ITEM*> SCH_COMMIT::unmovedItems() const
{
    std::set<const EDA_ITEM*> items;

    for( const COMMIT_LINE& entry : m_entries )
    {
        const SCH_ITEM* item = static_cast<const SCH_ITEM*>( entry.m_item );
        const SCH_ITEM* copy = static_cast<const SCH_ITEM*>( entry.m_copy );

        if( ( entry.m_type & CHT_TYPE ) == CHT_MODIFY && copy && item->GetLayer() == copy->GetLayer()
            && item->GetConnectionPoints() == copy->GetConnectionPoints() )
        {
            items.insert( item );
        }
    }

    return items;
}


void SCH_COMMIT::finishEdit( const std::vector<COMMIT_LINE>& aPushed, const std::set<const EDA_ITEM*>& aUnmoved )
{
    SCH_EDIT_FRAME* frame = static_cast<SCH_EDIT_FRAME*>( m_toolMgr->GetToolHolder() );

    std::map<SCH_SCREEN*, std::deque<EDA_ITEM*>> changed;
    std::map<SCH_SCREEN*, std::set<VECTOR2I>>    withoutJunction;

    for( const COMMIT_LINE& entry : aPushed )
    {
        SCH_SCREEN* screen = static_cast<SCH_SCREEN*>( entry.m_screen );

        // SCH_ITEM::Duplicate() stages groups without one
        if( !screen )
            continue;

        if( ( entry.m_type & CHT_TYPE ) != CHT_REMOVE )
            changed[screen].push_back( entry.m_item );
        else if( entry.m_item->Type() == SCH_JUNCTION_T )
            withoutJunction[screen].insert( entry.m_item->GetPosition() );
    }

    for( const auto& [screen, items] : changed )
    {
        std::deque<EDA_ITEM*> moved;

        std::ranges::copy_if( items, std::back_inserter( moved ),
                              [&]( const EDA_ITEM* aItem )
                              {
                                  return !aUnmoved.contains( aItem );
                              } );

        SCH_WIRING_EDIT( *this, screen, frame ).AddNeededJunctions( moved, withoutJunction[screen] );
    }

    for( const auto& [screen, items] : changed )
    {
        for( EDA_ITEM* edaItem : items )
        {
            SCH_ITEM* item = static_cast<SCH_ITEM*>( edaItem );

            if( m_autoplaceOnPush.contains( item ) && item->GetFieldsAutoplaced() != AUTOPLACE_NONE )
            {
                Modify( item, screen );
                item->AutoplaceFields( screen, AUTOPLACE_MANUAL );
            }
        }
    }

    m_autoplaceOnPush.clear();
}
