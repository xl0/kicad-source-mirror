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
 * @file test_issue26084_junction_stub.cpp
 *
 * Regression coverage for https://gitlab.com/kicad/code/kicad/-/issues/26084.
 *
 * Three connections of one net meet at a CADSTAR junction. The one to R3 starts with a 0.08 mm stub
 * along the axis, the one to R2 leaves in the same direction but is 100 nm off the axis at its far
 * end. The cleanup after the import must keep the junction and with it the connection to R2.
 */

#include <boost/test/unit_test.hpp>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <memory>
#include <optional>
#include <set>

#include <advanced_config.h>
#include <sch_commit.h>
#include <sch_io/cadstar/sch_io_cadstar_archive.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <scoped_set_reset.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>


BOOST_AUTO_TEST_CASE( CadstarJunctionWithStubSurvivesCleanup )
{
    ADVANCED_CFG&          config = const_cast<ADVANCED_CFG&>( ADVANCED_CFG::GetCfg() );
    SCOPED_SET_RESET<bool> restoreEngine( config.m_ConnectivityEngine, config.m_ConnectivityEngine );

    // The old engine needs the junction to connect R2, the new one joins wire ends to wires anyway
    for( bool engine : { false, true } )
    {
        BOOST_TEST_CONTEXT( "new engine " << engine )
        {
            config.m_ConnectivityEngine = engine;

            SETTINGS_MANAGER           settings;
            std::unique_ptr<SCHEMATIC> schematic( new SCHEMATIC( nullptr ) );

            settings.LoadProject( "" );
            schematic->SetProject( &settings.Prj() );
            schematic->CurrentSheet().clear();
            schematic->CurrentSheet().push_back( &schematic->Root() );

            SCH_IO_CADSTAR_ARCHIVE plugin;

            BOOST_REQUIRE( plugin.LoadSchematicFile(
                    KI_TEST::GetEeschemaTestDataDir() + "io/cadstar/issue26084_junction_stub.csa",
                    schematic.get() ) );

            TOOL_MANAGER manager;
            manager.SetEnvironment( schematic.get(), nullptr, nullptr, nullptr, nullptr );

            // As SCH_EDIT_FRAME::importFile() does
            schematic->RecalculateConnections( nullptr, GLOBAL_CLEANUP, &manager );

            SCH_SHEET_LIST sheets = schematic->BuildSheetListSortedByPageNumbers();
            BOOST_REQUIRE_EQUAL( sheets.size(), 1u );

            const SCH_SHEET_PATH& sheet = sheets.front();
            const VECTOR2I        junction( schIUScale.mmToIU( 22.86 ), schIUScale.mmToIU( 5.08 ) );

            BOOST_CHECK_EQUAL( sheet.LastScreen()->GetBusesAndWires( junction, false ).size(), 3u );

            bool hasDot = false;

            for( SCH_ITEM* item : sheet.LastScreen()->Items().OfType( SCH_JUNCTION_T ) )
                hasDot |= item->GetPosition() == junction;

            BOOST_CHECK( hasDot );

            std::set<wxString> netNames;
            int                symbolCount = 0;

            for( SCH_ITEM* item : sheet.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
            {
                SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

                // The other pin of each resistor is not connected
                SCH_PIN* pin = symbol->GetPin( symbol->GetRef( &sheet ) == wxT( "R2" ) ? wxT( "1" ) : wxT( "2" ) );
                BOOST_REQUIRE( pin );

                std::optional<wxString> net = pin->GetConnectionName( &sheet );
                BOOST_REQUIRE( net );

                netNames.insert( *net );
                symbolCount++;
            }

            BOOST_CHECK_EQUAL( symbolCount, 3 );
            BOOST_CHECK_EQUAL( netNames.size(), 1u );
        }
    }
}
