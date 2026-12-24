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

#include <functional>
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
/// The push of another commit waits for this one, see BOARD_COMMIT::HandOver().  It brings the ratsnest and the nets up
/// to date, and the tools hear of it after that one.
#define HANDED_OVER        0x0100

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

    /// Called before an item gets an entry in this commit, and before the push for those that the push itself adds.
    using ENTRY_LISTENER = std::function<void( const std::vector<const EDA_ITEM*>& )>;

    void SetOnNewEntry( ENTRY_LISTENER aListener ) { m_onNewEntry = std::move( aListener ); }

    /**
     * Draw what a client's commit, which stays open, has changed on the board since the last call.  What is only staged
     * is not on the board and stays unseen.  The connections are searched, and nets spread, at the push.
     */
    void ShowChanges();

    /**
     * End a commit that somebody else has got in the way of: what it has changed on the board becomes an undo step, and
     * what it has only staged, which nobody has seen, is dropped.
     *
     * @param aEdited are the items the other one has edited, which stay as they are.
     * @return false if nothing was on the board.
     */
    bool HandOver( const wxString& aDescription, const std::vector<const EDA_ITEM*>& aEdited );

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

    void makeEntry( EDA_ITEM* aItem, CHANGE_TYPE aType, EDA_ITEM* aCopy = nullptr,
                    BASE_SCREEN* aScreen = nullptr ) override;

private:
    /// Swaps an item on the board with its image from before the commit, in the view and connectivity too.  A
    /// footprint gets the children of the image: aReplaced receives them, by the ones they stand for
    void swapWithImage( BOARD_ITEM* aItem, BOARD_ITEM* aImage,
                        std::unordered_map<const EDA_ITEM*, EDA_ITEM*>& aReplaced );

    void propagateDamage( BOARD_ITEM* aItem, std::vector<ZONE*>* aStaleZones,
                          std::vector<BOX2I>& aStaleRuleAreas );

    /// Let the board's embedded files follow those of the footprints in this commit, see UpdateBoardEmbeddedFiles().
    void updateBoardEmbeddedFiles( PICKED_ITEMS_LIST& aUndoList, int aCommitFlags );

private:
    TOOL_MANAGER*  m_toolMgr;
    bool           m_isBoardEditor;
    bool           m_isFootprintEditor;
    bool           m_pushStagedSideEffects = false;
    ENTRY_LISTENER m_onNewEntry;

    /// Changed on the board, or put back, since the last ShowChanges().  Those without an entry may be gone.
    std::set<EDA_ITEM*> m_unshown;

    /// Taken out of footprints by RemoveFromFootprint(): undo and redo lists may refer to them until the commit ends
    std::vector<std::unique_ptr<BOARD_ITEM>> m_removedChildren;
};
