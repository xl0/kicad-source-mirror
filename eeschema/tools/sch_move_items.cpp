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

/*
 * The part of SCH_MOVE_TOOL that moves items without a user.
 *
 * It runs the tool's own algorithm in an instance that is not registered with the tool manager, so that nothing of the
 * interactive tool's state is touched.  Only the sheet and the selection come from elsewhere.
 */

#include <tools/sch_move_tool.h>

#include <algorithm>
#include <deque>
#include <set>

#include <core/kicad_algo.h>
#include <sch_commit.h>
#include <sch_edit_frame.h>
#include <sch_group.h>
#include <sch_line.h>
#include <sch_screen.h>
#include <sch_wiring_edit.h>
#include <schematic.h>
#include <schematic_settings.h>
#include <tool/tool_manager.h>
#include <tools/ee_grid_helper.h>
#include <tools/sch_selection_tool.h>


static void forEachChild( EDA_ITEM* aItem, const std::function<void( SCH_ITEM* )>& aFunction )
{
    static_cast<SCH_ITEM*>( aItem )->RunOnChildren( aFunction, RECURSE_MODE::RECURSE );
}


SCH_SCREEN* SCH_MOVE_TOOL::screen() const
{
    return m_screen ? m_screen : m_frame->GetScreen();
}


SCH_SHEET_PATH SCH_MOVE_TOOL::sheetPath() const
{
    if( !m_screen || ( m_frame && m_frame->GetScreen() == m_screen ) )
        return m_frame->GetCurrentSheet();

    // A sheet used more than once has the same items on each path
    for( const SCH_SHEET_PATH& path : m_screen->Schematic()->Hierarchy() )
    {
        if( path.LastScreen() == m_screen )
            return path;
    }

    return SCH_SHEET_PATH();
}


void SCH_MOVE_TOOL::addToScreen( SCH_ITEM* aItem )
{
    if( m_frame )
        m_frame->AddToScreen( aItem, screen() );
    else
        m_screen->Append( aItem );
}


void SCH_MOVE_TOOL::removeFromScreen( SCH_ITEM* aItem )
{
    if( m_frame )
        m_frame->RemoveFromScreen( aItem, screen() );
    else
        m_screen->Remove( aItem );
}


void SCH_MOVE_TOOL::addToSelection( SCH_SELECTION& aSelection, EDA_ITEM* aItem )
{
    if( m_screen )
    {
        aItem->SetSelected();
        aSelection.Add( aItem );
    }
    else
    {
        m_selectionTool->AddItemToSel( aItem, true /* quiet mode */ );
    }
}


void SCH_MOVE_TOOL::updateItem( EDA_ITEM* aItem, bool aUpdateRTree ) const
{
    if( !m_screen || ( m_frame && m_frame->GetScreen() == m_screen ) )
    {
        SCH_TOOL_BASE::updateItem( aItem, aUpdateRTree );
    }
    else if( aUpdateRTree )
    {
        m_screen->Update( static_cast<SCH_ITEM*>( aItem ), false );

        if( aItem->Type() == SCH_GROUP_T )
        {
            forEachChild( aItem,
                          [&]( SCH_ITEM* aChild )
                          {
                              m_screen->Update( aChild, false );
                          } );
        }
    }
}


void SCH_MOVE_TOOL::MoveItems( TOOL_MANAGER* aToolMgr, SCH_COMMIT* aCommit, SCH_SCREEN* aScreen,
                               const std::vector<SCH_ITEM*>& aItems, const VECTOR2I& aOffset, MOVE_MODE aMode )
{
    wxCHECK( aMode == MOVE || aMode == DRAG, /* void */ );

    SCH_MOVE_TOOL tool;
    tool.attachManager( aToolMgr );
    tool.m_frame = static_cast<SCH_EDIT_FRAME*>( aToolMgr->GetToolHolder() );
    tool.m_screen = aScreen;
    tool.m_mode = aMode;
    tool.moveItems( aCommit, aItems, aOffset );
}


