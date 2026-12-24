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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <boost/test/unit_test.hpp>

#include <functional>

#include <api/api_item_diff.h>
#include <api/board/board_types.pb.h>
#include <api/schematic/schematic_types.pb.h>
#include <kiid.h>

using namespace kiapi::common;
using namespace kiapi::board::types;
using namespace kiapi::schematic::types;


namespace
{

const std::string ID_A = "aaaaaaaa-0000-4000-8000-000000000001";
const std::string ID_B = "bbbbbbbb-0000-4000-8000-000000000002";


FootprintInstance footprint()
{
    FootprintInstance fp;
    fp.mutable_id()->set_value( KIID().AsStdString() );
    fp.mutable_position()->set_x_nm( 12700000 );
    fp.mutable_parent()->set_value( KIID().AsStdString() );
    fp.mutable_reference_field()->mutable_text()->mutable_text()->set_text( "R1" );

    for( const auto& [id, number] : { std::pair( ID_A, "1" ), std::pair( ID_B, "2" ) } )
    {
        Pad pad;
        pad.mutable_id()->set_value( id );
        pad.set_number( number );
        pad.mutable_net()->set_name( "GND" );
        fp.mutable_definition()->add_items()->PackFrom( pad );
    }

    return fp;
}


SchematicSymbolInstance symbol()
{
    SchematicSymbolInstance sym;
    sym.mutable_id()->set_value( ID_A );

    for( int y : { 1, 2, 3 } )
    {
        SchematicPin pin;
        pin.mutable_id()->set_value( KIID().AsStdString() );
        pin.set_number( y == 3 ? "1" : "2" );
        pin.mutable_position()->set_y_nm( y );
        sym.mutable_definition()->add_items()->mutable_item()->PackFrom( pin );
    }

    return sym;
}


/// Changes the aIndex-th item of a definition
template <typename T>
void changeItem( google::protobuf::Any& aAny, const std::function<void( T& )>& aChange )
{
    T item;
    BOOST_REQUIRE( aAny.UnpackTo( &item ) );
    aChange( item );
    aAny.PackFrom( item );
}


void check( const std::vector<commands::FieldChange>& aChanges, const std::vector<std::vector<std::string>>& aExpected )
{
    BOOST_REQUIRE_EQUAL( aChanges.size(), aExpected.size() );

    for( size_t ii = 0; ii < aChanges.size(); ++ii )
    {
        BOOST_CHECK_EQUAL( aChanges[ii].field(), aExpected[ii][0] );
        BOOST_CHECK_EQUAL( aChanges[ii].as_read(), aExpected[ii][1] );
        BOOST_CHECK_EQUAL( aChanges[ii].now(), aExpected[ii][2] );
    }
}

} // namespace


BOOST_AUTO_TEST_SUITE( ApiItemDiff )


BOOST_AUTO_TEST_CASE( NewParentAndOrderDontCount )
{
    const FootprintInstance before = footprint();
    FootprintInstance       now = before;

    now.mutable_parent()->set_value( KIID().AsStdString() );
    now.mutable_definition()->mutable_items()->SwapElements( 0, 1 );

    check( DiffItems( before, now ), {} );
}


BOOST_AUTO_TEST_CASE( FieldsAreNamed )
{
    const FootprintInstance before = footprint();
    FootprintInstance       now = before;

    changeItem<Pad>( *now.mutable_definition()->mutable_items( 1 ),
                     []( Pad& aPad )
                     {
                         aPad.mutable_net()->set_name( "VCC" );
                     } );
    now.mutable_position()->set_x_nm( 25400000 );
    now.mutable_position()->set_y_nm( -1 );

    check( DiffItems( before, now ), { { "position", "12.7, 0 mm", "25.4, -1e-06 mm" },
                                       { "definition.items[Pad 2].net.name", "GND", "VCC" } } );
    BOOST_CHECK_EQUAL( DescribeItem( before ), "Footprint R1" );
}


BOOST_AUTO_TEST_CASE( WholeElementIsOneDifference )
{
    const FootprintInstance before = footprint();
    FootprintInstance       now = before;

    now.mutable_definition()->mutable_items()->RemoveLast();

    check( DiffItems( before, now ), { { "definition.items[Pad 2]", "Pad 2", "" } } );
    check( DiffItems( now, before ), { { "definition.items[Pad 2]", "", "Pad 2" } } );
}


