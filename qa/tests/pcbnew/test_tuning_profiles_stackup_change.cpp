/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or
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

#include <boost/test/unit_test.hpp>

#include <pcbnew_utils/board_test_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <project.h>
#include <project/project_file.h>
#include <project/tuning_profiles.h>
#include <settings/settings_manager.h>


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26242
 */
BOOST_AUTO_TEST_CASE( TuningProfilesOutdatedByStackupChange )
{
    SETTINGS_MANAGER       settingsManager;
    std::unique_ptr<BOARD> board;

    // Profile NC_1 has only zero values, NC_2 has a track delay. Both model the solder mask.
    KI_TEST::LoadBoard( settingsManager, "net_chain_bridging_tuning_profiles", board );

    BOARD_DESIGN_SETTINGS& settings = board->GetDesignSettings();
    const BOARD_STACKUP    original = board->GetStackupOrDefault();
    TUNING_PROFILE&        profile =
            board->GetProject()->GetProjectFile().TuningProfileParameters()->GetTuningProfile( wxS( "NC_2" ) );

    settings.m_HasStackup = true;

    auto outdatedAfter =
            [&]( BOARD_STACKUP_ITEM_TYPE aType, auto aChange )
            {
                settings.GetStackupDescriptor() = original;

                for( BOARD_STACKUP_ITEM* item : settings.GetStackupDescriptor().GetList() )
                {
                    if( item->GetType() == aType )
                        aChange( *item );
                }

                return board->GetTuningProfilesOutdatedByStackup( original );
            };

    auto thicker = []( BOARD_STACKUP_ITEM& aItem ) { aItem.SetThickness( aItem.GetThickness() * 2 ); };
    auto otherEpsilon = []( BOARD_STACKUP_ITEM& aItem ) { aItem.SetEpsilonR( 3.5 ); };
    auto extraSublayer = []( BOARD_STACKUP_ITEM& aItem ) { aItem.AddDielectricPrms( 1 ); };
    auto recolored = []( BOARD_STACKUP_ITEM& aItem ) { aItem.SetColor( wxS( "Purple" ) ); };

    const std::vector<wxString> none;
    const std::vector<wxString> nc2 = { wxS( "NC_2" ) };

    BOOST_CHECK( outdatedAfter( BS_ITEM_TYPE_DIELECTRIC, thicker ) == nc2 );
    BOOST_CHECK( outdatedAfter( BS_ITEM_TYPE_DIELECTRIC, otherEpsilon ) == nc2 );
    BOOST_CHECK( outdatedAfter( BS_ITEM_TYPE_DIELECTRIC, extraSublayer ) == nc2 );
    BOOST_CHECK( outdatedAfter( BS_ITEM_TYPE_COPPER, thicker ) == nc2 );
    BOOST_CHECK( outdatedAfter( BS_ITEM_TYPE_SOLDERMASK, recolored ) == none );
    BOOST_CHECK( outdatedAfter( BS_ITEM_TYPE_SOLDERMASK, thicker ) == nc2 );

    profile.m_ModelSolderMask = false;
    BOOST_CHECK( outdatedAfter( BS_ITEM_TYPE_SOLDERMASK, thicker ) == none );
}
