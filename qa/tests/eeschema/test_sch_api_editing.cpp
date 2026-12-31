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

/// Schematic edits through the API: junctions, moving and dragging, orientations.
/// qa/schedit/test_schedit.py does the same and more on whole projects.

#include <map>
#include <memory>
#include <random>

#include <boost/test/unit_test.hpp>

#include <api/api_handler_sch.h>
#include <api/api_sch_utils.h>
#include <api/api_utils.h>
#include <api/headless_sch_context.h>
#include <api/schematic/schematic_editing.pb.h>
#include <schematic_utils/schematic_file_util.h>
#include <settings/settings_manager.h>

#include <sch_junction.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_symbol.h>
#include <sch_wire_router.h>
#include <schematic.h>
#include <trigo.h>

namespace sch = kiapi::schematic::commands;


namespace
{

struct API_EDITING_FIXTURE
{
    void Load( const wxString& aRelPath )
    {
        KI_TEST::LoadSchematic( m_settingsManager, aRelPath, m_schematic );
        m_slot = m_schematic.get();
        m_context = std::make_shared<HEADLESS_SCH_CONTEXT>( &m_slot, &m_settingsManager.Prj() );
        m_handler = std::make_unique<API_HANDLER_SCH>( m_context );
        m_schematic->RebuildConnectivity();
    }

    template <typename RESPONSE, typename REQUEST>
    HANDLER_RESULT<RESPONSE> Send( REQUEST aRequest )
    {
        types::DocumentSpecifier* document = aRequest.mutable_header()->mutable_document();
        document->set_type( types::DocumentType::DOCTYPE_SCHEMATIC );
        PackProject( *document->mutable_project(), m_schematic->Project() );

        ApiRequest request;
        request.mutable_header()->set_client_name( "kicad.qa" );
        BOOST_REQUIRE( request.mutable_message()->PackFrom( aRequest ) );

        API_RESULT result = m_handler->Handle( request );

        if( !result )
            return tl::unexpected( result.error() );

        RESPONSE response;
        result->message().UnpackTo( &response );
        return response;
    }

    HANDLER_RESULT<sch::MoveItemsResponse> Move( const SCH_ITEM* aItem, const VECTOR2I& aOffset )
    {
        sch::MoveItems request;
        request.add_items()->set_value( aItem->m_Uuid.AsStdString() );
        PackVector2( *request.mutable_offset(), aOffset, schIUScale );
        return Send<sch::MoveItemsResponse>( request );
    }

    SCH_SCREEN* Screen() { return m_schematic->RootScreen(); }

    std::vector<SCH_SYMBOL*> Symbols()
    {
        std::vector<SCH_SYMBOL*> symbols;

        for( SCH_ITEM* item : Screen()->Items().OfType( SCH_SYMBOL_T ) )
            symbols.push_back( static_cast<SCH_SYMBOL*>( item ) );

        return symbols;
    }

    std::map<std::pair<wxString, wxString>, wxString> Nets()
    {
        std::map<std::pair<wxString, wxString>, wxString> nets;

        m_schematic->RebuildConnectivity();

        for( const SCH_SHEET_PATH& path : m_schematic->Hierarchy() )
        {
            for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
            {
                for( const SCH_PIN* pin : static_cast<SCH_SYMBOL*>( item )->GetPins( &path ) )
                {
                    nets[{ path.PathHumanReadable(), pin->m_Uuid.AsString() }] =
                            pin->GetConnectionName( &path ).value_or( wxS( "" ) );
                }
            }
        }

        return nets;
    }

    int JunctionsAt( const VECTOR2I& aPoint )
    {
        int count = 0;

        for( SCH_ITEM* item : Screen()->Items().OfType( SCH_JUNCTION_T ) )
            count += item->GetPosition() == aPoint;

        return count;
    }

