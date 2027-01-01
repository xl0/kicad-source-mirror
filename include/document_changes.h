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
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef DOCUMENT_CHANGES_H
#define DOCUMENT_CHANGES_H

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include <kiid.h>
#include <undo_redo_container.h>
#include <wx/string.h>

class UNITS_PROVIDER;


/**
 * What happened to the document of a frame, step by step, for a client of the API that asks what it missed.
 *
 * It is told of each undo step that is made, undone or redone, and writes down at once what a client can use of it: texts and
 * IDs, never pointers, so that nothing here depends on how long the items or the steps live.
 */
class DOCUMENT_CHANGES
{
public:
    enum class KIND
    {
        MADE,
        UNDONE,
        REDONE,
        EXTENDED,   ///< Something was appended to a step made before, such as the refilled zones: an entry with only that
        NO_STEP     ///< A change that can't be undone, such as of the board setup
    };

    struct ITEM
    {
        KIID      id;           ///< niluuid for what is no item, such as the page settings
        UNDO_REDO change;       ///< NEWITEM, DELETED or CHANGED: what became of it by the whole step, also when that was undone.
                                ///< One that was replaced by another with its ID is CHANGED, one that came and went is left out.
        wxString  type;         ///< "Track"
        wxString  description;  ///< "Track GND on F.Cu, length 3.2 mm", as it was right after the change
    };

    struct ENTRY
    {
        uint64_t          number = 0;       ///< Rises from one to the next, not always by one
        KIND              kind = KIND::NO_STEP;
        KIID              step = niluuid;
        wxString          message;          ///< The step's name; with NO_STEP what it was, if that is known
        bool              byApi = false;    ///< Who made, undid or redid it: a client or the person
        std::string       client;           ///< The client's name, if it is known
        bool              madeByApi = false;///< Who had made the step
        unsigned          added = 0;
        unsigned          changed = 0;
        unsigned          removed = 0;
        std::vector<ITEM> items;            ///< The first MAX_ITEMS of them, footprints, symbols and sheets before all others
    };

    static constexpr size_t MAX_ENTRIES = 200;
    static constexpr size_t MAX_ITEMS = 100;

    /// @param aUnits are those of lengths in the descriptions
    DOCUMENT_CHANGES( UNITS_PROVIDER* aUnits ) :
            m_units( aUnits )
    {
    }

    /// The document is another one now, or was read from its files again, or its undo steps were given up.
    void Clear();

    void StepMade( const PICKED_ITEMS_LIST& aStep );
    void StepUndone( const PICKED_ITEMS_LIST& aStep );

    /// To be called when a step is taken off a list.  It is undone unless one of the others is called for it next: tools do that to
    /// take back what they had done.
    void StepTaken( const PICKED_ITEMS_LIST* aStep, bool aToRedo );

    /// A step that was taken is on the undo list again: it was redone, or something may have been appended to it.
    void StepPutBack( const PICKED_ITEMS_LIST& aStep );

    void ChangedWithoutStep();

    /// Says what changes without a step are from now on, until it is called with an empty name: for a client to tell them from those of the settings
    void NameChangesWithoutStep( const wxString& aName ) { m_nameWithoutStep = aName; }

    /// The step was put down to the API and is the person's after all.
    void StepIsPersons( const KIID& aStep );

    /// @return the current state, for Since().
    std::string Now();

    /**
     * @param aNow is an earlier result of Now().
     * @param aComplete is set to false if there was more: the document was read anew since then, or too much has happened.
     * @return what happened since then, as far as it is known.
     */
    std::vector<const ENTRY*> Since( const std::string& aNow, bool& aComplete );

private:
    ENTRY& add( KIND aKind, const PICKED_ITEMS_LIST* aStep, unsigned aFirstItem = 0 );

    /// If a step was taken and not put anywhere, note that it was undone.
    void settle();

    /// A step that is on neither list
    struct TAKEN
    {
        ENTRY    entry;     ///< What to note if it stays so
        unsigned count;     ///< Its items
        bool     toRedo;
    };

    UNITS_PROVIDER*      m_units;
    KIID                 m_load;            ///< Another one after each Clear()
    std::deque<ENTRY>    m_entries;
    uint64_t             m_lastNumber = 0;
    uint64_t             m_lastDropped = 0;
    std::optional<TAKEN> m_taken;
    wxString             m_nameWithoutStep;
};

#endif // DOCUMENT_CHANGES_H
