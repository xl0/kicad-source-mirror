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

/**
 * @file test_drc_exclusion_severity.cpp
 *
 * Reports and the DRC dialog must give excluded violations the severity of the custom rule they violate.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25796
 */

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <base_units.h>
#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <drc/drc_report.h>
#include <json_common.h>
#include <pcb_marker.h>
#include <pcb_track.h>

#include <fstream>
#include <iterator>


namespace
{

struct EXCLUSION_SEVERITY_FIXTURE
{
    EXCLUSION_SEVERITY_FIXTURE() :
            m_tmpDir( wxS( "kicad_drc_exclusion_severity" ) )
    {
        PCB_TRACK* track = new PCB_TRACK( &m_board );
        track->SetLayer( F_Cu );
        track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ) );
        track->SetWidth( pcbIUScale.mmToIU( 0.5 ) );
        m_board.Add( track );
        m_board.BuildConnectivity();
    }

    /// Run DRC with a track width rule of the given severity, as "(severity ...)" or empty.
    void runDrc( const std::string& aRuleSeverity )
    {
        std::filesystem::path druPath = m_tmpDir.Path() / "rules.kicad_dru";

        {
            std::ofstream druOut( druPath );
            druOut << "(version 1)\n"
                      "(rule \"wide\" "
                   << aRuleSeverity << " (constraint track_width (min 1mm)))\n";
        }

        BOARD_DESIGN_SETTINGS& bds = m_board.GetDesignSettings();

        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &m_board, &bds );
        bds.m_DRCEngine->InitEngine( wxFileName( wxString( druPath.string() ) ) );
        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& )
                {
                    if( aItem->GetErrorCode() == DRCE_TRACK_WIDTH )
                        m_board.Add( new PCB_MARKER( aItem, aPos, aLayer ) );
                } );

        m_board.RecordDRCExclusions();
        m_board.DeleteMARKERs();
        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );
        bds.m_DRCEngine->ClearViolationHandler();
        m_board.ResolveDRCExclusions( false );
    }

    /// Check that both reports have a single violation, excluded and of the given severity.
    void checkReports( const std::string& aSeverity )
    {
        auto markers = std::make_shared<DRC_ITEMS_PROVIDER>( &m_board, MARKER_BASE::MARKER_DRC );
        auto ratsnest = std::make_shared<DRC_ITEMS_PROVIDER>( &m_board, MARKER_BASE::MARKER_RATSNEST );
        auto parity = std::make_shared<DRC_ITEMS_PROVIDER>( &m_board, MARKER_BASE::MARKER_PARITY );

        markers->SetSeverities( RPT_SEVERITY_ERROR | RPT_SEVERITY_WARNING | RPT_SEVERITY_EXCLUSION );

        DRC_REPORT report( &m_board, EDA_UNITS::MM, markers, ratsnest, parity );

        BOOST_REQUIRE( report.WriteJsonReport( m_tmpDir.ChildPathStr( wxS( "report.json" ) ) ) );
        BOOST_REQUIRE( report.WriteTextReport( m_tmpDir.ChildPathStr( wxS( "report.txt" ) ) ) );

        std::ifstream  jsonStream( m_tmpDir.Path() / "report.json" );
        nlohmann::json json = nlohmann::json::parse( jsonStream );

        BOOST_REQUIRE_EQUAL( json["violations"].size(), 1 );
        BOOST_CHECK_EQUAL( json["violations"][0]["severity"].get<std::string>(), aSeverity );
        BOOST_CHECK( json["violations"][0]["excluded"].get<bool>() );

        std::ifstream textStream( m_tmpDir.Path() / "report.txt" );
        std::string   text( ( std::istreambuf_iterator<char>( textStream ) ), std::istreambuf_iterator<char>() );

        BOOST_CHECK_MESSAGE( text.find( "; " + aSeverity + " (excluded)" ) != std::string::npos, text );
    }

    KI_TEST::SCOPED_TEMP_DIR m_tmpDir;
    BOARD                    m_board;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( DrcExclusionSeverity, EXCLUSION_SEVERITY_FIXTURE )


BOOST_AUTO_TEST_CASE( ReportsUseRuleSeverity )
{
    std::map<int, SEVERITY>& severities = m_board.GetDesignSettings().m_DRCSeverities;

    for( const auto& [boardSeverity, ruleSeverity, expected] :
         std::vector<std::tuple<SEVERITY, std::string, std::string>>{
                 { RPT_SEVERITY_ERROR, "(severity warning)", "warning" },
                 { RPT_SEVERITY_WARNING, "(severity error)", "error" },
                 { RPT_SEVERITY_ERROR, "", "error" },
                 { RPT_SEVERITY_WARNING, "", "warning" } } )
    {
        BOOST_TEST_CONTEXT( "rule " << ruleSeverity << ", expected " << expected )
        {
            severities[DRCE_TRACK_WIDTH] = boardSeverity;
            m_board.DeleteMARKERs();
            runDrc( ruleSeverity );

            BOOST_REQUIRE_EQUAL( m_board.Markers().size(), 1 );
            m_board.Markers().front()->SetExcluded( true );
            checkReports( expected );

            // The next DRC run makes a new marker, which is excluded again
            runDrc( ruleSeverity );

            BOOST_REQUIRE_EQUAL( m_board.Markers().size(), 1 );
            BOOST_REQUIRE( m_board.Markers().front()->IsExcluded() );
            checkReports( expected );
        }
    }
}


// A rule of severity "exclusion" has no other severity to report, so the board's is used
BOOST_AUTO_TEST_CASE( ExclusionRuleUsesBoardSeverity )
{
    m_board.GetDesignSettings().m_DRCSeverities[DRCE_TRACK_WIDTH] = RPT_SEVERITY_WARNING;
    runDrc( "(severity exclusion)" );

    BOOST_REQUIRE_EQUAL( m_board.Markers().size(), 1 );
    BOOST_CHECK_EQUAL( m_board.Markers().front()->GetSeverity(), RPT_SEVERITY_EXCLUSION );
    checkReports( "warning" );

    m_board.Markers().front()->SetExcluded( true );
    checkReports( "warning" );
}


BOOST_AUTO_TEST_SUITE_END()
