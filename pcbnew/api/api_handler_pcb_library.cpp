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

// The request that brings footprints up to the version in their libraries

#include <api/api_handler_pcb.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>

#include <fmt.h>
#include <fmt/ranges.h>
#include <wx/arrstr.h>

#include <api/api_utils.h>
#include <board.h>
#include <board_commit.h>
#include <connectivity/connectivity_data.h>
#include <core/kicad_algo.h>
#include <footprint.h>
#include <footprint_library_adapter.h>
#include <ki_exception.h>
#include <netlist_reader/pcb_netlist_utils.h>
#include <pad.h>
#include <pcb_field.h>
#include <pcb_shape.h>
#include <pcb_text.h>
#include <pcb_track.h>
#include <pcbnew_settings.h>
#include <project_pcb.h>
#include <reporter.h>
#include <settings/settings_manager.h>

using namespace kiapi::common::commands;
using namespace kiapi::board::commands;


/// The lines that a comparison reports
static void addLines( google::protobuf::RepeatedPtrField<std::string>* aLines, const WX_STRING_REPORTER& aReporter )
{
    for( const wxString& line : wxSplit( aReporter.GetMessages(), '\n', '\0' ) )
    {
        if( !line.IsEmpty() )
            *aLines->Add() = line.utf8_string();
    }
}


static std::string inMillimetres( const VECTOR2I& aPosition )
{
    return fmt::format( "{:g},{:g}", pcbIUScale.IUTomm( aPosition.x ), pcbIUScale.IUTomm( aPosition.y ) );
}


/// aNew has taken over the IDs of the pads that it has in common with aOld
static void comparePads( const FOOTPRINT& aOld, const FOOTPRINT& aNew, FootprintUpdateResult& aResult )
{
    std::map<KIID, const PAD*> old;

    // Openings in mask or paste have no number, and which of them is which is anybody's guess
    auto isOne =
            []( const PAD* aPad )
            {
                return aPad->IsOnCopperLayer() || !aPad->GetNumber().IsEmpty();
            };

    for( const PAD* pad : aOld.Pads() )
        old[pad->m_Uuid] = pad;

    auto add =
            [&]( PinChangeKind aKind, const PAD* aPad, const std::string& aDescription )
            {
                PinChange* change = aResult.add_pads();
                change->set_kind( aKind );
                change->set_number( aPad->GetNumber().utf8_string() );
                change->set_description( aDescription );
                return change;
            };

    for( const PAD* pad : aNew.Pads() )
    {
        if( !isOne( pad ) )
            continue;

        auto it = old.find( pad->m_Uuid );

        if( it == old.end() )
        {
            add( PCHK_ADDED, pad, "at " + inMillimetres( pad->GetPosition() ) )->set_new_net( pad->GetNetname().utf8_string() );
            continue;
        }

        const PAD*               before = it->second;
        const VECTOR2I           offset = pad->GetPosition() - before->GetPosition();
        const bool               moved = offset.EuclideanNorm() > pcbIUScale.mmToIU( 0.001 );
        std::vector<std::string> words;

        if( moved )
        {
            words.push_back( fmt::format( "at {} -> {}", inMillimetres( before->GetPosition() ),
                                          inMillimetres( pad->GetPosition() ) ) );
        }

        if( pad->GetNumber() != before->GetNumber() )
        {
            words.push_back( fmt::format( "number {} -> {}", before->GetNumber().utf8_string(),
                                          pad->GetNumber().utf8_string() ) );
        }

        // What else is different about it the comparison of the footprints tells
        if( !words.empty() )
        {
            PinChange* change = add( moved ? PCHK_MOVED : PCHK_CHANGED, pad, fmt::format( "{}", fmt::join( words, ", " ) ) );
            change->set_old_net( before->GetNetname().utf8_string() );
            change->set_new_net( pad->GetNetname().utf8_string() );
        }

        old.erase( it );
    }

    for( const PAD* pad : aOld.Pads() )
    {
        if( isOne( pad ) && old.contains( pad->m_Uuid ) )
        {
            PinChange* change = add( PCHK_REMOVED, pad, "at " + inMillimetres( pad->GetPosition() ) );
            change->set_old_net( pad->GetNetname().utf8_string() );
        }
    }
}


