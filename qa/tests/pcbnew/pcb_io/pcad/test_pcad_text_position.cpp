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


#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>

#include <pcbnew/pcb_io/pcb_io_mgr.h>

#include <board.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_text.h>


BOOST_AUTO_TEST_SUITE( PcadTextPosition )


BOOST_AUTO_TEST_CASE( RotatedFootprintText )
{
    std::string path = KI_TEST::GetPcbnewTestDataDir() + "plugins/pcad/issue26230.pcb";

    std::unique_ptr<BOARD> board( PCB_IO_MGR::Load( PCB_IO_MGR::PCAD, path, {}, nullptr, nullptr ) );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    FOOTPRINT* fp = board->Footprints().front();
    BOOST_REQUIRE_EQUAL( fp->Pads().size(), 2 );

    PCB_TEXT* pin1 = nullptr;

    for( BOARD_ITEM* item : board->Drawings() )
    {
        if( item->Type() == PCB_TEXT_T && static_cast<PCB_TEXT*>( item )->GetText() == wxT( "PIN1" ) )
            pin1 = static_cast<PCB_TEXT*>( item );
    }

    BOOST_REQUIRE( pin1 );

    // Pattern texts are in pattern coordinates, so the 90 degree footprint turns them with its pads
    VECTOR2I offset = pin1->GetPosition() - ( fp->Pads()[0]->GetPosition() + fp->Pads()[1]->GetPosition() ) / 2;

    BOOST_CHECK_EQUAL( offset, VECTOR2I( -2 * pcbIUScale.IU_PER_MM, 0 ) );
    BOOST_CHECK_EQUAL( pin1->GetTextAngle().Normalized().AsDegrees(), 120.0 );

    // The reference attribute is an unrotated board offset with an absolute angle
    BOOST_CHECK_EQUAL( fp->Reference().GetPosition() - fp->GetPosition(), VECTOR2I( 5 * pcbIUScale.IU_PER_MM, 0 ) );
    BOOST_CHECK_EQUAL( fp->Reference().GetTextAngle().Normalized().AsDegrees(), 0.0 );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26229
BOOST_AUTO_TEST_CASE( FlippedFootprintText )
{
    std::string path = KI_TEST::GetPcbnewTestDataDir() + "plugins/pcad/issue26229.pcb";

    std::unique_ptr<BOARD> board( PCB_IO_MGR::Load( PCB_IO_MGR::PCAD, path, {}, nullptr, nullptr ) );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE_EQUAL( board->Footprints().size(), 1 );

    FOOTPRINT* fp = board->Footprints().front();
    BOOST_REQUIRE( fp->IsFlipped() );
    BOOST_REQUIRE_EQUAL( fp->Pads().size(), 2 );

    PCB_TEXT* pin1 = nullptr;
    PCB_TEXT* bot1 = nullptr;

    for( BOARD_ITEM* item : board->Drawings() )
    {
        if( item->Type() != PCB_TEXT_T )
            continue;

        PCB_TEXT* text = static_cast<PCB_TEXT*>( item );

        if( text->GetText() == wxT( "PIN1" ) )
            pin1 = text;
        else if( text->GetText() == wxT( "BOT1" ) )
            bot1 = text;
    }

    BOOST_REQUIRE( pin1 );
    BOOST_REQUIRE( bot1 );

    VECTOR2I center = ( fp->Pads()[0]->GetPosition() + fp->Pads()[1]->GetPosition() ) / 2;

    // A top side pattern text moves to the bottom and becomes mirrored
    BOOST_CHECK_EQUAL( pin1->GetLayer(), B_SilkS );
    BOOST_CHECK( pin1->IsMirrored() );
    BOOST_CHECK_EQUAL( pin1->GetPosition() - center, VECTOR2I( 2 * pcbIUScale.IU_PER_MM, 0 ) );
    BOOST_CHECK_EQUAL( pin1->GetTextAngle().Normalized().AsDegrees(), 240.0 );

    // A bottom side pattern text, already mirrored, moves to the top and becomes readable there
    BOOST_CHECK_EQUAL( bot1->GetLayer(), F_SilkS );
    BOOST_CHECK( !bot1->IsMirrored() );
    BOOST_CHECK_EQUAL( bot1->GetPosition() - center, VECTOR2I( -2 * pcbIUScale.IU_PER_MM, 0 ) );
    BOOST_CHECK_EQUAL( bot1->GetTextAngle().Normalized().AsDegrees(), 300.0 );
}


BOOST_AUTO_TEST_SUITE_END()