void SCH_MOVE_TOOL::moveItems( SCH_COMMIT* aCommit, const std::vector<SCH_ITEM*>& aItems, const VECTOR2I& aOffset )
{
    // Now, so that the undo images carry the user's selection rather than ours
    for( SCH_ITEM* item : aItems )
        aCommit->Modify( item, m_screen, RECURSE_MODE::RECURSE );

    // To the algorithm what is selected moves, so the user's selection is set aside
    const EDA_ITEM_FLAGS                             selectionFlags = SELECTED | STARTPOINT | ENDPOINT;
    std::vector<std::pair<SCH_ITEM*, EDA_ITEM_FLAGS>> userSelection;

    auto setAside =
            [&]( SCH_ITEM* aItem )
            {
                if( aItem->HasFlag( SELECTED ) )
                    userSelection.emplace_back( aItem, aItem->GetFlags() & selectionFlags );

                aItem->ClearFlags( selectionFlags );
            };

    for( SCH_ITEM* item : m_screen->Items() )
    {
        setAside( item );

        if( item->Type() != SCH_GROUP_T )
            forEachChild( item, setAside );
    }

    SCH_SELECTION selection( m_screen );

    for( SCH_ITEM* item : aItems )
    {
        addToSelection( selection, item );

        if( item->Type() == SCH_LINE_T )
            item->SetFlags( STARTPOINT | ENDPOINT );
        else if( item->Type() != SCH_GROUP_T )
            forEachChild( item, []( SCH_ITEM* aChild ) { aChild->SetSelected(); } );
    }

    std::vector<DANGLING_END_ITEM> internalPoints;
    GRID_HELPER_GRIDS              snapLayer = GRID_CURRENT;
    EE_GRID_HELPER                 grid( nullptr );
    int                            xBendCount = 1;
    int                            yBendCount = 1;
    const int                      gridSize = m_screen->Schematic()->Settings().m_ConnectionGridSize;

    grid.SetGridSize( VECTOR2D( gridSize, gridSize ) );

    // As restartMoveOperation(): nobody may have looked at this sheet yet
    m_screen->TestDanglingEnds();

    prepareMoveOperation( selection, aCommit, internalPoints, snapLayer );

    // Laid between items that touched.  The move only stretches them, so they come out slanted.
    std::vector<SCH_LINE*> stretched;

    for( EDA_ITEM* item : selection )
    {
        if( item->Type() == SCH_LINE_T && static_cast<SCH_LINE*>( item )->GetLength() == 0 )
            stretched.push_back( static_cast<SCH_LINE*>( item ) );
    }

    performItemMove( selection, aOffset, aCommit, xBendCount, yBendCount, grid );

    SCH_WIRING_EDIT        wiring( *aCommit, m_screen, m_frame );
    std::vector<SCH_ITEM*> moved;

    for( SCH_LINE* part : wiring.SquareLines( stretched, gridSize ) )
        moved.push_back( part );

    for( SCH_LINE* line : stretched )
    {
        if( !m_screen->CheckIfOnDrawList( line ) )
            selection.Remove( line );
    }

    // From here on as finalizeMoveOperation()

    JoinDragConnectors( m_screen, m_dragConnectors );
    m_dragConnectors.clear();

    moveBendsOffOtherNets( selection, VECTOR2I( gridSize, gridSize ) );

    for( EDA_ITEM* item : selection )
        moved.push_back( static_cast<SCH_ITEM*>( item ) );

    for( SCH_LINE* line : m_newDragLines )
    {
        line->ClearEditFlags();
        aCommit->Added( line, m_screen );
        moved.push_back( line );
    }

    for( SCH_LINE* line : m_changedDragLines )
    {
        line->ClearEditFlags();
        moved.push_back( line );
    }

    for( SCH_ITEM* item : moved )
    {
        updateItem( item, true );
        item->SetConnectivityDirty( true );

        if( !alg::contains( aItems, item ) )
            item->ClearFlags( selectionFlags );
    }

    const std::set<VECTOR2I> freeLineEnds = freeLineEndPositions();

    for( const DANGLING_END_ITEM& end : internalPoints )
    {
        if( m_screen->IsExplicitJunctionNeeded( end.GetPosition() ) )
            wiring.AddJunction( end.GetPosition() );
    }

    wiring.TrimWires( aItems );
    migrateHiddenJunctions( aCommit );
    wiring.AddNeededJunctions( std::deque<EDA_ITEM*>( moved.begin(), moved.end() ) );

    if( m_mode == DRAG )
        trimDanglingLines( aCommit, freeLineEnds );

    auto forEachItem =
            [&]( const std::function<void( SCH_ITEM* )>& aFunction )
            {
                std::set<SCH_ITEM*> items( moved.begin(), moved.end() );

                for( SCH_ITEM* item : m_screen->Items() )
                    items.insert( item );

                for( SCH_ITEM* item : items )
                {
                    aFunction( item );
                    forEachChild( item, aFunction );
                }
            };

    forEachItem(
            [&]( SCH_ITEM* aItem )
            {
                aItem->ClearTempFlags();
                aItem->ClearFlags( selectionFlags );
            } );

    // Before the cleanup, which takes what it removes out of the user's selection
    for( const auto& [item, flags] : userSelection )
        item->SetFlags( flags );

    m_screen->Schematic()->CleanUp( aCommit, m_screen );

    forEachItem(
            []( SCH_ITEM* aItem )
            {
                aItem->ClearEditFlags();
            } );
}
