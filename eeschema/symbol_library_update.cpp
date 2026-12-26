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

#include <symbol_library_update.h>

#include <memory>

#include <core/kicad_algo.h>
#include <lib_symbol.h>
#include <refdes_utils.h>
#include <sch_field.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <string_utils.h>


SYMBOL_LIBRARY_UPDATER::SYMBOL_LIBRARY_UPDATER( const SCHEMATIC& aSchematic, SYMBOL_UPDATE_OPTIONS aOptions ) :
        m_options( std::move( aOptions ) )
{
    // Snapshot before symbols leave their screens so a prefix change cannot reuse a taken ref
    for( const SCH_SHEET_PATH& path : aSchematic.Hierarchy() )
    {
        SCH_SCREEN* screen = path.LastScreen();

        wxCHECK2( screen, continue );

        for( SCH_ITEM* item : screen->Items().OfType( SCH_SYMBOL_T ) )
            m_usedRefs.insert( static_cast<SCH_SYMBOL*>( item )->GetBaseRef( &path ) );
    }
}


void SYMBOL_LIBRARY_UPDATER::updateReference( SCH_SYMBOL& aSymbol, const wxString& aPrefix,
                                              const std::vector<SCH_SHEET_PATH>& aInstances )
{
    for( const SCH_SHEET_PATH& instance : aInstances )
    {
        wxString oldRef = aSymbol.GetBaseRef( &instance );
        int      number = UTIL::GetRefDesNumber( oldRef );
        wxString ref;
        auto     renamed = m_renamedRefs.find( oldRef );

        if( number < 0 )
        {
            ref = UTIL::GetRefDesUnannotated( aPrefix );
        }
        else if( renamed != m_renamedRefs.end() && UTIL::GetRefDesPrefix( renamed->second ) == aPrefix )
        {
            // Keep the units of a multi-unit symbol together
            ref = renamed->second;
        }
        else
        {
            ref.Printf( wxS( "%s%d" ), aPrefix, number );

            if( ref != oldRef )
            {
                while( m_usedRefs.count( ref ) )
                    ref.Printf( wxS( "%s%d" ), aPrefix, ++number );

                m_usedRefs.insert( ref );
                m_renamedRefs[oldRef] = ref;
            }
        }

        aSymbol.SetRef( &instance, ref );
    }
}


