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

#include <boost/test/unit_test.hpp>

#include <board.h>
#include <board_commit.h>
#include <connectivity/connectivity_data.h>
#include <footprint.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_track.h>
#include <undo_connectivity.h>
#include <undo_redo_container.h>
#include <zone.h>


// The board side of PCB_BASE_EDIT_FRAME::PutDataInPreviousState(), which needs a frame
static void applyUndoList( BOARD& aBoard, PICKED_ITEMS_LIST& aList )
{
    UNDO_CONNECTIVITY::SortNets( aList );

    UNDO_CONNECTIVITY connectivityUpdate;

    for( int ii = (int) aList.GetCount() - 1; ii >= 0; ii-- )
    {
        BOARD_ITEM* item = static_cast<BOARD_ITEM*>( aList.GetPickedItem( ii ) );

        connectivityUpdate.NoteItem( item );

        switch( aList.GetPickedItemStatus( ii ) )
        {
        case UNDO_REDO::CHANGED:
            aBoard.Remove( item, REMOVE_MODE::BULK );
            item->SwapItemData( static_cast<BOARD_ITEM*>( aList.GetPickedItemLink( ii ) ) );
            aBoard.Add( item, ADD_MODE::BULK_INSERT );
            break;

        case UNDO_REDO::NEWITEM:
            aBoard.Remove( item, REMOVE_MODE::BULK );
            aList.SetPickedItemStatus( UNDO_REDO::DELETED, ii );
            break;

        case UNDO_REDO::DELETED:
            aBoard.Add( item, ADD_MODE::BULK_APPEND );
            aList.SetPickedItemStatus( UNDO_REDO::NEWITEM, ii );
            break;

        default:
            break;
        }
    }

    aBoard.SanitizeNetcodes();
    connectivityUpdate.Update( aBoard );
    aList.ReversePickersListOrder();
}