/// Texts and 3D models, which FOOTPRINT::FootprintNeedsUpdate() leaves out
static void compareTextsAndModels( const FOOTPRINT& aOld, const FOOTPRINT& aNew, FootprintUpdateResult& aResult )
{
    // Fields go by their names: one that the library doesn't have gets another ID
    auto textsOf =
            []( const FOOTPRINT& aFootprint )
            {
                std::map<std::pair<bool, wxString>, const PCB_TEXT*> texts;

                for( const PCB_FIELD* field : aFootprint.GetFields() )
                    texts[{ true, field->GetName() }] = field;

                for( const BOARD_ITEM* item : aFootprint.GraphicalItems() )
                {
                    if( item->Type() == PCB_TEXT_T )
                        texts[{ false, item->m_Uuid.AsString() }] = static_cast<const PCB_TEXT*>( item );
                }

                return texts;
            };

    auto nameOf =
            []( const PCB_TEXT* aText )
            {
                if( const PCB_FIELD* field = dynamic_cast<const PCB_FIELD*>( aText ) )
                    return fmt::format( "Field '{}'", field->GetName().utf8_string() );

                return fmt::format( "Text '{}'", aText->GetText().utf8_string() );
            };

    const auto before = textsOf( aOld );
    const auto after = textsOf( aNew );

    for( const auto& [key, text] : before )
    {
        auto it = after.find( key );

        if( it == after.end() )
        {
            aResult.add_differences( nameOf( text ) + " removed." );
            continue;
        }

        const PCB_TEXT* now = it->second;

        if( now->GetText() != text->GetText() )
            aResult.add_differences( fmt::format( "{}: now '{}'.", nameOf( text ), now->GetText().utf8_string() ) );

        // With the footprint it may have moved
        if( now->GetFPRelativePosition() != text->GetFPRelativePosition() && !aResult.shifted() )
            aResult.add_differences( nameOf( text ) + " moved." );

        if( now->GetLayer() != text->GetLayer() || now->IsVisible() != text->IsVisible()
            || !( now->GetAttributes() == text->GetAttributes() ) )
        {
            aResult.add_differences( nameOf( text ) + " looks different." );
        }
    }

    for( const auto& [key, text] : after )
    {
        if( !before.contains( key ) )
            aResult.add_differences( nameOf( text ) + " added." );
    }

    auto filesOf =
            []( const FOOTPRINT& aFootprint )
            {
                std::vector<std::string> files;

                for( const FP_3DMODEL& model : aFootprint.Models() )
                    files.push_back( model.m_Filename.utf8_string() );

                return files.empty() ? std::string( "none" ) : fmt::format( "{}", fmt::join( files, ", " ) );
            };

    if( filesOf( aOld ) != filesOf( aNew ) )
        aResult.add_differences( fmt::format( "3D models: {} -> {}.", filesOf( aOld ), filesOf( aNew ) ) );
    else if( aOld.Models() != aNew.Models() )
        aResult.add_differences( "3D models are placed, scaled or shown differently." );
}


/**
 * Gives new pads the net of the others with their number.  If those are on several nets, which is told, only an update of the
 * board from the schematic can know.
 */
