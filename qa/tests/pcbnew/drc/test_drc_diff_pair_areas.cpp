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
 * @file test_drc_diff_pair_areas.cpp
 *
 * Gaps and uncoupled lengths of a diff pair that passes a rule area with other rules.
 *
 * Which of these errors were found used to depend on the order of the tracks.
 */

#include <algorithm>
#include <fstream>
#include <numeric>

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <netinfo.h>
#include <pcb_track.h>
#include <zone.h>

namespace
{

/// A track of the pair D_P, D_N, along x.  0.2 mm wide.
struct TRACK
{
    bool   isN;
    double from;
    double to;
    double y;
};


struct ERRORS
{
    std::vector<std::set<KIID>> gaps;       ///< the two tracks of each
    int                         uncoupled = 0;
};


struct DIFF_PAIR_AREAS_FIXTURE
{
    DIFF_PAIR_AREAS_FIXTURE() :
            m_tmpDir( wxS( "kicad_drc_diff_pair_areas" ) )
    {}

    static VECTOR2I mm( double aX, double aY ) { return { pcbIUScale.mmToIU( aX ), pcbIUScale.mmToIU( aY ) }; }

    static KIID idOf( int aNumber ) { return KIID( wxString::Format( wxS( "00000000-0000-0000-0000-%012d" ), aNumber ) ); }

    /**
     * Run the DRC on a board with these tracks and a rule area 'area'.
     *
     * @param aOrder has the tracks' indices in the order in which they are added.  Their ids are in the same order.
     * @return errors, where a track has the id of its index in aTracks.
     */
    ERRORS runDrc( const std::string& aRules, const BOX2D& aArea, const std::vector<TRACK>& aTracks,
                   const std::vector<int>& aOrder )
    {
        std::filesystem::path druPath = m_tmpDir.Path() / "rules.kicad_dru";
        std::ofstream( druPath ) << "(version 1)\n" << aRules;

        BOARD         board;
        NETINFO_ITEM* nets[2] = { new NETINFO_ITEM( &board, wxS( "D_P" ), 1 ), new NETINFO_ITEM( &board, wxS( "D_N" ), 2 ) };

        for( NETINFO_ITEM* net : nets )
            board.Add( net );

        ZONE* area = new ZONE( &board );
        area->SetIsRuleArea( true );
        area->SetDoNotAllowTracks( false );
        area->SetDoNotAllowVias( false );
        area->SetDoNotAllowPads( false );
        area->SetDoNotAllowZoneFills( false );
        area->SetDoNotAllowFootprints( false );
        area->SetZoneName( wxS( "area" ) );
        area->SetLayerSet( LSET( { F_Cu } ) );

        area->AppendCorner( mm( aArea.GetLeft(), aArea.GetTop() ), -1 );
        area->AppendCorner( mm( aArea.GetRight(), aArea.GetTop() ), -1 );
        area->AppendCorner( mm( aArea.GetRight(), aArea.GetBottom() ), -1 );
        area->AppendCorner( mm( aArea.GetLeft(), aArea.GetBottom() ), -1 );

        board.Add( area );

        std::map<KIID, int> indices;

        for( size_t i = 0; i < aOrder.size(); ++i )
        {
            const TRACK& track = aTracks[aOrder[i]];
            PCB_TRACK*   item = new PCB_TRACK( &board );

            item->SetUuidDirect( idOf( i ) );
            item->SetLayer( F_Cu );
            item->SetWidth( pcbIUScale.mmToIU( 0.2 ) );
            item->SetStart( mm( track.from, track.y ) );
            item->SetEnd( mm( track.to, track.y ) );
            item->SetNet( nets[track.isN ? 1 : 0] );
            board.Add( item, ADD_MODE::APPEND );
            indices[item->m_Uuid] = aOrder[i];
        }

        board.BuildConnectivity();

        BOARD_DESIGN_SETTINGS& bds = board.GetDesignSettings();
        ERRORS                 errors;

        for( int code = DRCE_FIRST; code <= DRCE_LAST; ++code )
            bds.m_DRCSeverities[code] = RPT_SEVERITY_IGNORE;

        bds.m_DRCSeverities[DRCE_DP_GAP_OUT_OF_RANGE] = RPT_SEVERITY_ERROR;
        bds.m_DRCSeverities[DRCE_DP_UNCOUPLED_LENGTH_TOO_LONG] = RPT_SEVERITY_ERROR;

        bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &board, &bds );
        bds.m_DRCEngine->InitEngine( wxFileName( wxString( druPath.string() ) ) );
        bds.m_DRCEngine->SetViolationHandler(
                [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I& aPos, int aLayer,
                     const std::function<void( PCB_MARKER* )>& )
                {
                    if( aItem->GetErrorCode() == DRCE_DP_UNCOUPLED_LENGTH_TOO_LONG )
                        errors.uncoupled++;
                    else if( aItem->GetErrorCode() == DRCE_DP_GAP_OUT_OF_RANGE )
                        errors.gaps.push_back( { idOf( indices.at( aItem->GetMainItemID() ) ),
                                                 idOf( indices.at( aItem->GetAuxItemID() ) ) } );
                } );

        bds.m_DRCEngine->RunTests( EDA_UNITS::MM, true, false, nullptr );
        bds.m_DRCEngine->ClearViolationHandler();
        return errors;
    }