// Regression test for a fault seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/21091
// Update PCB records a new net after the new footprint which needs it.  Undo removed the net first and
// with it the nets of the pads, so that redo brought the footprint back without nets.  The same goes for
// all other copper on a net which one command adds or removes, whatever the order in the list.
BOOST_AUTO_TEST_CASE( UndoRedoKeepsNetsOfItems )
{
    for( bool netsFirst : { false, true } )
    {
        BOOST_TEST_CONTEXT( ( netsFirst ? "nets first" : "nets last" ) )
        {
            BOARD board;

            NETINFO_ITEM* oldNet = new NETINFO_ITEM( &board, wxT( "OLD" ) );
            NETINFO_ITEM* padNet = new NETINFO_ITEM( &board, wxT( "PAD" ) );
            NETINFO_ITEM* trackNet = new NETINFO_ITEM( &board, wxT( "TRACK" ) );
            NETINFO_ITEM* zoneNet = new NETINFO_ITEM( &board, wxT( "ZONE" ) );

            board.Add( oldNet );

            auto newFootprint =
                    [&]( const VECTOR2I& aPos )
                    {
                        FOOTPRINT* footprint = new FOOTPRINT( &board );
                        PAD*       pad = new PAD( footprint );
                        pad->SetAttribute( PAD_ATTRIB::PTH );
                        pad->SetLayerSet( PAD::PTHMask() );
                        pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( pcbIUScale.mmToIU( 2 ), pcbIUScale.mmToIU( 2 ) ) );
                        footprint->Add( pad );
                        footprint->SetPosition( aPos );
                        return footprint;
                    };

            // On the board before: a track, a zone and a footprint on OLD, and a footprint to be deleted
            PCB_TRACK* track = new PCB_TRACK( &board );
            track->SetStart( VECTOR2I( pcbIUScale.mmToIU( 50 ), 0 ) );
            track->SetEnd( VECTOR2I( pcbIUScale.mmToIU( 60 ), 0 ) );
            board.Add( track );
            track->SetNet( oldNet );

            ZONE* zone = new ZONE( &board );
            zone->SetLayer( B_Cu );
            zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 50 ), pcbIUScale.mmToIU( 50 ) ), -1 );
            zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 60 ), pcbIUScale.mmToIU( 50 ) ), -1 );
            zone->AppendCorner( VECTOR2I( pcbIUScale.mmToIU( 60 ), pcbIUScale.mmToIU( 60 ) ), -1 );
            board.Add( zone );
            zone->SetNet( oldNet );

            FOOTPRINT* changed = newFootprint( VECTOR2I( pcbIUScale.mmToIU( 10 ), 0 ) );
            board.Add( changed );
            changed->Pads().front()->SetNet( oldNet );

            FOOTPRINT* deleted = newFootprint( VECTOR2I( pcbIUScale.mmToIU( 20 ), 0 ) );
            board.Add( deleted );
            deleted->Pads().front()->SetNet( oldNet );

            // One command: OLD goes, the other nets come, and all copper changes with them
            FOOTPRINT* added = newFootprint( VECTOR2I( 0, 0 ) );

            std::vector<ITEM_PICKER> items;
            std::vector<ITEM_PICKER> nets;

            for( const auto& [item, net] : std::initializer_list<std::pair<BOARD_ITEM*, NETINFO_ITEM*>>{
                         { track, trackNet }, { zone, zoneNet }, { changed, padNet } } )
            {
                ITEM_PICKER picker( nullptr, item, UNDO_REDO::CHANGED );
                picker.SetLink( BOARD_COMMIT::MakeImage( item ) );
                items.push_back( picker );

                if( item == changed )
                    changed->Pads().front()->SetNet( net );
                else
                    static_cast<BOARD_CONNECTED_ITEM*>( item )->SetNet( net );
            }

            board.Add( added );
            added->Pads().front()->SetNet( padNet );
            items.push_back( ITEM_PICKER( nullptr, added, UNDO_REDO::NEWITEM ) );

            board.Remove( deleted );
            items.push_back( ITEM_PICKER( nullptr, deleted, UNDO_REDO::DELETED ) );

            for( NETINFO_ITEM* net : { padNet, trackNet, zoneNet } )
            {
                board.Add( net );
                nets.push_back( ITEM_PICKER( nullptr, net, UNDO_REDO::NEWITEM ) );
            }

            board.Remove( oldNet );
            nets.push_back( ITEM_PICKER( nullptr, oldNet, UNDO_REDO::DELETED ) );

            board.BuildConnectivity();

            PICKED_ITEMS_LIST list;

            for( const std::vector<ITEM_PICKER>& pickers : { netsFirst ? nets : items, netsFirst ? items : nets } )
            {
                for( const ITEM_PICKER& picker : pickers )
                    list.PushItem( picker );
            }

            auto check =
                    [&]( const BOARD_CONNECTED_ITEM* aItem, const wxString& aNetname )
                    {
                        BOOST_CHECK_EQUAL( aItem->GetNetname(), aNetname );
                        BOOST_CHECK( aItem->GetNet() == board.FindNet( aNetname ) );
                    };

            for( int round = 1; round <= 2; ++round )
            {
                BOOST_TEST_CONTEXT( "undo " << round )
                {
                    applyUndoList( board, list );
                    BOOST_CHECK_EQUAL( board.GetNetCount(), 2u );
                    BOOST_CHECK_EQUAL( board.Footprints().size(), 2u );
                    check( track, wxT( "OLD" ) );
                    check( zone, wxT( "OLD" ) );
                    check( changed->Pads().front(), wxT( "OLD" ) );
                    check( deleted->Pads().front(), wxT( "OLD" ) );
                    BOOST_CHECK_EQUAL( board.GetConnectivity()->GetPadCount( oldNet->GetNetCode() ), 2u );
                }

                BOOST_TEST_CONTEXT( "redo " << round )
                {
                    applyUndoList( board, list );
                    BOOST_CHECK_EQUAL( board.GetNetCount(), 4u );
                    BOOST_CHECK_EQUAL( board.Footprints().size(), 2u );
                    check( track, wxT( "TRACK" ) );
                    check( zone, wxT( "ZONE" ) );
                    check( changed->Pads().front(), wxT( "PAD" ) );
                    check( added->Pads().front(), wxT( "PAD" ) );
                    BOOST_CHECK_EQUAL( board.GetConnectivity()->GetPadCount( padNet->GetNetCode() ), 2u );
                }
            }

            list.ClearListAndDeleteItems( []( EDA_ITEM* aItem ) { delete aItem; } );
        }
    }
}