static void connectNewPads( const FOOTPRINT& aOld, FOOTPRINT& aNew, FootprintUpdateResult& aResult )
{
    std::set<KIID>                           known;
    std::map<wxString, std::set<wxString>>   netsBefore;
    std::map<wxString, std::set<const PAD*>> others;

    for( const PAD* pad : aOld.Pads() )
    {
        known.insert( pad->m_Uuid );

        if( !pad->GetNumber().IsEmpty() && pad->IsOnCopperLayer() )
        {
            netsBefore[pad->GetNumber()].insert( pad->GetNetname() );
            others[pad->GetNumber()].insert( pad );
        }
    }

    for( const PAD* pad : aNew.Pads() )
    {
        if( known.contains( pad->m_Uuid ) && !pad->GetNumber().IsEmpty() && pad->IsOnCopperLayer() )
            others[pad->GetNumber()].insert( pad );
    }

    for( PAD* pad : aNew.Pads() )
    {
        auto it = others.find( pad->GetNumber() );

        if( known.contains( pad->m_Uuid ) || !pad->IsOnCopperLayer() || it == others.end() )
            continue;

        const PAD* other = *it->second.begin();

        if( std::ranges::all_of( it->second, [&]( const PAD* aPad ) { return aPad->GetNetCode() == other->GetNetCode(); } ) )
        {
            pad->SetNetCode( other->GetNetCode() );
            pad->SetPinFunction( other->GetPinFunction() );
            pad->SetPinType( other->GetPinType() );
        }
    }

    std::map<wxString, std::set<std::string>> nets;

    for( const PAD* pad : aNew.Pads() )
    {
        if( !pad->GetNumber().IsEmpty() && pad->IsOnCopperLayer() )
            nets[pad->GetNumber()].insert( pad->GetNetname().IsEmpty() ? "none" : pad->GetNetname().utf8_string() );
    }

    for( const auto& [number, names] : nets )
    {
        if( names.size() > 1 && netsBefore[number].size() < 2 )
        {
            aResult.add_differences( fmt::format( "Pads {} are on different nets now: {}.", number.utf8_string(),
                                                  fmt::join( names, ", " ) ) );
        }
    }
}


/// @return whether they touch on a copper layer that both are on, and where
static bool touches( const PAD& aPad, const BOARD_CONNECTED_ITEM& aItem, VECTOR2I* aWhere = nullptr )
{
    const LSET layers = aPad.GetLayerSet() & aItem.GetLayerSet() & LSET::AllCuMask();

    return std::ranges::any_of( layers.Seq(),
                                [&]( PCB_LAYER_ID aLayer )
                                {
                                    return aPad.GetEffectiveShape( aLayer )->Collide( aItem.GetEffectiveShape( aLayer ).get(), 0,
                                                                                      nullptr, aWhere );
                                } );
}


/// Tells the tracks and vias that a pad of aOld was joined to, at an end or in between, and none of aNew is there
static void findLooseEnds( const BOARD& aBoard, const FOOTPRINT& aOld, const FOOTPRINT& aNew, FootprintUpdateResult& aResult )
{
    std::set<std::pair<KIID, VECTOR2I>> told;

    for( const PAD* pad : aOld.Pads() )
    {
        for( const PCB_TRACK* track : aBoard.GetConnectivity()->GetConnectedTracks( pad ) )
        {
            const bool isVia = track->Type() == PCB_VIA_T;

            auto isAt =
                    [&]( const PAD* aPad, const VECTOR2I& aPlace )
                    {
                        const LSET layers = aPad->GetLayerSet() & track->GetLayerSet() & LSET::AllCuMask();

                        const int  accuracy = isVia ? 0 : track->GetWidth() / 2;

                        return std::ranges::any_of( layers.Seq(),
                                                    [&]( PCB_LAYER_ID aLayer )
                                                    {
                                                        return aPad->HitTest( aPlace, accuracy, aLayer );
                                                    } );
                    };

            std::vector<VECTOR2I> places;

            for( const VECTOR2I& end : { track->GetStart(), track->GetEnd() } )
            {
                if( isAt( pad, end ) )
                    places.push_back( end );
            }

            if( places.empty() )
            {
                VECTOR2I place = pad->GetPosition();

                if( touches( *pad, *track, &place ) )
                    places.push_back( place );
            }

            for( const VECTOR2I& place : places )
            {
                if( !told.emplace( track->m_Uuid, place ).second )
                    continue;

                auto isStillJoined =
                        [&]( const PAD* aPad )
                        {
                            return aPad->GetNetCode() == pad->GetNetCode()
                                   && ( isAt( aPad, place ) || ( aPad->m_Uuid == pad->m_Uuid && touches( *aPad, *track ) ) );
                        };

                if( std::ranges::any_of( aNew.Pads(), isStillJoined ) )
                    continue;

                LooseEnd* loose = aResult.add_loose_ends();
                loose->mutable_item()->set_value( track->m_Uuid.AsStdString() );
                kiapi::common::PackVector2( *loose->mutable_position(), place );
                loose->set_pad_number( pad->GetNumber().utf8_string() );
                loose->set_net( pad->GetNetname().utf8_string() );
            }
        }
    }
}


