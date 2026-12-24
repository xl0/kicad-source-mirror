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

#include <api/api_sch_autoplace.h>

#include <algorithm>

#include <eeschema_settings.h>
#include <kiface_base.h>
#include <sch_commit.h>
#include <sch_field.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_symbol.h>


static void autoplace( SCH_COMMIT& aCommit, SCH_ITEM* aItem, SCH_SCREEN* aScreen )
{
    aItem->AutoplaceFields( aScreen, AUTOPLACE_MANUAL );
    aCommit.AutoplaceOnPush( aItem );
}


bool IsAutoplaceEnabled()
{
    EESCHEMA_SETTINGS* cfg = dynamic_cast<EESCHEMA_SETTINGS*>( Kiface().KifaceSettings() );

    return !cfg || cfg->m_AutoplaceFields.enable;
}


static bool isUnplaced( const SCH_FIELD& aField, const VECTOR2I& aItemPosition )
{
    return aField.GetPosition() == VECTOR2I() || aField.GetPosition() == aItemPosition;
}


void AutoplaceCreatedItem( SCH_COMMIT& aCommit, SCH_ITEM* aItem, SCH_SCREEN* aScreen )
{
    std::vector<SCH_FIELD>* fields = nullptr;

    if( aItem->Type() == SCH_SYMBOL_T )
        fields = &static_cast<SCH_SYMBOL*>( aItem )->GetFields();
    else if( aItem->Type() == SCH_SHEET_T )
        fields = &static_cast<SCH_SHEET*>( aItem )->GetFields();
    else
        return;

    const bool unplaced = std::ranges::all_of( *fields,
                                               [&]( const SCH_FIELD& aField )
                                               {
                                                   return !aField.IsVisible() || aField.GetText().IsEmpty()
                                                          || isUnplaced( aField, aItem->GetPosition() );
                                               } );

    if( unplaced || aItem->GetFieldsAutoplaced() != AUTOPLACE_NONE )
        autoplace( aCommit, aItem, aScreen );
}


std::map<wxString, SYMBOL_FIELDS_UPDATE::FIELD> SYMBOL_FIELDS_UPDATE::shownFields( const SCH_SYMBOL& aSymbol )
{
    std::map<wxString, FIELD> fields;

    for( const SCH_FIELD& field : aSymbol.GetFields() )
    {
        if( field.IsVisible() && !field.GetText().IsEmpty() )
        {
            fields[field.GetName( false )] = { field.GetPosition(), field.GetText(),
                                               field.GetTextAngle().AsTenthsOfADegree(),
                                               static_cast<int>( field.GetHorizJustify() ),
                                               static_cast<int>( field.GetVertJustify() ) };
        }
    }

    return fields;
}


SYMBOL_FIELDS_UPDATE::SYMBOL_FIELDS_UPDATE( const SCH_SYMBOL& aSymbol ) :
        m_autoplaced( aSymbol.GetFieldsAutoplaced() != AUTOPLACE_NONE ),
        m_position( aSymbol.GetPosition() ),
        m_transform( aSymbol.GetTransform() ),
        m_unit( aSymbol.GetUnit() ),
        m_bodyStyle( aSymbol.GetBodyStyle() ),
        m_fields( shownFields( aSymbol ) )
{
}


void SYMBOL_FIELDS_UPDATE::Finish( SCH_COMMIT& aCommit, SCH_SYMBOL& aSymbol, SCH_SCREEN* aScreen ) const
{
    if( aSymbol.GetFieldsAutoplaced() == AUTOPLACE_NONE )
        return;

    // The client asks for it
    if( !m_autoplaced )
    {
        autoplace( aCommit, &aSymbol, aScreen );
        return;
    }

    const VECTOR2I moved = aSymbol.GetPosition() - m_position;
    bool           changed = aSymbol.GetTransform() != m_transform || aSymbol.GetUnit() != m_unit
                   || aSymbol.GetBodyStyle() != m_bodyStyle;

    const std::map<wxString, FIELD> fields = shownFields( aSymbol );

    for( const auto& [name, field] : fields )
    {
        auto it = m_fields.find( name );

        if( it == m_fields.end() )
        {
            changed = true;
            continue;
        }

        const FIELD& before = it->second;
        const bool   stayed = field.position == before.position;
        const bool   followed = field.position == before.position + moved;

        if( ( !stayed && !followed ) || field.angle != before.angle || field.hAlign != before.hAlign
            || field.vAlign != before.vAlign )
        {
            aSymbol.SetFieldsAutoplaced( AUTOPLACE_NONE );
            return;
        }

        changed |= !followed || field.text != before.text;
    }

    changed |= fields.size() != m_fields.size();

    if( changed && IsAutoplaceEnabled() )
        autoplace( aCommit, &aSymbol, aScreen );
}