    /// Whatever the order of the tracks, these errors are told, each of them once.
    void check( const std::string& aRules, const BOX2D& aArea, const std::vector<TRACK>& aTracks,
                const std::vector<std::pair<int, int>>& aGaps, int aUncoupled )
    {
        std::vector<int>            order( aTracks.size() );
        std::vector<std::set<KIID>> expected;

        for( const auto& [first, second] : aGaps )
            expected.push_back( { idOf( first ), idOf( second ) } );

        std::ranges::sort( expected );
        std::iota( order.begin(), order.end(), 0 );

        do
        {
            ERRORS   errors = runDrc( aRules, aArea, aTracks, order );
            wxString tracks;

            for( int i : order )
                tracks += wxString::Format( wxS( " %d" ), i );

            std::ranges::sort( errors.gaps );

            BOOST_TEST_CONTEXT( "Order of the tracks:" << tracks )
            {
                BOOST_CHECK_EQUAL( errors.gaps.size(), expected.size() );
                BOOST_CHECK( errors.gaps == expected );
                BOOST_CHECK_EQUAL( errors.uncoupled, aUncoupled );
            }
        } while( std::next_permutation( order.begin(), order.end() ) );
    }

    KI_TEST::SCOPED_TEMP_DIR m_tmpDir;
};


const std::string PAIR_RULE = "(rule pair (condition \"A.inDiffPair('*')\")";
const std::string AREA_RULE = "(rule area (condition \"A.inDiffPair('*') && A.insideArea('area')\")";

} // namespace


BOOST_FIXTURE_TEST_SUITE( DrcDiffPairAreas, DIFF_PAIR_AREAS_FIXTURE )


// The gap is 0.2 mm all along: right outside of the area, too narrow in it.  Tracks count as inside if any of them is.
BOOST_AUTO_TEST_CASE( FindsWrongGapInArea )
{
    const std::vector<TRACK> tracks = { { false, 0, 10, 0 }, { true, 0, 10, 0.4 },
                                        { false, 10, 20, 0 }, { true, 10, 20, 0.4 } };
    const BOX2D              area( { 12, -2 }, { 6, 4 } );

    check( PAIR_RULE + "(constraint diff_pair_gap (min 0.1mm) (max 0.25mm)))"
                   + AREA_RULE + "(constraint diff_pair_gap (min 0.3mm) (max 0.4mm)))",
           area, tracks, { { 2, 3 } }, 0 );

    // The other way round
    check( PAIR_RULE + "(constraint diff_pair_gap (min 0.3mm) (max 0.4mm)))"
                   + AREA_RULE + "(constraint diff_pair_gap (min 0.1mm) (max 0.25mm)))",
           area, tracks, { { 0, 1 } }, 0 );
}


// Too far apart for 6 mm in the area and 6 mm outside
BOOST_AUTO_TEST_CASE( AddsUpUncoupledLengthOverAreas )
{
    const std::vector<TRACK> tracks = { { false, 0, 6, 0 }, { true, 0, 6, 1.2 }, { false, 6, 12, 0 }, { true, 6, 12, 1.2 } };
    const BOX2D              area( { 7, -2 }, { 4, 6 } );

    for( int max : { 10, 13 } )
    {
        const bool tooLong = max < 12;

        check( PAIR_RULE + "(constraint diff_pair_gap (min 0.1mm) (max 0.25mm))"
                       + "(constraint diff_pair_uncoupled (max " + std::to_string( max ) + "mm)))"
                       + AREA_RULE + "(constraint diff_pair_gap (min 0.1mm) (max 0.4mm)))",
               area, tracks,
               tooLong ? std::vector<std::pair<int, int>>{ { 0, 1 }, { 2, 3 } } : std::vector<std::pair<int, int>>{},
               tooLong ? 1 : 0 );
    }
}


BOOST_AUTO_TEST_CASE( CouplesTracksOnEitherSideOfTheBorder )
{
    for( bool isN : { false, true } )
    {
        // The area has the first one only
        const std::vector<TRACK> tracks = { { isN, 0, 10, 0 }, { !isN, 0, 10, 0.4 } };
        const BOX2D              area( { -1, -2 }, { 12, 2.2 } );
        const std::string        uncoupled = "(constraint diff_pair_uncoupled (max 5mm))";

        check( PAIR_RULE + uncoupled + "(constraint diff_pair_gap (min 0.1mm) (max 0.25mm)))"
                       + AREA_RULE + "(constraint diff_pair_gap (min 0.15mm) (max 0.3mm)))",
               area, tracks, {}, 0 );

        // What the area allows goes for both, and what it doesn't
        check( PAIR_RULE + uncoupled + "(constraint diff_pair_gap (min 0.3mm) (max 0.4mm)))"
                       + AREA_RULE + "(constraint diff_pair_gap (min 0.1mm) (max 0.25mm)))",
               area, tracks, {}, 0 );
        check( PAIR_RULE + "(constraint diff_pair_gap (min 0.1mm) (max 0.25mm)))"
                       + AREA_RULE + "(constraint diff_pair_gap (min 0.3mm) (max 0.4mm)))",
               area, tracks, { { 0, 1 } }, 0 );
    }
}


// Too close to each other, which counts as uncoupled, and for too long
BOOST_AUTO_TEST_CASE( TellsNothingTwice )
{
    check( PAIR_RULE + "(constraint diff_pair_uncoupled (max 5mm)) (constraint diff_pair_gap (min 0.3mm) (max 0.4mm)))",
           BOX2D( { 50, 50 }, { 5, 5 } ), { { false, 0, 10, 0 }, { true, 0, 10, 0.4 } }, { { 0, 1 } }, 1 );
}


BOOST_AUTO_TEST_SUITE_END()
