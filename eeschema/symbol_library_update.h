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

#ifndef SYMBOL_LIBRARY_UPDATE_H
#define SYMBOL_LIBRARY_UPDATE_H

#include <map>
#include <set>
#include <vector>

#include <wx/string.h>

class LIB_ID;
class LIB_SYMBOL;
class SCH_SCREEN;
class SCH_SHEET_PATH;
class SCH_SYMBOL;
class SCHEMATIC;


/// What placed symbols take from the library when their library symbol is exchanged, beside drawing and pins
struct SYMBOL_UPDATE_OPTIONS
{
    /// Untranslated names of the fields to update
    std::set<wxString> fields;

    /// Update the other fields too, but Reference and Value, and only those that were not edited: their text is that of the
    /// library symbol's copy in the schematic.  One that was deleted here doesn't come back.
    bool otherUneditedFields = false;

    bool removeExtraFields = false;
    bool resetEmptyFields = false;
    bool resetFieldText = true;
    bool resetFieldVisibilities = false;
    bool resetFieldEffects = false;
    bool resetFieldPositions = false;
    bool resetAttributes = false;
    bool resetPinTextVisibility = false;
    bool resetAlternatePins = false;
    bool resetCustomPower = false;
    bool resetPinMapOverrides = false;
};


/// Exchanges the library symbols of placed symbols.  One updater is for all symbols of an operation, so that the units of a part
/// get the same reference if its prefix changes.
class SYMBOL_LIBRARY_UPDATER
{
public:
    /// To be made while all symbols are on their screens
    SYMBOL_LIBRARY_UPDATER( const SCHEMATIC& aSchematic, SYMBOL_UPDATE_OPTIONS aOptions );

    /**
     * The symbol must not be on its screen.  All symbols that will be updated are to be taken off before the first is put back,
     * else the screen keeps the former library symbol and gives the new one another name.
     *
     * Placing the fields again, if they are placed automatically, is up to the caller.
     *
     * @param aLibSymbol is the new library symbol, flattened.
     * @param aInstances are the sheets the symbol is on.
     * @param aScreen is where alternate symbols of design variants are updated too; null for a trial with a copy.
     * @return true if the fields have been placed as in the library.
     */
    bool Update( SCH_SYMBOL& aSymbol, const LIB_ID& aLibId, const LIB_SYMBOL& aLibSymbol,
                 const std::vector<SCH_SHEET_PATH>& aInstances, SCH_SCREEN* aScreen );

private:
    void updateReference( SCH_SYMBOL& aSymbol, const wxString& aPrefix, const std::vector<SCH_SHEET_PATH>& aInstances );

    SYMBOL_UPDATE_OPTIONS        m_options;
    std::set<wxString>           m_usedRefs;
    std::map<wxString, wxString> m_renamedRefs;
};

#endif // SYMBOL_LIBRARY_UPDATE_H