BOOST_AUTO_TEST_CASE( DefinitionOfSymbolHasNewIds )
{
    const SchematicSymbolInstance before = symbol();
    SchematicSymbolInstance       now = before;
    auto&                         items = *now.mutable_definition()->mutable_items();

    for( SchematicSymbolChild& child : items )
    {
        changeItem<SchematicPin>( *child.mutable_item(),
                                  []( SchematicPin& aPin )
                                  {
                                      aPin.mutable_id()->set_value( KIID().AsStdString() );
                                  } );
    }

    items.SwapElements( 0, 2 );
    items.SwapElements( 0, 1 );
    check( DiffItems( before, now ), {} );

    now.mutable_id()->set_value( ID_B );
    check( DiffItems( before, now ), { { "id", ID_A, ID_B } } );

    now = before;
    changeItem<SchematicPin>( *now.mutable_definition()->mutable_items( 2 )->mutable_item(),
                              []( SchematicPin& aPin )
                              {
                                  aPin.set_name( "K" );
                              } );
    check( DiffItems( before, now ), { { "definition.items[Pin 1].name", "", "K" } } );
}


BOOST_AUTO_TEST_CASE( FillsDontCount )
{
    Zone before;
    before.mutable_id()->set_value( ID_A );
    before.set_name( "A" );

    Zone now = before;
    now.set_filled( true );
    now.add_filled_polygons()->set_layer( BoardLayer::BL_F_Cu );
    check( DiffItems( before, now ), {} );

    now.set_priority( 1 );
    check( DiffItems( before, now ), { { "priority", "", "1" } } );
}


BOOST_AUTO_TEST_CASE( ShapesOfCustomPadsHaveNewIds )
{
    auto pad =
            []( int aRadius )
            {
                Pad pad;
                pad.mutable_id()->set_value( ID_A );
                BoardGraphicShape* shape = pad.mutable_pad_stack()->add_copper_layers()->add_custom_shapes();
                shape->mutable_id()->set_value( KIID().AsStdString() );
                shape->mutable_shape()->mutable_circle()->mutable_radius_point()->set_x_nm( aRadius );
                return pad;
            };

    BOOST_CHECK( DiffItems( pad( 1 ), pad( 1 ) ).empty() );
    BOOST_CHECK_EQUAL( DiffItems( pad( 1 ), pad( 2 ) ).size(), 1 );
}


BOOST_AUTO_TEST_CASE( MembersOfGroups )
{
    kiapi::board::types::Group before;
    before.mutable_id()->set_value( KIID().AsStdString() );
    before.add_items()->set_value( ID_A );
    before.add_items()->set_value( ID_B );

    kiapi::board::types::Group now = before;
    now.mutable_items()->SwapElements( 0, 1 );
    check( DiffItems( before, now ), {} );

    now.mutable_items()->RemoveLast();
    check( DiffItems( before, now ), { { "items[" + ID_A + "]", ID_A, "" } } );
}


BOOST_AUTO_TEST_CASE( OtherTypeWithTheSameId )
{
    Track before;
    Arc   now;
    before.mutable_id()->set_value( ID_A );
    now.mutable_id()->set_value( ID_A );

    check( DiffItems( before, now ), { { "type", "Track", "Arc" } } );
}


BOOST_AUTO_TEST_CASE( LongTextsAreCutWhereTheyDiffer )
{
    BoardText before;
    before.mutable_text()->set_text( std::string( 100, 'a' ) + "\xC3\xA4" + std::string( 200, 'b' ) );

    BoardText now = before;
    now.mutable_text()->set_text( std::string( 100, 'a' ) + "\xC3\xB6" + std::string( 200, 'b' ) );

    std::vector<commands::FieldChange> changes = DiffItems( before, now );
    BOOST_REQUIRE_EQUAL( changes.size(), 1 );

    // They differ in the second byte of a character, of which the first is among the 20 before it
    BOOST_CHECK_EQUAL( changes[0].as_read().substr( 0, 25 ), "..." + std::string( 19, 'a' ) + "\xC3\xA4" + "b" );
    BOOST_CHECK_LT( changes[0].now().size(), 100 );
}


BOOST_AUTO_TEST_SUITE_END()
