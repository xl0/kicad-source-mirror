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

#pragma once

#include <commit.h>

#include <memory>
#include <unordered_map>

class BOARD_ITEM;
class PCB_SHAPE;
class ZONE;
class BOARD;
class PICKED_ITEMS_LIST;
class PCB_TOOL_BASE;
class TOOL_MANAGER;
class EDA_DRAW_FRAME;
class TOOL_BASE;

#define SKIP_UNDO          0x0001
#define APPEND_UNDO        0x0002
#define SKIP_SET_DIRTY     0x0004
#define SKIP_CONNECTIVITY  0x0008
#define ZONE_FILL_OP       0x0010
#define SKIP_TEARDROPS     0x0020
#define SKIP_ENTERED_GROUP 0x0040
/// Note the zones that need a refill, whatever the user's preference is.  The caller has them filled:
/// with a frame by PCB_ACTIONS::zoneFillDirty, else those with ZONE::NeedRefill().
#define CALLER_FILLS_ZONES 0x0080
/// With that one: the fill comes after other steps.  So each step has in it that the zones wait for it, for undo and redo to restore
#define MARK_ZONES         0x0100

class BOARD_COMMIT : public COMMIT
{
public:
    BOARD_COMMIT( EDA_DRAW_FRAME* aFrame );
    BOARD_COMMIT( TOOL_BASE* aTool );
    BOARD_COMMIT( TOOL_MANAGER* aMgr );
    BOARD_COMMIT( TOOL_MANAGER* aMgr, bool aIsBoardEditor, bool aIsFootprintEditor );

    virtual ~BOARD_COMMIT();

    BOARD* GetBoard() const;

    void Push( const wxString& aMessage = wxEmptyString, int aCommitFlags = 0 ) override;

    void Revert() override;
    void RevertToCheckpoint(int aCheckpoint) override;

    COMMIT&      Stage( EDA_ITEM* aItem, CHANGE_TYPE aChangeType,
                        BASE_SCREEN* aScreen = nullptr,
                        RECURSE_MODE aRecurse = RECURSE_MODE::NO_RECURSE ) override;
    COMMIT&      Stage( std::vector<EDA_ITEM*>& container, CHANGE_TYPE aChangeType,
                        BASE_SCREEN* aScreen = nullptr ) override;
    COMMIT&      Stage( const PICKED_ITEMS_LIST& aItems,
                        UNDO_REDO aModFlag = UNDO_REDO::UNSPECIFIED,
                        BASE_SCREEN* aScreen = nullptr ) override;

    /**
     * Remove \a aItem, or free it if it was added earlier in this commit and never reached the board.
     *
     * Remove() cancels such an add without freeing the item, because some callers (tuning patterns) re-add
     * the same pointer later in the commit.  Callers that rebuild their children use this instead.
     *
     * @return true if the item was freed and must not be used again.
     */
    bool RemoveOrDiscard( BOARD_ITEM* aItem );

    /**
     * Put back what \a aItem was before this commit modified it, if it did.
     *
     * To be called before the item is removed: staging the removal discards the modification's image, and
     * undo or Revert() would bring the item back as edited.  Frees the children \a aItem has until then.
     */
    void RestoreItem( BOARD_ITEM* aItem );

    /**
     * Remove a child of a footprint on a board as a modification of the footprint (a field is hidden).  It is freed
     * with the commit.
     *
     * Remove() stages the child itself.  With a modification of the footprint in the same commit, whose image has
     * the child too, undo would bring it back twice.
     */
    void RemoveFromFootprint( BOARD_ITEM* aItem );

    virtual EDA_ITEM* ResolveItem( KIID& aID ) override;

    /**
     * @return true if the last Push() staged changes of its own, such as teardrops or nets
     *         propagated by connectivity, beyond the ones its caller made.
     */
    bool PushStagedSideEffects() const { return m_pushStagedSideEffects; }

    static EDA_ITEM* MakeImage( EDA_ITEM* aItem );

    /**
     * Note in \a aReplaced which children of a footprint, just swapped with \a aImage, took the place of those it had:
     * the image's now, and \a aRemoved.  See PCB_BASE_EDIT_FRAME::ReplaceInUndoRedoLists().
     */
    static void NoteReplacedChildren( const BOARD_ITEM* aFootprint, const BOARD_ITEM* aImage,
                                      const std::vector<std::unique_ptr<BOARD_ITEM>>& aRemoved,
                                      std::unordered_map<const EDA_ITEM*, EDA_ITEM*>& aReplaced );

protected:
    EDA_ITEM* undoLevelItem( EDA_ITEM* aItem ) const override;

    EDA_ITEM* makeImage( EDA_ITEM* aItem ) const override;

    bool canRestorePreEditState( EDA_ITEM* aItem ) const override;

    void swapImage( EDA_ITEM* aItem, EDA_ITEM* aImage ) const override;
    void takeDisplayState( EDA_ITEM* aImage, const EDA_ITEM* aItem ) const override;

private:
    /// Swaps an item on the board with its image from before the commit, in the view and connectivity too.  A
    /// footprint gets the children of the image: aReplaced receives them, by the ones they stand for
    void swapWithImage( BOARD_ITEM* aItem, BOARD_ITEM* aImage,
                        std::unordered_map<const EDA_ITEM*, EDA_ITEM*>& aReplaced );

    void propagateDamage( BOARD_ITEM* aItem, std::vector<ZONE*>* aStaleZones,
                          std::vector<BOX2I>& aStaleRuleAreas );

    /// Copy embedded files that are new or changed in the footprints of this commit to the board.
    void updateBoardEmbeddedFiles( PICKED_ITEMS_LIST& aUndoList, int aCommitFlags );

private:
    TOOL_MANAGER*  m_toolMgr;
    bool           m_isBoardEditor;
    bool           m_isFootprintEditor;
    bool           m_pushStagedSideEffects = false;

    /// Taken out of footprints by RemoveFromFootprint(): undo and redo lists may refer to them until the commit ends
    std::vector<std::unique_ptr<BOARD_ITEM>> m_removedChildren;
};
