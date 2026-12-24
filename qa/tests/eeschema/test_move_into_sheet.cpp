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

/**
 * @file
 * What items take along when they are dropped into a sheet: their references, units and page numbers.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <schematic_utils/schematic_file_util.h>

#include <refdes_utils.h>
#include <sch_commit.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <tools/sch_tool_utils.h>


/// A root with two placements of one sheet
struct MOVE_INTO_SHEET_FIXTURE
{
    MOVE_INTO_SHEET_FIXTURE() :
            m_commit( &m_toolManager )
    {
        KI_TEST::LoadSchematic( m_settingsManager, wxS( "netlists/complex_hierarchy/complex_hierarchy" ), m_schematic );
        m_toolManager.SetEnvironment( m_schematic.get(), nullptr, nullptr, nullptr, nullptr );

        SCH_SHEET_LIST hierarchy = m_schematic->Hierarchy();
        BOOST_REQUIRE_EQUAL( hierarchy.size(), 3 );

        m_root = hierarchy[0];
        m_first = hierarchy[1];
        m_second = hierarchy[2];
        BOOST_REQUIRE( m_first.LastScreen() == m_second.LastScreen() );
    }

    static SCH_SYMBOL* symbolOn( const SCH_SHEET_PATH& aPath )
    {
        for( SCH_ITEM* item : aPath.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            if( SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item ); !symbol->IsPower() )
                return symbol;
        }

        return nullptr;
    }

    SCH_SHEET* addSheet( const SCH_SHEET_PATH& aPath )
    {
        SCH_SHEET* sheet = new SCH_SHEET( m_schematic.get() );
        sheet->SetScreen( new SCH_SCREEN( m_schematic.get() ) );
        aPath.LastScreen()->Append( sheet );
        m_schematic->RefreshHierarchy();
        return sheet;
    }

    /// The reference and unit on a sheet path, empty and 0 without an instance for it
    static std::pair<wxString, int> instance( const SCH_SYMBOL& aSymbol, const KIID_PATH& aPath )
    {
        SCH_SYMBOL_INSTANCE found;

        if( !aSymbol.GetInstance( found, aPath ) )
            return { wxEmptyString, 0 };

        return { found.m_Reference, found.m_Unit };
    }

    static KIID_PATH below( KIID_PATH aPath, const SCH_SHEET* aSheet )
    {
        aPath.push_back( aSheet->m_Uuid );
        return aPath;
    }

    SETTINGS_MANAGER           m_settingsManager;
    std::unique_ptr<SCHEMATIC> m_schematic;
    TOOL_MANAGER               m_toolManager;
    SCH_COMMIT                 m_commit;
    SCH_SHEET_PATH             m_root;
    SCH_SHEET_PATH             m_first;
    SCH_SHEET_PATH             m_second;
};


BOOST_FIXTURE_TEST_SUITE( MoveIntoSheet, MOVE_INTO_SHEET_FIXTURE )


BOOST_AUTO_TEST_CASE( OnePlacementKeepsTheReference )
{
    SCH_SYMBOL* symbol = symbolOn( m_root );
    BOOST_REQUIRE( symbol );
    symbol->SetUnitSelection( &m_root, 2 );

    const wxString reference = symbol->GetRef( &m_root );

    // The one that it is dropped on, whichever comes first
    for( const auto& [target, other] : { std::pair( m_first, m_second ), std::pair( m_second, m_first ) } )
    {
        std::unique_ptr<SCH_SYMBOL> copy( static_cast<SCH_SYMBOL*>( symbol->Clone() ) );

        MoveInstancesIntoSheet( copy.get(), target.Last(), m_root, m_schematic->Hierarchy(), m_commit );

        BOOST_CHECK( instance( *copy, target.Path() ) == std::pair( reference, 2 ) );
        BOOST_CHECK( instance( *copy, other.Path() ) == std::pair( UTIL::GetRefDesUnannotated( reference ), 2 ) );
        BOOST_CHECK( instance( *copy, m_root.Path() ).first.IsEmpty() );
    }

    BOOST_CHECK( instance( *symbol, m_root.Path() ) == std::pair( reference, 2 ) );
    BOOST_CHECK( m_commit.Empty() );
}


BOOST_AUTO_TEST_CASE( EachPlacementOfTheSourceKeepsItsOwn )
{
    SCH_SHEET*                  inner = addSheet( m_first );
    SCH_SYMBOL*                 symbol = symbolOn( m_first );
    std::unique_ptr<SCH_SYMBOL> copy( static_cast<SCH_SYMBOL*>( symbol->Clone() ) );
    const auto                  first = instance( *symbol, m_first.Path() );
    const auto                  second = instance( *symbol, m_second.Path() );

    BOOST_REQUIRE( !first.first.IsEmpty() && !second.first.IsEmpty() && first != second );

    MoveInstancesIntoSheet( copy.get(), inner, m_second, m_schematic->Hierarchy(), m_commit );

    BOOST_CHECK( instance( *copy, below( m_first.Path(), inner ) ) == first );
    BOOST_CHECK( instance( *copy, below( m_second.Path(), inner ) ) == second );
    BOOST_CHECK_EQUAL( copy->GetInstances().size(), symbol->GetInstances().size() );
}


BOOST_AUTO_TEST_CASE( WhatIsBelowASheetGoesWithIt )
{
    SCH_SHEET*                 target = addSheet( m_root );
    SCH_SHEET*                 moved = m_second.Last();

    m_second.SetPageNumber( wxS( "7" ) );

    std::unique_ptr<SCH_SHEET> copy( static_cast<SCH_SHEET*>( moved->Clone() ) );
    const KIID_PATH            around = below( m_root.Path(), target );
    const KIID_PATH            newPath = below( around, moved );
    int                        count = 0;

    MoveInstancesIntoSheet( copy.get(), target, m_root, m_schematic->Hierarchy(), m_commit );

    BOOST_REQUIRE( copy->GetInstance( around ) );
    BOOST_CHECK_EQUAL( copy->GetInstance( around )->m_PageNumber, wxS( "7" ) );

    for( SCH_ITEM* item : m_second.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
    {
        SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );
        const auto  before = instance( *symbol, m_second.Path() );

        BOOST_REQUIRE( !before.first.IsEmpty() );
        BOOST_CHECK( instance( *symbol, newPath ) == before );
        BOOST_CHECK( instance( *symbol, m_first.Path() ) != before );
        count++;
    }

    BOOST_CHECK_GT( count, 0 );
    m_commit.Revert();

    for( SCH_ITEM* item : m_second.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        BOOST_CHECK( instance( *static_cast<SCH_SYMBOL*>( item ), newPath ).first.IsEmpty() );
}


BOOST_AUTO_TEST_SUITE_END()
