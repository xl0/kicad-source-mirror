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

#include <base_units.h>
#include <board.h>
#include <footprint.h>
#include <pad.h>
#include <pad_utils.h>
#include <padstack.h>
#include <pcb_shape.h>


BOOST_AUTO_TEST_SUITE( FootprintPadFixup )

struct FOOTPRINT_PAD_FIXUP_FIXTURE
{
    BOARD     m_Board;
    FOOTPRINT m_Footprint;
    PAD*      m_Pad;

    FOOTPRINT_PAD_FIXUP_FIXTURE() :
            m_Footprint( &m_Board ),
            m_Pad( new PAD( &m_Footprint ) )
    {
        m_Board.SetBoardUse( BOARD_USE::FPHOLDER );
        m_Board.SetCopperLayerCount( 4 );
        m_Footprint.SetStackupMode( FOOTPRINT_STACKUP::EXPAND_INNER_LAYERS );

        m_Pad->SetAttribute( PAD_ATTRIB::SMD );
        m_Pad->SetPadstackMode( PADSTACK::MODE::NORMAL );
        m_Pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );

        const VECTOR2I pad_size = VECTOR2I( pcbIUScale.mmToIU( 1.0 ), pcbIUScale.mmToIU( 1.0 ) );
        m_Pad->SetSize( PADSTACK::ALL_LAYERS, pad_size );
        m_Footprint.Add( m_Pad );
    }
};