bool SYMBOL_LIBRARY_UPDATER::Update( SCH_SYMBOL& aSymbol, const LIB_ID& aLibId, const LIB_SYMBOL& aLibSymbol,
                                     const std::vector<SCH_SHEET_PATH>& aInstances, SCH_SCREEN* aScreen )
{
    if( aLibId != aSymbol.GetLibId() )
        aSymbol.SetLibId( aLibId );

    // The copy that the schematic had until now
    const std::unique_ptr<LIB_SYMBOL> former = std::move( aSymbol.GetLibSymbolRef() );

    aSymbol.SetLibSymbol( new LIB_SYMBOL( aLibSymbol ) );

    if( aScreen )
        aScreen->IncludeVariantSymbols( aSymbol, true );

    LIB_SYMBOL& libSymbol = *aSymbol.GetLibSymbolRef();

    // They tell which pad a pin goes to, so without them the library's would change nets
    if( !m_options.resetPinMapOverrides )
    {
        libSymbol.SetPinMaps( former ? former->GetPinMaps() : PIN_MAP_SET() );
        libSymbol.SetAssociatedFootprints( former ? former->GetAssociatedFootprints()
                                                  : std::vector<ASSOCIATED_FOOTPRINT>() );
    }

    if( m_options.resetAttributes )
    {
        // Fetch the attributes from the *flattened* library symbol.  They are not supported
        // in derived symbols.
        aSymbol.SetExcludedFromSim( libSymbol.GetExcludedFromSim() );
        aSymbol.SetExcludedFromBOM( libSymbol.GetExcludedFromBOM() );
        aSymbol.SetExcludedFromBoard( libSymbol.GetExcludedFromBoard() );
        aSymbol.SetExcludedFromPosFiles( libSymbol.GetExcludedFromPosFiles() );
    }

    if( m_options.resetPinTextVisibility )
    {
        aSymbol.SetShowPinNames( libSymbol.GetShowPinNames() );
        aSymbol.SetShowPinNumbers( libSymbol.GetShowPinNumbers() );
    }

    auto sameField =
            []( LIB_SYMBOL& aIn, const SCH_FIELD& aField )
            {
                return aField.IsMandatory() ? aIn.GetField( aField.GetId() ) : aIn.GetField( aField.GetName() );
            };

    auto isOther =
            [&]( const SCH_FIELD& aField )
            {
                return m_options.otherUneditedFields && aField.GetId() != FIELD_T::REFERENCE
                       && aField.GetId() != FIELD_T::VALUE;
            };

    bool positionsReset = false;

    for( int ii = (int) aSymbol.GetFields().size() - 1; ii >= 0; ii-- )
    {
        SCH_FIELD& field = aSymbol.GetFields()[ii];

        // Mandatory field names can be translated, so use GetUntranslatedName().
        const bool isNamed = alg::contains( m_options.fields, field.GetUntranslatedName() )
                             || ( field.IsPrivate() && !m_options.otherUneditedFields );

        if( !isNamed && !isOther( field ) )
            continue;

        SCH_FIELD* libField = sameField( libSymbol, field );
        SCH_FIELD* formerField = former ? sameField( *former, field ) : nullptr;
        const bool edited = !isNamed && ( formerField ? field.GetText() != formerField->GetText()
                                                      : libField && !field.GetText().IsEmpty() );

        if( libField )
        {
            field.SetPrivate( libField->IsPrivate() );

            const bool resetText = !edited && ( libField->GetText().IsEmpty() ? m_options.resetEmptyFields
                                                                              : m_options.resetFieldText );

            if( resetText )
            {
                if( field.GetId() == FIELD_T::REFERENCE )
                {
                    updateReference( aSymbol, UTIL::GetRefDesPrefix( libField->GetText() ), aInstances );
                }
                else if( field.GetId() == FIELD_T::VALUE )
                {
                    if( !aSymbol.IsPower() || m_options.resetCustomPower )
                        aSymbol.SetValueFieldText( UnescapeString( libField->GetText() ) );
                }
                else
                {
                    field.SetText( libField->GetText() );
                }
            }

            if( m_options.resetFieldVisibilities )
                field.SetVisible( libField->IsVisible() );

            if( m_options.resetFieldEffects )
            {
                // Careful: the visible bit and position are also set by SetAttributes()
                bool     visible = field.IsVisible();
                VECTOR2I pos = field.GetPosition();

                field.SetAttributes( *libField );

                field.SetVisible( visible );
                field.SetPosition( pos );
                field.SetNameShown( libField->IsNameShown() );
                field.SetCanAutoplace( libField->CanAutoplace() );
            }

            if( m_options.resetFieldPositions )
            {
                field.SetTextPos( aSymbol.GetPosition() + libField->GetTextPos() );
                positionsReset = true;
            }
        }
        else if( !field.IsMandatory() && m_options.removeExtraFields && ( isNamed || ( formerField && !edited ) ) )
        {
            aSymbol.RemoveField( field.GetName() );
        }
    }

    std::vector<SCH_FIELD*> libFields;
    libSymbol.GetFields( libFields );

    for( SCH_FIELD* libField : libFields )
    {
        if( libField->IsMandatory() || aSymbol.GetField( libField->GetName() ) )
            continue;

        const bool deletedHere = former && former->GetField( libField->GetName() );

        if( !alg::contains( m_options.fields, libField->GetUntranslatedName() )
            && ( !m_options.otherUneditedFields || deletedHere ) )
        {
            continue;
        }

        SCH_FIELD* schField = aSymbol.AddField( SCH_FIELD( &aSymbol, FIELD_T::USER, libField->GetName() ) );

        // SetAttributes() also covers text angle, size, italic and bold
        schField->SetAttributes( *libField );
        schField->SetVisible( libField->IsVisible() );
        schField->SetText( libField->GetText() );
        schField->SetTextPos( aSymbol.GetPosition() + libField->GetTextPos() );
        schField->SetPrivate( libField->IsPrivate() );
    }

    // Clear alternate pins as required.
    for( const SCH_SHEET_PATH& instance : aInstances )
    {
        for( SCH_PIN* pin : aSymbol.GetPins( &instance ) )
        {
            // There is a bug that allows the alternate pin name to be set to the default pin name which causes library
            // symbol comparison errors.  Clear the alternate pin name in this case even if the reset option is not
            // checked.  Also clear the alternate pin name if it no longer exists in the alternate pin map.
            if( !pin->GetAlt().IsEmpty()
                && ( m_options.resetAlternatePins || pin->GetAlt() == pin->GetBaseName()
                     || pin->GetAlternates().count( pin->GetAlt() ) == 0 ) )
            {
                pin->SetAlt( wxEmptyString );
            }
        }
    }

    if( m_options.resetPinMapOverrides )
    {
        for( const SCH_SHEET_PATH& instance : aInstances )
            aSymbol.SetPinMapOverride( PIN_MAP_INSTANCE_OVERRIDE(), &instance );
    }

    aSymbol.SetSchSymbolLibraryName( wxEmptyString );
    return positionsReset;
}
