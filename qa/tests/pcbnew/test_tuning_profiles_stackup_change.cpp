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
 * Stored tuning profile values do not follow the stackup, so a stackup change has to report the
 * profiles which may be outdated by it.
 *
 * https://gitlab.com/kicad/code/kicad/-/issues/26242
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

    auto check =
            [&]( const char* aWhat, BOARD_STACKUP_ITEM_TYPE aType, auto aChange, bool aOutdated )
            {
                BOOST_TEST_CONTEXT( aWhat )
                {
                    settings.m_HasStackup = true;
                    settings.GetStackupDescriptor() = original;

                    for( BOARD_STACKUP_ITEM* item : settings.GetStackupDescriptor().GetList() )
                    {
                        if( item->GetType() == aType )
                            aChange( *item );
                    }

                    std::vector<wxString> expected;

                    if( aOutdated )
                        expected.push_back( wxS( "NC_2" ) );

                    BOOST_CHECK( board->GetTuningProfilesOutdatedByStackup( original ) == expected );
                }
            };

    auto thicker =
            []( BOARD_STACKUP_ITEM& aItem )
            {
                aItem.SetThickness( aItem.GetThickness() * 2 );
            };

    auto recolored =
            []( BOARD_STACKUP_ITEM& aItem )
            {
                aItem.SetColor( wxS( "Purple" ) );
            };

    check( "no change", BS_ITEM_TYPE_DIELECTRIC, []( BOARD_STACKUP_ITEM& ) {}, false );
    check( "dielectric thickness", BS_ITEM_TYPE_DIELECTRIC, thicker, true );
    check( "copper thickness", BS_ITEM_TYPE_COPPER, thicker, true );
    check( "dielectric constant", BS_ITEM_TYPE_DIELECTRIC,
           []( BOARD_STACKUP_ITEM& aItem )
           {
               aItem.SetEpsilonR( 3.5 );
           },
           true );
    check( "additional dielectric sublayer", BS_ITEM_TYPE_DIELECTRIC,
           []( BOARD_STACKUP_ITEM& aItem )
           {
               aItem.AddDielectricPrms( 1 );
           },
           true );
    check( "solder mask color", BS_ITEM_TYPE_SOLDERMASK, recolored, false );
    check( "silkscreen color", BS_ITEM_TYPE_SILKSCREEN, recolored, false );

    check( "solder mask thickness, modelled", BS_ITEM_TYPE_SOLDERMASK, thicker, true );
    profile.m_ModelSolderMask = false;
    check( "solder mask thickness, not modelled", BS_ITEM_TYPE_SOLDERMASK, thicker, false );
}
