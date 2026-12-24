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

// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/18392
//
// A text variable in the name of a bus label can expand to text with spaces, for example
// ${SHEETNAME}{A B} on a sheet named "CIRCUIT A". The label was then no bus any more.

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <schematic_utils/schematic_file_util.h>

#include <connection_graph.h>
#include <erc/erc_settings.h>
#include <sch_connection.h>
#include <sch_label.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_sheet_pin.h>
#include <schematic.h>
#include <settings/settings_manager.h>


BOOST_AUTO_TEST_CASE( Issue18392_BusLabelVariableWithWhitespace )
{
    SETTINGS_MANAGER           settingsManager;
    std::unique_ptr<SCHEMATIC> schematic;

    KI_TEST::LoadSchematic( settingsManager, wxS( "issue18392/issue18392" ), schematic );
    schematic->ConnectionGraph()->Recalculate( schematic->Hierarchy(), true );

    struct EXPECTED
    {
        wxString              netName; // %s is the letter of the sheet
        std::vector<wxString> members;
    };

    const std::map<wxString, EXPECTED> cases = {
        { wxS( "${SHEETNAME}{A B}" ),
          { wxS( "CIRCUIT\\ %s{A B}" ), { wxS( "CIRCUIT %s.A" ), wxS( "CIRCUIT %s.B" ) } } },
        { wxS( "${SHEETNAME}[0..1]" ),
          { wxS( "CIRCUIT\\ %s[0..1]" ), { wxS( "CIRCUIT %s0" ), wxS( "CIRCUIT %s1" ) } } },

        // Variables in the range
        { wxS( "${SHEETNAME}[1..${N}]" ),
          { wxS( "CIRCUIT\\ %s[1..4]" ),
            { wxS( "CIRCUIT %s1" ), wxS( "CIRCUIT %s2" ), wxS( "CIRCUIT %s3" ), wxS( "CIRCUIT %s4" ) } } },
        { wxS( "${SHEETNAME}[${N}..${M}]" ),
          { wxS( "CIRCUIT\\ %s[4..2]" ), { wxS( "CIRCUIT %s2" ), wxS( "CIRCUIT %s3" ), wxS( "CIRCUIT %s4" ) } } },
        { wxS( "${SHEETNAME}[@{${N}-1}..0]" ),
          { wxS( "CIRCUIT\\ %s[3..0]" ),
            { wxS( "CIRCUIT %s0" ), wxS( "CIRCUIT %s1" ), wxS( "CIRCUIT %s2" ), wxS( "CIRCUIT %s3" ) } } },

        // Spaces which separate members stay
        { wxS( "${SHEETNAME}{${MEMBERS}}" ),
          { wxS( "CIRCUIT\\ %s{M1 M2}" ), { wxS( "CIRCUIT %s.M1" ), wxS( "CIRCUIT %s.M2" ) } } },

        // Quoted spaces are valid in a bus name
        { wxS( "\"${SHEETNAME}\"{C D}" ),
          { wxS( "\"CIRCUIT %s\"{C D}" ), { wxS( "CIRCUIT %s.C" ), wxS( "CIRCUIT %s.D" ) } } },

        // Labels which are not written as a bus stay as they are
        { wxS( "${SHEETNAME}" ), { wxS( "CIRCUIT %s" ), {} } },
        { wxS( "${SHEETNAME} [1..2]" ), { wxS( "CIRCUIT %s [1..2]" ), {} } },
        { wxS( "${BUSLIKE}" ), { wxS( "REV [1..2]" ), {} } }
    };

    // Labels on wires which leave a bus. Those on ${SHEETNAME}{A B} connect through the sheet pin.
    const std::map<wxString, wxString> wireNets = {
        { wxS( "CIRCUIT A.A" ), wxS( "/CIRCUIT A/CIRCUIT A.A" ) },
        { wxS( "CIRCUIT B.A" ), wxS( "/CIRCUIT B/CIRCUIT B.A" ) },
        { wxS( "${SHEETNAME}.A" ), wxS( "/CIRCUIT %s/CIRCUIT %s.A" ) },
        { wxS( "${SHEETNAME}0" ), wxS( "/CIRCUIT %s/CIRCUIT %s0" ) }
    };

    int labels = 0;
    int pins = 0;
    int wireLabels = 0;

    for( const SCH_SHEET_PATH& path : schematic->Hierarchy() )
    {
        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_HIER_LABEL_T ) )
        {
            const SCH_HIERLABEL* label = static_cast<const SCH_HIERLABEL*>( item );
            const EXPECTED&      expected = cases.at( label->GetText() );
            const wxString       letter = path.Last()->GetName().Right( 1 );

            auto forSheet =
                    [&]( wxString aText )
                    {
                        aText.Replace( wxS( "%s" ), letter );
                        return aText;
                    };

            BOOST_TEST_CONTEXT( label->GetText() << " on " << path.PathHumanReadable() )
            {
                wxString shown = forSheet( expected.netName );
                BOOST_CHECK_EQUAL( label->GetShownText( &path, FOR_NETNAME ), shown );

                // The escapes are not for the user's eyes
                shown.Replace( wxS( "\\" ), wxEmptyString );
                BOOST_CHECK_EQUAL( label->GetShownText( &path, FOR_CANVAS ), shown );

                const SCH_CONNECTION* connection = label->Connection( &path );
                BOOST_REQUIRE( connection );
                BOOST_CHECK_EQUAL( connection->IsBus(), !expected.members.empty() );
                BOOST_REQUIRE_EQUAL( connection->Members().size(), expected.members.size() );

                for( size_t i = 0; i < expected.members.size(); ++i )
                    BOOST_CHECK_EQUAL( connection->Members()[i]->Name( true ), forSheet( expected.members[i] ) );
            }

            labels++;
        }

        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_LABEL_T ) )
        {
            const SCH_LABEL* label = static_cast<const SCH_LABEL*>( item );
            wxString         net = wireNets.at( label->GetText() );

            net.Replace( wxS( "%s" ), path.Last()->GetName().Right( 1 ) );

            BOOST_TEST_CONTEXT( label->GetText() << " on " << path.PathHumanReadable() )
            {
                BOOST_REQUIRE( label->Connection( &path ) );
                BOOST_CHECK_EQUAL( label->Connection( &path )->Name(), net );
            }

            wireLabels++;
        }

        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SHEET_T ) )
        {
            for( const SCH_SHEET_PIN* pin : static_cast<SCH_SHEET*>( item )->GetPins() )
            {
                const SCH_CONNECTION* connection = pin->Connection( &path );
                BOOST_REQUIRE( connection );
                BOOST_CHECK( connection->IsBus() );
                BOOST_CHECK_EQUAL( connection->Members().size(), 2 );
                pins++;
            }
        }
    }

    BOOST_CHECK_EQUAL( labels, 20 );
    BOOST_CHECK_EQUAL( pins, 2 );
    BOOST_CHECK_EQUAL( wireLabels, 6 );

    // A wire label which is no member of its bus, or a bus label which is no bus
    ERC_SETTINGS& settings = schematic->ErcSettings();

    for( auto& [code, severity] : settings.m_ERCSeverities )
        severity = RPT_SEVERITY_IGNORE;

    settings.m_ERCSeverities[ERCE_BUS_ENTRY_CONFLICT] = RPT_SEVERITY_ERROR;
    settings.m_ERCSeverities[ERCE_BUS_TO_NET_CONFLICT] = RPT_SEVERITY_ERROR;

    BOOST_CHECK_EQUAL( schematic->ConnectionGraph()->RunERC(), 0 );
}