    SETTINGS_MANAGER                      m_settingsManager;
    std::unique_ptr<SCHEMATIC>            m_schematic;
    SCHEMATIC*                            m_slot = nullptr;
    std::shared_ptr<HEADLESS_SCH_CONTEXT> m_context;
    std::unique_ptr<API_HANDLER_SCH>      m_handler;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( ApiSchEditing, API_EDITING_FIXTURE )


BOOST_AUTO_TEST_CASE( JunctionsComeAndGoWithCommit )
{
    Load( wxS( "issue12505" ) );

    // Off the sheet, where nothing else is
    const int      mm = schIUScale.mmToIU( 1.27 );
    const VECTOR2I start( 1000 * mm, 1000 * mm );
    const VECTOR2I tee = start + VECTOR2I( 4 * mm, 0 );

    commands::CreateItems create;
    SCH_LINE              bar( start, LAYER_WIRE );
    SCH_LINE              stub( tee, LAYER_WIRE );
    bar.SetEndPoint( start + VECTOR2I( 8 * mm, 0 ) );
    stub.SetEndPoint( tee + VECTOR2I( 0, 4 * mm ) );
    bar.Serialize( *create.add_items() );
    stub.Serialize( *create.add_items() );

    BOOST_REQUIRE( Send<commands::CreateItemsResponse>( create ) );
    BOOST_CHECK_EQUAL( JunctionsAt( tee ), 1 );

    commands::DeleteItems remove;
    remove.add_item_ids()->set_value( stub.m_Uuid.AsStdString() );

    BOOST_REQUIRE( Send<commands::DeleteItemsResponse>( remove ) );
    BOOST_CHECK_EQUAL( JunctionsAt( tee ), 0 );
}


BOOST_AUTO_TEST_CASE( DragKeepsNets )
{
    for( const wxString file : { wxS( "issue12505" ), wxS( "issue13212" ), wxS( "issue13431" ) } )
    {
        BOOST_TEST_CONTEXT( file )
        {
            Load( file );

            const auto nets = Nets();
            int        dragged = 0;

            for( SCH_SYMBOL* symbol : Symbols() )
            {
                const VECTOR2I offset( schIUScale.mmToIU( 2.54 ), schIUScale.mmToIU( -2.54 ) );
                const VECTOR2I expected = symbol->GetPosition() + offset;

                HANDLER_RESULT<sch::MoveItemsResponse> response = Move( symbol, offset );
                BOOST_REQUIRE( response );

                if( response->status() == sch::MS_OK )
                {
                    BOOST_CHECK( symbol->GetPosition() == expected );
                    BOOST_CHECK_EQUAL( response->net_changes_size(), 0 );
                    dragged++;
                }

                BOOST_CHECK( Nets() == nets );
            }

            BOOST_CHECK_GT( dragged, 0 );
        }
    }
}


BOOST_AUTO_TEST_CASE( LabelIsDraggedOffCorner )
{
    Load( wxS( "issue12505" ) );

    // Off the sheet, where nothing else is
    const int      mm = schIUScale.mmToIU( 1.27 );
    const VECTOR2I left( 1000 * mm, 1000 * mm );
    const VECTOR2I corner = left + VECTOR2I( 8 * mm, 0 );
    const VECTOR2I below = corner + VECTOR2I( 0, 8 * mm );
    const VECTOR2I offset( 4 * mm, -4 * mm );

    commands::CreateItems create;
    SCH_LINE              first( left, LAYER_WIRE );
    SCH_LINE              second( corner, LAYER_WIRE );
    SCH_LABEL             label( corner, wxS( "CORNER" ) );
    first.SetEndPoint( corner );
    second.SetEndPoint( below );
    first.Serialize( *create.add_items() );
    second.Serialize( *create.add_items() );
    label.Serialize( *create.add_items() );

    BOOST_REQUIRE( Send<commands::CreateItemsResponse>( create ) );

    HANDLER_RESULT<sch::MoveItemsResponse> response = Move( &label, offset );
    BOOST_REQUIRE( response );
    BOOST_CHECK_EQUAL( response->status(), sch::MS_OK );
    BOOST_CHECK_EQUAL( response->net_changes_size(), 0 );
    BOOST_CHECK_EQUAL( JunctionsAt( corner ), 1 );

    m_schematic->RebuildConnectivity();

    SCH_SHEET_PATH root = m_schematic->Hierarchy()[0];
    SCH_ITEM*      movedLabel = m_schematic->ResolveItem( label.m_Uuid, nullptr, true );
    SCH_LINE*      firstWire = dynamic_cast<SCH_LINE*>( m_schematic->ResolveItem( first.m_Uuid, nullptr, true ) );
    SCH_LINE*      secondWire = dynamic_cast<SCH_LINE*>( m_schematic->ResolveItem( second.m_Uuid, nullptr, true ) );

    BOOST_REQUIRE( movedLabel && firstWire && secondWire );
    BOOST_CHECK( movedLabel->GetPosition() == corner + offset );
    BOOST_CHECK( firstWire->GetStartPoint() == left && firstWire->GetEndPoint() == corner );
    BOOST_CHECK( secondWire->GetStartPoint() == corner && secondWire->GetEndPoint() == below );

    const wxString net = movedLabel->GetConnectionName( &root ).value_or( wxS( "" ) );
    BOOST_CHECK( net.EndsWith( wxS( "CORNER" ) ) );

    for( SCH_LINE* wire : { firstWire, secondWire } )
        BOOST_CHECK_EQUAL( wire->GetConnectionName( &root ).value_or( wxS( "" ) ), net );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/16364 through the API: the bend that a drag adds to a
// wire goes where it touches no other net, as in the editor, and the drag is not refused for it
BOOST_AUTO_TEST_CASE( DragBendsKeepOffOtherNets )
{
    const int mm = schIUScale.mmToIU( 1.27 );

    // Wherever the wire of the other net is, some place is free
    for( int x = 1; x < 12; ++x )
    {
        BOOST_TEST_CONTEXT( "other net at " << x )
        {
            Load( wxS( "issue12505" ) );

            // Off the sheet, where nothing else is
            const VECTOR2I origin( 1000 * mm, 1000 * mm );

            commands::CreateItems create;
            SCH_LINE              wire( origin, LAYER_WIRE );
            SCH_LABEL             start( origin, wxS( "A" ) );
            SCH_LABEL             end( origin + VECTOR2I( 8 * mm, 0 ), wxS( "END" ) );
            SCH_LINE              other( origin + VECTOR2I( x * mm, -1 * mm ), LAYER_WIRE );
            SCH_LABEL             otherLabel( origin + VECTOR2I( x * mm, -8 * mm ), wxS( "B" ) );
            wire.SetEndPoint( origin + VECTOR2I( 8 * mm, 0 ) );
            other.SetEndPoint( origin + VECTOR2I( x * mm, -8 * mm ) );

            for( SCH_ITEM* item : std::initializer_list<SCH_ITEM*>{ &wire, &start, &end, &other, &otherLabel } )
                item->Serialize( *create.add_items() );

            BOOST_REQUIRE( Send<commands::CreateItemsResponse>( create ) );

            HANDLER_RESULT<sch::MoveItemsResponse> response = Move( &end, VECTOR2I( 4 * mm, -4 * mm ) );
            BOOST_REQUIRE( response );
            BOOST_CHECK_EQUAL( response->status(), sch::MS_OK );
            BOOST_CHECK_EQUAL( response->net_changes_size(), 0 );

            m_schematic->RebuildConnectivity();

            SCH_SHEET_PATH root = m_schematic->Hierarchy()[0];
            SCH_ITEM*      a = m_schematic->ResolveItem( start.m_Uuid, nullptr, true );
            SCH_ITEM*      b = m_schematic->ResolveItem( otherLabel.m_Uuid, nullptr, true );
            SCH_ITEM*      moved = m_schematic->ResolveItem( end.m_Uuid, nullptr, true );

            BOOST_REQUIRE( a && b && moved );
            BOOST_CHECK( moved->GetPosition() == origin + VECTOR2I( 12 * mm, -4 * mm ) );
            BOOST_CHECK( a->GetConnectionName( &root ) != b->GetConnectionName( &root ) );
            BOOST_CHECK( a->GetConnectionName( &root ) == moved->GetConnectionName( &root ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( RefusedMoveChangesNothing )
{
    Load( wxS( "issue12505" ) );

    const auto   nets = Nets();
    const size_t count = Screen()->Items().size();

    BOOST_CHECK( !Send<sch::MoveItemsResponse>(
            [&]
            {
                sch::MoveItems request;
                request.add_items()->set_value( KIID().AsStdString() );
                return request;
            }() ) );

    // Onto the pin of another symbol, which is in another net
    SCH_SHEET_PATH root = m_schematic->Hierarchy()[0];
    bool           refused = false;

    for( SCH_SYMBOL* symbol : Symbols() )
    {
        SCH_PIN* pin = symbol->GetPins( &root ).front();

        for( SCH_SYMBOL* other : Symbols() )
        {
            SCH_PIN* target = other->GetPins( &root ).front();

            if( refused || other == symbol || pin->GetConnectionName( &root ) == target->GetConnectionName( &root ) )
                continue;

            const VECTOR2I position = symbol->GetPosition();
            auto           response = Move( symbol, target->GetPosition() - pin->GetPosition() );

            BOOST_REQUIRE( response );
            BOOST_CHECK_EQUAL( response->status(), sch::MS_NETS_WOULD_CHANGE );
            BOOST_CHECK_GT( response->net_changes_size(), 0 );
            BOOST_CHECK( symbol->GetPosition() == position );
            refused = true;
        }
    }

    BOOST_CHECK( refused );
    BOOST_CHECK( Nets() == nets );
    BOOST_CHECK_EQUAL( Screen()->Items().size(), count );
}


BOOST_AUTO_TEST_CASE( RoutedWiresJoinNothingElse )
{
    Load( wxS( "issue12505" ) );

    // Off the sheet, where nothing else is
    const int            grid = schIUScale.mmToIU( 1.27 );
    const VECTOR2I       origin( 1000 * grid, 1000 * grid );
    const SCH_SHEET_PATH root = m_schematic->Hierarchy()[0];

    auto at =
            [&]( int aX, int aY )
            {
                return origin + VECTOR2I( aX * grid, aY * grid );
            };

    auto addWire =
            [&]( const VECTOR2I& aStart, const VECTOR2I& aEnd )
            {
                SCH_LINE* wire = new SCH_LINE( aStart, LAYER_WIRE );
                wire->SetEndPoint( aEnd );
                Screen()->Append( wire );
            };

    // One to be crossed, and one that ends on the straight way
    addWire( at( 10, -6 ), at( 10, 6 ) );
    addWire( at( 20, 0 ), at( 20, 6 ) );

    SCH_WIRE_ROUTER        router( *Screen(), root, grid );
    SCH_WIRE_ROUTER::ROUTE route = router.Route( at( 0, 0 ), at( 15, 0 ) );

    BOOST_CHECK( route.points == std::vector<VECTOR2I>( { at( 0, 0 ), at( 15, 0 ) } ) );
    BOOST_CHECK_EQUAL( route.crossings, 1 );

    route = router.Route( at( 0, 0 ), at( 30, 0 ) );
    BOOST_REQUIRE_EQUAL( route.points.size(), 4 );

    for( size_t ii = 1; ii < route.points.size(); ++ii )
        BOOST_CHECK( !IsPointOnSegment( route.points[ii - 1], route.points[ii], at( 20, 0 ) ) );

    // On the net's own wire a wire may end anywhere
    route = router.Route( at( 0, 0 ), at( 10, 6 ) );
    BOOST_CHECK( route.points == std::vector<VECTOR2I>( { at( 0, 0 ), at( 10, 0 ) } ) );
    BOOST_CHECK( router.Route( at( 10, -6 ), at( 10, 6 ) ).points.empty() );

    // Together, in any order
    std::vector<std::pair<VECTOR2I, VECTOR2I>> ends = { { at( 0, 20 ), at( 20, 30 ) },
                                                        { at( 0, 22 ), at( 20, 26 ) },
                                                        { at( 0, 24 ), at( 20, 22 ) } };
    const auto                                 forth = router.RouteAll( ends );
    std::ranges::reverse( ends );
    const auto back = router.RouteAll( ends );

    for( size_t ii = 0; ii < ends.size(); ++ii )
    {
        BOOST_CHECK( !forth[ii].points.empty() );
        BOOST_CHECK( forth[ii].points == back[ends.size() - 1 - ii].points );
    }

    // The first line of the grid beyond the area in which it looks: nothing goes there, as nobody sees what is on it
    for( int y = 112; y < 128; ++y )
        addWire( at( -23, y ), at( 60, y ) );

    addWire( at( -24, 116 ), at( -24, 124 ) );
    route = SCH_WIRE_ROUTER( *Screen(), root, grid ).Route( at( 0, 100 ), at( 0, 140 ) );
    BOOST_CHECK( route.points.empty() );
    BOOST_CHECK( !route.problem.empty() );

    // Labels are better
    route = router.Route( at( 0, 0 ), at( 0, 300 ) );
    BOOST_CHECK( route.points.empty() );
    BOOST_CHECK( !route.problem.empty() );
}


// One that was connected by the wires of others lost them when these were drawn again, and passed for connected
BOOST_AUTO_TEST_CASE( RoutedWiresConnectAllPairs )
{
    Load( wxS( "issue12505" ) );

    const int             grid = schIUScale.mmToIU( 1.27 );
    const VECTOR2I        origin( 1000 * grid, 1000 * grid );
    const SCH_WIRE_ROUTER router( *Screen(), m_schematic->Hierarchy()[0], grid );
    std::mt19937          random( 1 );
    int                   apart = 0;

    for( int round = 0; round < 300; ++round )
    {
        std::vector<VECTOR2I>                      points;
        std::vector<std::pair<VECTOR2I, VECTOR2I>> ends;

        for( int ii = 0; ii < 5; ++ii )
            points.push_back( origin + VECTOR2I( random() % 24, random() % 24 ) * grid );

        for( int ii = 0; ii < 4; ++ii )
            ends.emplace_back( points[random() % 5], points[random() % 5] );

        const auto       routes = router.RouteAll( ends );
        std::vector<SEG> wires;

        for( const SCH_WIRE_ROUTER::ROUTE& route : routes )
        {
            for( size_t ii = 1; ii < route.points.size(); ++ii )
                wires.emplace_back( route.points[ii - 1], route.points[ii] );
        }

        auto isOn =
                []( const SEG& aWire, const VECTOR2I& aPoint )
                {
                    return IsPointOnSegment( aWire.A, aWire.B, aPoint );
                };

        for( size_t ii = 0; ii < ends.size(); ++ii )
        {
            std::vector<SEG> reached = { SEG( ends[ii].first, ends[ii].first ) };
            std::vector<SEG> left = wires;

            for( size_t jj = 0; jj < reached.size(); ++jj )
            {
                const SEG from = reached[jj];

                std::erase_if( left,
                               [&]( const SEG& aWire )
                               {
                                   if( !isOn( aWire, from.A ) && !isOn( aWire, from.B ) && !isOn( from, aWire.A )
                                       && !isOn( from, aWire.B ) )
                                   {
                                       return false;
                                   }

                                   reached.push_back( aWire );
                                   return true;
                               } );
            }

            if( routes[ii].problem.empty()
                && std::ranges::none_of( reached,
                                         [&]( const SEG& aWire )
                                         {
                                             return isOn( aWire, ends[ii].second );
                                         } ) )
            {
                ++apart;
            }
        }
    }

    BOOST_CHECK_EQUAL( apart, 0 );
}


// A symbol at 180 degrees and mirrored came back unturned, with its pins elsewhere than drawn
BOOST_AUTO_TEST_CASE( OrientationsRoundTrip )
{
    Load( wxS( "issue12505" ) );

    SCH_SHEET_PATH root = m_schematic->Hierarchy()[0];
    SCH_SYMBOL*    symbol = Symbols().front();

    for( int angle : { SYM_ORIENT_0, SYM_ORIENT_90, SYM_ORIENT_180, SYM_ORIENT_270 } )
    {
        for( int mirror : { 0, (int) SYM_MIRROR_X, (int) SYM_MIRROR_Y } )
        {
            BOOST_TEST_CONTEXT( angle << " " << mirror )
            {
                SCH_SYMBOL original( *symbol );
                original.SetOrientation( angle );

                if( mirror )
                    original.SetOrientation( mirror );

                schematic::types::SchematicSymbolInstance message;
                BOOST_REQUIRE( PackSymbol( &message, &original, root, m_schematic.get() ) );

                std::unique_ptr<EDA_ITEM> read = CreateItemForType( SCH_SYMBOL_T, Screen() );
                SCH_SYMBOL*               copy = static_cast<SCH_SYMBOL*>( read.get() );
                BOOST_REQUIRE( UnpackSymbol( copy, message ) );
                BOOST_CHECK( copy->GetTransform() == original.GetTransform() );
                BOOST_REQUIRE_EQUAL( copy->GetRawPins().size(), original.GetRawPins().size() );

                for( const std::unique_ptr<SCH_PIN>& pin : original.GetRawPins() )
                {
                    const SCH_PIN* same = copy->GetPin( pin->GetNumber() );
                    BOOST_REQUIRE( same );
                    BOOST_CHECK( same->GetPosition() == pin->GetPosition() );
                }
            }
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
