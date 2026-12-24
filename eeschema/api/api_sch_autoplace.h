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

#ifndef API_SCH_AUTOPLACE_H
#define API_SCH_AUTOPLACE_H

#include <map>
#include <transform.h>
#include <wx/string.h>

class SCH_COMMIT;
class SCH_ITEM;
class SCH_SCREEN;
class SCH_SYMBOL;

/// Whether the user lets KiCad place fields.
bool IsAutoplaceEnabled();

/// Places the fields of a created symbol or sheet if the client gave them no place or left it to KiCad.
void AutoplaceCreatedItem( SCH_COMMIT& aCommit, SCH_ITEM* aItem, SCH_SCREEN* aScreen );

/**
 * Places the fields of an updated symbol again where the editor would after the same change by hand.
 */
class SYMBOL_FIELDS_UPDATE
{
public:
    /// @param aSymbol is the symbol before the update
    SYMBOL_FIELDS_UPDATE( const SCH_SYMBOL& aSymbol );

    void Finish( SCH_COMMIT& aCommit, SCH_SYMBOL& aSymbol, SCH_SCREEN* aScreen ) const;

private:
    struct FIELD
    {
        VECTOR2I position;
        wxString text;
        int      angle;
        int      hAlign;
        int      vAlign;
    };

    static std::map<wxString, FIELD> shownFields( const SCH_SYMBOL& aSymbol );

    bool                      m_autoplaced;
    VECTOR2I                  m_position;
    TRANSFORM                 m_transform;
    int                       m_unit;
    int                       m_bodyStyle;
    std::map<wxString, FIELD> m_fields;
};

#endif // API_SCH_AUTOPLACE_H