/**
 * Tells the copper of other nets that a pad of aNew touches and none of aOld did.  Zones make room when they are filled.
 *
 * @param aSuccessors are the footprints that will be there instead of others.
 */
static void findShorts( const BOARD& aBoard, const FOOTPRINT& aOld, const FOOTPRINT& aNew,
                        const std::map<const FOOTPRINT*, const FOOTPRINT*>& aSuccessors, FootprintUpdateResult& aResult )
{
    UNITS_PROVIDER                           unitsProvider( pcbIUScale, EDA_UNITS::MM );
    std::vector<const BOARD_CONNECTED_ITEM*> others;
    BOX2I                                    extent;

    for( const PAD* pad : aNew.Pads() )
        extent.Merge( pad->GetBoundingBox() );

    auto addIfNear =
            [&]( const BOARD_CONNECTED_ITEM* aItem )
            {
                if( aItem->IsOnCopperLayer() && aItem->GetBoundingBox().Intersects( extent ) )
                    others.push_back( aItem );
            };

    for( const PCB_TRACK* track : aBoard.Tracks() )
        addIfNear( track );

    for( const BOARD_ITEM* drawing : aBoard.Drawings() )
    {
        if( const PCB_SHAPE* shape = dynamic_cast<const PCB_SHAPE*>( drawing ) )
            addIfNear( shape );
    }

    for( const FOOTPRINT* footprint : aBoard.Footprints() )
    {
        if( footprint == &aOld )
            continue;

        auto successor = aSuccessors.find( footprint );

        for( const PAD* pad : ( successor == aSuccessors.end() ? footprint : successor->second )->Pads() )
            addIfNear( pad );
    }

    for( const PAD* pad : aNew.Pads() )
    {
        if( !pad->IsOnCopperLayer() )
            continue;

        for( const BOARD_CONNECTED_ITEM* other : others )
        {
            VECTOR2I place = pad->GetPosition();

            if( other->GetNetCode() == pad->GetNetCode() || !other->GetBoundingBox().Intersects( pad->GetBoundingBox() )
                || !touches( *pad, *other, &place ) )
            {
                continue;
            }

            const bool didBefore = std::ranges::any_of( aOld.Pads(),
                                                        [&]( const PAD* aPad )
                                                        {
                                                            return aPad->GetNetCode() != other->GetNetCode()
                                                                   && touches( *aPad, *other );
                                                        } );

            if( didBefore )
                continue;

            PadShort* contact = aResult.add_shorts();
            contact->mutable_item()->set_value( other->m_Uuid.AsStdString() );
            kiapi::common::PackVector2( *contact->mutable_position(), place );
            contact->set_pad_number( pad->GetNumber().utf8_string() );
            contact->set_net( pad->GetNetname().utf8_string() );
            contact->set_item_net( other->GetNetname().utf8_string() );
            contact->set_description( other->GetItemDescription( &unitsProvider, false ).utf8_string() );
        }
    }
}


