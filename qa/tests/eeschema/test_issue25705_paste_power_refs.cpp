/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <lib_symbol.h>
#include <project.h>
#include <refdes_tracker.h>
#include <sch_reference_list.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <schematic_settings.h>
#include <settings/settings_manager.h>
#include <tools/sch_tool_utils.h>


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25705
 *
 * "Paste Special" with "Keep existing reference designators" gave power symbols numbers which other pasted power
 * symbols kept, and renumbered those of pasted sheets even when their references were free.
 */
struct ISSUE25705_FIXTURE
{
    ISSUE25705_FIXTURE() :
            m_powerLib( wxT( "PWR" ), nullptr ),
            m_normalLib( wxT( "R" ), nullptr )
    {
        m_settingsManager.LoadProject( "" );
        m_schematic = std::make_unique<SCHEMATIC>( &m_settingsManager.Prj() );
        m_schematic->CreateDefaultScreens();
        m_powerLib.SetGlobalPower();

        m_path.push_back( m_schematic->GetTopLevelSheets().at( 0 ) );

        // A second instance of the same screen
        m_otherSheet = std::make_unique<SCH_SHEET>( m_schematic.get() );
        m_otherSheet->SetScreen( m_path.LastScreen() );
        m_otherPath.push_back( m_otherSheet.get() );
    }

    SCH_SYMBOL* add( const LIB_SYMBOL& aLib, const wxString& aRef )
    {
        SCH_SYMBOL* symbol = new SCH_SYMBOL( aLib, aLib.GetLibId(), &m_path, 1, 0, VECTOR2I( 0, 0 ) );
        symbol->SetRef( &m_path, aRef );
        symbol->SetRef( &m_otherPath, aRef );
        m_path.LastScreen()->Append( symbol );
        return symbol;
    }

    /// Annotate the symbols as a paste which keeps references does.
    void paste( const std::vector<SCH_SYMBOL*>& aExisting, const std::vector<SCH_SYMBOL*>& aPasted,
                const std::vector<SCH_SHEET_PATH>& aPaths )
    {
        SCH_REFERENCE_LIST                 existingRefs;
        std::set<wxString>                 schematicRefs;
        std::set<std::pair<wxString, int>> seenRefs;
        std::vector<SCH_REFERENCE_LIST>    toAnnotate( aPaths.size() );

        for( SCH_SYMBOL* symbol : aExisting )
        {
            existingRefs.AddItem( SCH_REFERENCE( symbol, m_path ) );
            schematicRefs.insert( symbol->GetRef( &m_path ) );
        }

        for( size_t ii = 0; ii < aPaths.size(); ii++ )
        {
            SCH_REFERENCE_LIST pasted;

            for( SCH_SYMBOL* symbol : aPasted )
                pasted.AddItem( SCH_REFERENCE( symbol, aPaths[ii] ) );

            SortPastedReferences( pasted, schematicRefs, seenRefs, toAnnotate[ii], existingRefs );
        }

        for( SCH_REFERENCE_LIST& refs : toAnnotate )
        {
            refs.SetRefDesTracker( std::make_shared<REFDES_TRACKER>( false ) );
            refs.ReannotateByOptions( UNSORTED, INCREMENTAL_BY_REF, 0, existingRefs, false, nullptr );
            refs.UpdateAnnotation();

            for( size_t ii = 0; ii < refs.GetCount(); ii++ )
                existingRefs.AddItem( refs[ii] );
        }
    }

    SETTINGS_MANAGER           m_settingsManager;
    std::unique_ptr<SCHEMATIC> m_schematic;
    std::unique_ptr<SCH_SHEET> m_otherSheet;
    LIB_SYMBOL                 m_powerLib;
    LIB_SYMBOL                 m_normalLib;
    SCH_SHEET_PATH             m_path;
    SCH_SHEET_PATH             m_otherPath;
};


BOOST_FIXTURE_TEST_SUITE( Issue25705PastePowerRefs, ISSUE25705_FIXTURE )


BOOST_AUTO_TEST_CASE( FreeReferencesAreKept )
{
    SCH_SYMBOL* existing = add( m_powerLib, wxT( "#PWR01" ) );
    SCH_SYMBOL* power6 = add( m_powerLib, wxT( "#PWR06" ) );
    SCH_SYMBOL* power7 = add( m_powerLib, wxT( "#PWR07" ) );

    paste( { existing }, { power6, power7 }, { m_path } );

    BOOST_CHECK_EQUAL( power6->GetRef( &m_path ), wxT( "#PWR06" ) );
    BOOST_CHECK_EQUAL( power7->GetRef( &m_path ), wxT( "#PWR07" ) );
}


BOOST_AUTO_TEST_CASE( NewNumberIsNotOneOfAPastedSymbol )
{
    SCH_SYMBOL* existing = add( m_powerLib, wxT( "#PWR01" ) );
    SCH_SYMBOL* taken = add( m_powerLib, wxT( "#PWR01" ) );
    SCH_SYMBOL* unannotated = add( m_powerLib, wxT( "#PWR?" ) );
    SCH_SYMBOL* power2 = add( m_powerLib, wxT( "#PWR02" ) );

    paste( { existing }, { taken, unannotated, power2 }, { m_path } );

    std::set<wxString> refs = { taken->GetRef( &m_path ), unannotated->GetRef( &m_path ) };

    BOOST_CHECK_EQUAL( power2->GetRef( &m_path ), wxT( "#PWR02" ) );
    BOOST_CHECK( refs == std::set<wxString>( { wxT( "#PWR03" ), wxT( "#PWR04" ) } ) );
}


BOOST_AUTO_TEST_CASE( SheetUsedTwiceGetsUniqueNumbers )
{
    SCH_SYMBOL* power = add( m_powerLib, wxT( "#PWR01" ) );

    paste( {}, { power }, { m_path, m_otherPath } );

    BOOST_CHECK_EQUAL( power->GetRef( &m_path ), wxT( "#PWR01" ) );
    BOOST_CHECK_EQUAL( power->GetRef( &m_otherPath ), wxT( "#PWR02" ) );
}


BOOST_AUTO_TEST_CASE( OtherSymbolsKeepDuplicates )
{
    SCH_SYMBOL* existing = add( m_normalLib, wxT( "R1" ) );
    SCH_SYMBOL* pasted = add( m_normalLib, wxT( "R1" ) );

    paste( { existing }, { pasted }, { m_path } );

    BOOST_CHECK_EQUAL( pasted->GetRef( &m_path ), wxT( "R1" ) );
}


BOOST_AUTO_TEST_SUITE_END()
