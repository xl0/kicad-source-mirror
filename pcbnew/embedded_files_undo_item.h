/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

#ifndef EMBEDDED_FILES_UNDO_ITEM_H
#define EMBEDDED_FILES_UNDO_ITEM_H

#include <eda_item.h>
#include <embedded_files.h>

#include <map>
#include <memory>
#include <vector>

class BOARD;
class FOOTPRINT;

/**
 * Undo record for files removed from the board's own embedded files.
 *
 * Footprint images carry their own stores, but nothing else records the board's, so an undone removal would
 * leave older undo steps linking to files that no longer exist.  Each call of Toggle() puts the files back or
 * removes them again.  A file embedded under the same name before the undo is left alone, and redo removes a
 * restored file only while it still holds the restored bytes and nothing links it.
 */
class EMBEDDED_FILES_UNDO_ITEM : public EDA_ITEM
{
public:
    /// @param aRemoved are the files already removed from the board.
    explicit EMBEDDED_FILES_UNDO_ITEM( std::vector<std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>> aRemoved );

    virtual void Toggle( BOARD* aBoard );

    wxString GetClass() const override { return wxT( "EMBEDDED_FILES_UNDO_ITEM" ); }

#if defined( DEBUG )
    void Show( int x, std::ostream& st ) const override {}
#endif

private:
    std::vector<std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>> m_files;
    std::vector<bool>                                           m_restored; ///< Put back by the last undo
    bool                                                        m_removed;
};


/**
 * Undo record for board copies of embedded files that followed a change of footprints.
 *
 * Each call of Toggle() goes back to the other side of the change.  A file that is no longer the one this record
 * left was changed since by something without undo, such as Board Setup, and is left alone.
 */
class EMBEDDED_FILES_CHANGE_ITEM : public EMBEDDED_FILES_UNDO_ITEM
{
public:
    /// The board's file before and after the change, null when it had none.
    using CHANGE = std::pair<std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>,
                             std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>>;

    /// @param aChanges are the changes already made to the board, by file name.
    explicit EMBEDDED_FILES_CHANGE_ITEM( std::map<wxString, CHANGE> aChanges );

    void Toggle( BOARD* aBoard ) override;

    wxString GetClass() const override { return wxT( "EMBEDDED_FILES_CHANGE_ITEM" ); }

private:
    std::map<wxString, CHANGE> m_changes;
};


/// A footprint before and after a change, null when it was added or removed.
struct FOOTPRINT_CHANGE
{
    const FOOTPRINT* before = nullptr;
    const FOOTPRINT* after = nullptr;
};


/**
 * Update the board's own embedded files after those of footprints changed.
 *
 * A board file holds one copy of each file for all footprints, and the board's own copy is the one shown and saved.
 * So files new to a footprint or replaced in it become the board's.  Nothing is ever removed from the board, since
 * others may rely on its copy.  If the board has none, it takes over a file removed from a footprint that still links
 * to it.  Fonts are left alone, the board embeds its own.
 *
 * @param aChanges are all footprints that change, whether the board already holds the old or the new ones.
 * @return the undo record, or null if the board's files did not change.
 */
std::unique_ptr<EMBEDDED_FILES_CHANGE_ITEM>
UpdateBoardEmbeddedFiles( BOARD* aBoard, const std::vector<FOOTPRINT_CHANGE>& aChanges );

#endif // EMBEDDED_FILES_UNDO_ITEM_H