HANDLER_RESULT<UpdateFootprintsFromLibraryResponse>
API_HANDLER_PCB::handleUpdateFootprintsFromLibrary( const HANDLER_CONTEXT<UpdateFootprintsFromLibrary>& aCtx )
{
    if( HANDLER_RESULT<bool> valid = validateDocument( aCtx.Request.header().document() ); !valid )
        return tl::unexpected( valid.error() );

    const bool dryRun = aCtx.Request.dry_run();

    if( std::optional<ApiResponseStatus> busy = checkForBusy( dryRun ) )
        return tl::unexpected( *busy );

    BOARD*                  board = this->board();
    std::vector<FOOTPRINT*> footprints( board->Footprints().begin(), board->Footprints().end() );
    const bool              isNamed = !aCtx.Request.footprints().empty();

    if( isNamed )
    {
        std::vector<FOOTPRINT*> named;

        for( const types::KIID& id : aCtx.Request.footprints() )
        {
            auto it = std::ranges::find( footprints, KIID( id.value() ), []( const FOOTPRINT* aItem ) { return aItem->m_Uuid; } );

            if( it == footprints.end() )
            {
                return tl::unexpected( kiapi::common::MakeResponseStatus(
                        ApiStatusCode::AS_BAD_REQUEST, fmt::format( "no footprint {} on the board", id.value() ) ) );
            }

            if( !alg::contains( named, *it ) )
                named.push_back( *it );
        }

        footprints = std::move( named );
    }

    BOARD_COMMIT* commit = dryRun ? nullptr : static_cast<BOARD_COMMIT*>( getCurrentCommit( aCtx.ClientName ) );

    if( commit )
    {
        for( FOOTPRINT* footprint : footprints )
        {
            if( commit->GetStatus( footprint ) )
            {
                return tl::unexpected( kiapi::common::MakeResponseStatus(
                        ApiStatusCode::AS_BAD_REQUEST,
                        fmt::format( "{} was changed before by the same commit: update it first, or by itself",
                                     footprint->GetReference().utf8_string() ) ) );
            }
        }
    }

    // The library footprint, or why there is none.  Reading a library again looks at all its files, so only once for each
    std::map<LIB_ID, std::pair<std::unique_ptr<FOOTPRINT>, std::string>> library;
    FOOTPRINT_LIBRARY_ADAPTER* adapter = PROJECT_PCB::FootprintLibAdapter( nullptr /* ignored */ );

    // A load that was started already must not run beside this one
    adapter->BlockUntilLoaded();

    auto load =
            [&]( const LIB_ID& aId ) -> const std::pair<std::unique_ptr<FOOTPRINT>, std::string>&
            {
                auto [it, isNew] = library.try_emplace( aId );

                if( !isNew )
                    return it->second;

                auto& [footprint, problem] = it->second;
                const std::string nickname = aId.GetUniStringLibNickname().utf8_string();

                if( !aId.IsValid() )
                {
                    problem = "it has no library";
                }
                else if( !adapter->LoadEnabledLibrary( aId.GetLibNickname() ) )
                {
                    const std::optional<LIBRARY_ERROR> error = adapter->LibraryError( aId.GetLibNickname() );

                    problem = error ? error->message.utf8_string()
                                    : fmt::format( "no library '{}' in the footprint library table", nickname );
                }
                else
                {
                    footprint.reset( LoadFootprintFromProject( board, aId ) );

                    if( footprint )
                        return it->second;

                    problem = fmt::format( "no '{}' in library '{}'", aId.GetUniStringLibItemName().utf8_string(), nickname );

                    // Is it there, but nobody can read it?
                    try
                    {
                        adapter->FootprintOnDisk( aId.GetLibNickname(), aId.GetLibItemName() );
                    }
                    catch( const IO_ERROR& error )
                    {
                        problem = error.What().utf8_string();
                    }
                }

                return it->second;
            };

    const FootprintUpdateOptions&       options = aCtx.Request.options();
    const PCBNEW_SETTINGS*              settings = GetAppSettings<PCBNEW_SETTINGS>( "pcbnew" );
    const FLIP_DIRECTION                flip = settings ? settings->m_FlipDirection : FLIP_DIRECTION::TOP_BOTTOM;
    UpdateFootprintsFromLibraryResponse response;

    struct EXCHANGE
    {
        FOOTPRINT*                 footprint;
        std::unique_ptr<FOOTPRINT> successor;
        int                        result;
    };

    std::vector<EXCHANGE>                         exchanges;
    std::map<const FOOTPRINT*, const FOOTPRINT*> successors;

    for( FOOTPRINT* footprint : footprints )
    {
        // DRC has nothing to say of these either
        if( !isNamed && footprint->GetFPID().GetLibNickname().empty() )
            continue;

        const auto& [libFootprint, problem] = load( footprint->GetFPID() );

        if( !isNamed && libFootprint
            && !footprint->FootprintNeedsUpdate( libFootprint.get(), BOARD_ITEM::COMPARE_FLAGS::DRC )
            && ( options.keep_3d_models() || footprint->Models() == libFootprint->Models() ) )
        {
            continue;
        }

        FootprintUpdateResult& result = *response.add_footprints();
        result.mutable_footprint()->set_value( footprint->m_Uuid.AsStdString() );
        result.set_reference( footprint->GetReference().utf8_string() );
        kiapi::common::PackLibId( result.mutable_lib_id(), footprint->GetFPID() );

        if( !libFootprint )
        {
            result.set_status( LUS_NOT_FOUND );
            result.set_message( problem );
            continue;
        }

        std::unique_ptr<FOOTPRINT> successor( static_cast<FOOTPRINT*>( libFootprint->Duplicate( IGNORE_PARENT_GROUP ) ) );
        bool                       differs = false;
        bool                       shifted = false;

        board->PrepareFootprintExchange( footprint, successor.get(), flip, !options.keep_anchor(), options.remove_extra_texts(),
                                         options.reset_text_layers(), options.reset_text_styles(), options.reset_text_positions(),
                                         options.reset_text_content(), options.reset_fabrication_attributes(),
                                         options.reset_clearance_overrides(), !options.keep_3d_models(), options.reset_scale(),
                                         &differs, &shifted );

        differs |= shifted;
        result.set_shifted( shifted );
        result.set_still_differs( successor->FootprintNeedsUpdate( libFootprint.get(), BOARD_ITEM::COMPARE_FLAGS::DRC ) );

        if( differs || result.still_differs() )
        {
            WX_STRING_REPORTER kept;

            if( successor->FootprintNeedsUpdate( libFootprint.get(), 0, &kept ) )
                addLines( result.mutable_kept(), kept );
        }

        if( differs )
        {
            WX_STRING_REPORTER differences;

            footprint->FootprintNeedsUpdate( successor.get(), BOARD_ITEM::COMPARE_FLAGS::INSTANCE_TO_INSTANCE, &differences );
            addLines( result.mutable_differences(), differences );
            connectNewPads( *footprint, *successor, result );
            comparePads( *footprint, *successor, result );
            compareTextsAndModels( *footprint, *successor, result );
            findLooseEnds( *board, *footprint, *successor, result );
        }

        if( !differs )
            result.set_status( LUS_UNCHANGED );
        else if( !isNamed && footprint->IsLocked() )
            result.set_status( LUS_LOCKED );
        else
            result.set_status( LUS_UPDATED );

        if( result.status() == LUS_UPDATED )
        {
            successors[footprint] = successor.get();
            exchanges.emplace_back( footprint, std::move( successor ), response.footprints_size() - 1 );
        }
        else
        {
            // It is no part of the board, whose caches would be cleared when it goes
            successor->SetParent( nullptr );
        }
    }

    for( const EXCHANGE& exchange : exchanges )
    {
        findShorts( *board, *exchange.footprint, *exchange.successor, successors,
                    *response.mutable_footprints( exchange.result ) );
    }

    for( EXCHANGE& exchange : exchanges )
    {
        if( !commit )
        {
            exchange.successor->SetParent( nullptr );
            continue;
        }

        if( exchange.footprint->IsSelected() )
            m_reselect.push_back( exchange.footprint->m_Uuid );

        board->CommitFootprintExchange( exchange.footprint, exchange.successor.release(), *commit );
    }

    if( commit && !m_activeClients.contains( aCtx.ClientName ) )
        pushCurrentCommit( aCtx.ClientName, _( "Update Footprint" ) );

    return response;
}
