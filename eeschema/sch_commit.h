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
#include <sch_sheet_path.h>
#include <functional>
#include <optional>

class PICKED_ITEMS_LIST;
class TOOL_MANAGER;
class SCHEMATIC;
class SCH_EDIT_FRAME;
class SCH_BASE_FRAME;
class SCH_ITEM;
class SCH_SCREEN;
class EDA_DRAW_FRAME;
class TOOL_BASE;

template<class T>
class SCH_TOOL_BASE;

#define SKIP_UNDO          0x0001
#define APPEND_UNDO        0x0002
#define SKIP_SET_DIRTY     0x0004
#define SKIP_CONNECTIVITY  0x0008
// With SKIP_UNDO (implicit headless), transfer ownership of removed items to the commit.
#define DELETE_REMOVED_ITEMS 0x0010
// Do what the tools do at the end of an edit: add needed junctions, see also AutoplaceOnPush().
#define FINISH_EDIT        0x0020

/**
 * Commit for the schematic and symbol editors.
 *
 * Outside the symbol editor, Stage() bumps the connectivity revision of the staged item's screen,
 * and the connectivity facade stops serving that screen until the next recalculation.  A commit
 * that staged an item must therefore end in Push() or Revert().  A caller that drops such a commit
 * on purpose must request the recalculation itself.
 */
class SCH_COMMIT : public COMMIT
{
public:
    SCH_COMMIT( TOOL_MANAGER* aToolMgr );
    SCH_COMMIT( TOOL_MANAGER* aToolMgr, bool aIsLibEditor );
    SCH_COMMIT( EDA_DRAW_FRAME* aFrame );
    SCH_COMMIT( SCH_TOOL_BASE<SCH_BASE_FRAME>* aFrame );

    virtual ~SCH_COMMIT();

    void Push( const wxString& aMessage = wxEmptyString, int aCommitFlags = 0 ) override;

    void Revert() override;
    void RevertToCheckpoint( int aCheckpoint ) override;

    COMMIT& Stage( EDA_ITEM *aItem, CHANGE_TYPE aChangeType, BASE_SCREEN *aScreen = nullptr,
                   RECURSE_MODE aRecurse = RECURSE_MODE::NO_RECURSE ) override;
    COMMIT& Stage( std::vector<EDA_ITEM*> &container, CHANGE_TYPE aChangeType,
                   BASE_SCREEN *aScreen = nullptr ) override;

    EDA_ITEM* ResolveItem( KIID& aID ) override;

    /**
     * Put back what \a aItem was before this commit modified it, if it did.
     *
     * To be called before the item is removed: staging the removal discards the modification's image, and
     * undo or Revert() would bring the item back as edited.
     */
    void RestoreItem( SCH_ITEM* aItem, SCH_SCREEN* aScreen );

    /// Removed() for an item that a cleanup may meet again and has to skip until the commit is processed.
    void RemovedForCleanup( SCH_ITEM* aItem, SCH_SCREEN* aScreen );

    /**
     * Put staged additions on their screens and take staged removals off now rather than in Push(), without adding
     * junctions or joining wires.  Revert() still undoes them.
     *
     * To be called after a change of what is in a group: that shows at once, so nobody may find a group or a member there
     * that is not on the sheet, or that goes when HandOver() forgets what was only staged.
     */
    void PutOnScreens();

    /// Tell everyone of sheets that were added or removed, and leave the shown one if it is gone.  Return to it if it is
    /// there again after a Revert().
    void SheetsChanged( SCHEMATIC* aSchematic );

    /**
     * PutOnScreens(), for an operation that depends on what is on the sheet.
     *
     * Junctions are added and wires joined as Push() with FINISH_EDIT would do it: what is connected now is so at the end.
     */
    void ApplyStaged();

    /// Make the changes of another commit part of this one.  They were made after this one's.
    void Absorb( SCH_COMMIT& aOther );

    /**
     * End the commit before somebody else's change of one of its items gets on the undo list: what it has done on the
     * sheets becomes an undo step as it is, what was only staged is forgotten.  It can only be destroyed then.
     *
     * No item comes onto a sheet or leaves it, as somebody else is at work there.
     *
     * @return false if it had not done anything on the sheets.
     */
    bool HandOver( const wxString& aDescription );

    /// Set a function that is called before the commit takes the image of an item, or adds or removes one.  It may be
    /// called twice for one.
    void SetOnNewEntry( std::function<void( const EDA_ITEM* )> aFunction ) { m_onNewEntry = std::move( aFunction ); }

    /// Place the fields of an item of this commit again at a Push() with FINISH_EDIT, when everything
    /// is on the sheet, unless they were placed by hand in the meantime.
    void AutoplaceOnPush( const SCH_ITEM* aItem ) { m_autoplaceOnPush.insert( aItem ); }

    /// @return what the commit stages for \a aItem: itself, or the symbol, table, sheet or label that it is a part of
    EDA_ITEM* undoLevelItem( EDA_ITEM* aItem ) const override;

protected:
    EDA_ITEM* makeImage( EDA_ITEM* aItem ) const override;

    bool canRestorePreEditState( EDA_ITEM* aItem ) const override;

    void swapImage( EDA_ITEM* aItem, EDA_ITEM* aImage ) const override;

    void makeEntry( EDA_ITEM* aItem, CHANGE_TYPE aType, EDA_ITEM* aCopy = nullptr,
                    BASE_SCREEN* aScreen = nullptr ) override;

private:
    void pushLibEdit(  const wxString& aMessage, int aCommitFlags );
    void pushSchEdit(  const wxString& aMessage, int aCommitFlags );

    void revertLibEdit();

    /// Restore a removed item's pre-edit state, including its selection
    void restoreRemovedItem( EDA_ITEM* aItem, EDA_ITEM* aImage ) const override;

    /// Stage what FINISH_EDIT asks for, given the entries that were pushed.
    void finishEdit( const std::vector<COMMIT_LINE>& aPushed, const std::set<const EDA_ITEM*>& aUnmoved );

    /// @return the modified items that connect where they did before.
    std::set<const EDA_ITEM*> unmovedItems() const;

    /// Stage the groups of items that are removed, which will lose them.
    void stageRemovedGroups();

    /// Bring the view and the search tree of the screen up to date with an item that may have changed.
    void updateOnScreen( SCH_ITEM* aItem, SCH_SCREEN* aScreen );

private:
    TOOL_MANAGER*  m_toolMgr;
    bool           m_isLibEditor;

    std::set<const SCH_ITEM*> m_autoplaceOnPush;

    /// The sheet that was shown when the commit removed it, and the one shown instead.
    std::optional<std::pair<SCH_SHEET_PATH, SCH_SHEET_PATH>> m_leftSheet;

    /// Something was staged since ApplyStaged() has added junctions and joined wires.
    bool m_unfinished = false;

    std::function<void( const EDA_ITEM* )> m_onNewEntry;
};