BOOST_FIXTURE_TEST_CASE( PthPadExpandsToAllCopperLayers, FOOTPRINT_PAD_FIXUP_FIXTURE )
{
    m_Pad->SetAttribute( PAD_ATTRIB::PTH );
    m_Pad->SetLayerSet( LSET( { F_Cu, B_Cu } ) );

    m_Footprint.FixUpPadsForBoard( &m_Board );

    const LSET layers = m_Pad->GetLayerSet();

    BOOST_CHECK_EQUAL( layers.count(), 4u );

    BOOST_CHECK( layers.test( F_Cu ) );
    BOOST_CHECK( layers.test( In1_Cu ) );
    BOOST_CHECK( layers.test( In2_Cu ) );
    BOOST_CHECK( layers.test( B_Cu ) );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24448
// In1.Cu of a library footprint with expanding inner layers stands for all inner layers of the board.
BOOST_FIXTURE_TEST_CASE( CustomPadstackInnerShapeExpands, FOOTPRINT_PAD_FIXUP_FIXTURE )
{
    const auto mm = []( double aValue ) { return pcbIUScale.mmToIU( aValue ); };

    m_Board.SetBoardUse( BOARD_USE::NORMAL );
    m_Board.SetCopperLayerCount( 6 );

    m_Pad->SetAttribute( PAD_ATTRIB::PTH );
    m_Pad->SetLayerSet( PAD::PTHMask() );
    m_Pad->SetPadstackMode( PADSTACK::MODE::CUSTOM );
    m_Pad->SetShape( B_Cu, PAD_SHAPE::RECTANGLE );
    m_Pad->SetSize( B_Cu, VECTOR2I( mm( 3 ), mm( 3 ) ) );
    m_Pad->SetShape( In1_Cu, PAD_SHAPE::CUSTOM );
    m_Pad->SetAnchorPadShape( In1_Cu, PAD_SHAPE::CIRCLE );
    m_Pad->SetSize( In1_Cu, VECTOR2I( mm( 2 ), mm( 2 ) ) );
    m_Pad->AddPrimitivePoly( In1_Cu, { { 0, 0 }, { mm( 4 ), 0 }, { 0, mm( 4 ) } }, 0, true );
    m_Pad->SetShape( In3_Cu, PAD_SHAPE::OVAL );
    m_Pad->SetSize( In3_Cu, VECTOR2I( mm( 5 ), mm( 2 ) ) );

    std::unique_ptr<FOOTPRINT> library( static_cast<FOOTPRINT*>( m_Footprint.Clone() ) );

    // Loading a board must not change its copper
    m_Footprint.FixUpPadsForBoard( &m_Board );
    BOOST_CHECK( !m_Pad->Padstack().HasExplicitDefinitionForLayer( In2_Cu ) );
    BOOST_CHECK( m_Pad->GetShape( In2_Cu ) == PAD_SHAPE::RECTANGLE );

    // So a footprint placed before the fix differs from its library, once saved with every layer listed
    std::unique_ptr<FOOTPRINT> old( static_cast<FOOTPRINT*>( library->Clone() ) );
    old->Pads().front()->SetShape( In2_Cu, PAD_SHAPE::RECTANGLE );
    old->SetParent( &m_Board );
    BOOST_CHECK( old->FootprintNeedsUpdate( library.get(), BOARD_ITEM::COMPARE_FLAGS::DRC ) );
    old->SetParent( nullptr );

    m_Footprint.ExpandInnerPadstackLayers( &m_Board );

    for( PCB_LAYER_ID layer : { In2_Cu, In4_Cu } )
    {
        BOOST_TEST_CONTEXT( LSET::Name( layer ) )
        {
            BOOST_CHECK( m_Pad->GetShape( layer ) == PAD_SHAPE::CUSTOM );
            BOOST_CHECK_EQUAL( m_Pad->GetSize( layer ), VECTOR2I( mm( 2 ), mm( 2 ) ) );
            BOOST_REQUIRE_EQUAL( m_Pad->GetPrimitives( layer ).size(), 1 );
            BOOST_CHECK( m_Pad->GetPrimitives( layer )[0] != m_Pad->GetPrimitives( In1_Cu )[0] );
            BOOST_CHECK( static_cast<EDA_ITEM*>( m_Pad->GetPrimitives( layer )[0]->GetParent() ) == m_Pad );
        }
    }

    // Layers the footprint defines, outer layers and layers the board does not have stay as they are
    BOOST_CHECK( m_Pad->GetShape( In3_Cu ) == PAD_SHAPE::OVAL );
    BOOST_CHECK( m_Pad->GetShape( F_Cu ) == PAD_SHAPE::RECTANGLE );
    BOOST_CHECK( m_Pad->GetShape( B_Cu ) == PAD_SHAPE::RECTANGLE );
    BOOST_CHECK( !m_Pad->Padstack().HasExplicitDefinitionForLayer( In5_Cu ) );

    // The placed footprint still matches its library, also on the back
    BOOST_CHECK( !m_Footprint.FootprintNeedsUpdate( library.get(), BOARD_ITEM::COMPARE_FLAGS::DRC ) );
    m_Footprint.Flip( { 0, 0 }, FLIP_DIRECTION::TOP_BOTTOM );
    BOOST_CHECK( !m_Footprint.FootprintNeedsUpdate( library.get(), BOARD_ITEM::COMPARE_FLAGS::DRC ) );

    // In a footprint with its own stackup In1.Cu is just that layer
    library->SetStackupMode( FOOTPRINT_STACKUP::CUSTOM_LAYERS );
    library->ExpandInnerPadstackLayers( &m_Board );
    BOOST_CHECK( !library->Pads().front()->Padstack().HasExplicitDefinitionForLayer( In2_Cu ) );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24448
// Editing "Inner layers" of a footprint opened from a board changes the shape of all inner layers, nothing else.
BOOST_FIXTURE_TEST_CASE( CustomPadstackInnerShapeEdit, FOOTPRINT_PAD_FIXUP_FIXTURE )
{
    const VECTOR2I sizeF = m_Pad->GetSize( F_Cu );
    const VECTOR2I sizeIn1( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 2 ) );
    const VECTOR2I sizeIn2( pcbIUScale.mmToIU( 5 ), pcbIUScale.mmToIU( 3 ) );

    m_Pad->SetPadstackMode( PADSTACK::MODE::CUSTOM );
    m_Pad->SetShape( B_Cu, PAD_SHAPE::RECTANGLE );
    m_Pad->SetSize( B_Cu, sizeF );
    m_Pad->SetShape( In1_Cu, PAD_SHAPE::CUSTOM );
    m_Pad->SetAnchorPadShape( In1_Cu, PAD_SHAPE::CIRCLE );
    m_Pad->SetSize( In1_Cu, sizeIn1 );
    m_Pad->AddPrimitivePoly( In1_Cu, { { 0, 0 }, { sizeIn2.x, 0 }, { 0, sizeIn2.x } }, 0, true );
    m_Pad->SetShape( In2_Cu, PAD_SHAPE::OVAL );
    m_Pad->SetSize( In2_Cu, sizeIn2 );

    PADSTACK& padstack = m_Pad->Padstack();
    padstack.CopperLayer( In1_Cu ).clearance = 1000;
    padstack.CopperLayer( In2_Cu ).clearance = 2000;
    padstack.CopperLayer( In1_Cu ).thermal_gap = 3000;
    padstack.CopperLayer( In2_Cu ).thermal_gap = 4000;

    PAD_UTILS::CopyIn1ShapeToInnerLayers( padstack );

    BOOST_CHECK( m_Pad->GetShape( In2_Cu ) == PAD_SHAPE::CUSTOM );
    BOOST_CHECK( m_Pad->GetAnchorPadShape( In2_Cu ) == PAD_SHAPE::CIRCLE );
    BOOST_CHECK_EQUAL( m_Pad->GetSize( In2_Cu ), sizeIn1 );
    BOOST_REQUIRE_EQUAL( m_Pad->GetPrimitives( In1_Cu ).size(), 1 );
    BOOST_REQUIRE_EQUAL( m_Pad->GetPrimitives( In2_Cu ).size(), 1 );
    BOOST_CHECK( m_Pad->GetPrimitives( In2_Cu )[0] != m_Pad->GetPrimitives( In1_Cu )[0] );

    BOOST_CHECK_EQUAL( padstack.CopperLayer( In2_Cu ).clearance.value(), 2000 );
    BOOST_CHECK_EQUAL( padstack.CopperLayer( In2_Cu ).thermal_gap.value(), 4000 );

    BOOST_CHECK( m_Pad->GetShape( F_Cu ) == PAD_SHAPE::RECTANGLE );
    BOOST_CHECK_EQUAL( m_Pad->GetSize( F_Cu ), sizeF );
    BOOST_CHECK( m_Pad->GetShape( B_Cu ) == PAD_SHAPE::RECTANGLE );
    BOOST_CHECK_EQUAL( m_Pad->GetSize( B_Cu ), sizeF );
    BOOST_CHECK( !padstack.HasExplicitDefinitionForLayer( In3_Cu ) );
}


BOOST_AUTO_TEST_SUITE_END()
