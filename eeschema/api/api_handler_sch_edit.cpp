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

#include <api/api_handler_sch.h>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

#include <fmt.h>
#include <fmt/ranges.h>
#include <wx/log.h>

#include <advanced_config.h>
#include <api/api_change_scope.h>
#include <api/api_sch_autoplace.h>
#include <api/api_sch_utils.h>
#include <api/api_utils.h>
#include <connectivity/conn_facade.h>
#include <core/kicad_algo.h>
#include <geometry/shape_compound.h>
#include <ki_exception.h>
#include <lib_symbol.h>
#include <libraries/symbol_library_adapter.h>
#include <pin_layout_cache.h>
#include <project_sch.h>
#include <reporter.h>
#include <sch_bus_entry.h>
#include <sch_commit.h>
#include <sch_connection.h>
#include <sch_edit_frame.h>
#include <sch_field.h>
#include <sch_group.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_shape.h>
#include <sch_sheet.h>
#include <sch_sheet_pin.h>
#include <sch_symbol.h>
#include <sch_table.h>
#include <sch_tablecell.h>
#include <sch_text.h>
#include <sch_textbox.h>
#include <sch_wire_router.h>
#include <sch_wiring_edit.h>
#include <schematic.h>
#include <schematic_settings.h>
#include <scoped_set_reset.h>
#include <symb_transforms_utils.h>
#include <symbol_library_update.h>
#include <tool/tool_manager.h>
#include <tools/sch_move_tool.h>
#include <tools/sch_selection_tool.h>
#include <trace_helpers.h>

using namespace kiapi::common::commands;

using kiapi::schematic::commands::AutoplaceFields;
using kiapi::schematic::commands::AutoplaceFieldsResponse;
using kiapi::schematic::commands::ConnectPins;
using kiapi::schematic::commands::ConnectPinsResponse;
using kiapi::schematic::commands::GetItemBounds;
using kiapi::schematic::commands::GetItemNets;
using kiapi::schematic::commands::GetTextOverlaps;
using kiapi::schematic::commands::ItemBounds;
using kiapi::schematic::commands::ItemBoundsResponse;
using kiapi::schematic::commands::ItemNet;
using kiapi::schematic::commands::ItemNetsResponse;
using kiapi::schematic::commands::MoveItems;
using kiapi::schematic::commands::MoveItemsResponse;
using kiapi::schematic::commands::NetChange;
using kiapi::schematic::commands::PairResult;
using kiapi::schematic::commands::PinBounds;
using kiapi::schematic::commands::PinPair;
using kiapi::schematic::commands::SymbolPin;
using kiapi::schematic::commands::SymbolUpdateOptions;
using kiapi::schematic::commands::SymbolUpdateResult;
using kiapi::schematic::commands::TextOverlap;
using kiapi::schematic::commands::TextOverlapsResponse;
using kiapi::schematic::commands::UpdateSymbolsFromLibrary;
using kiapi::schematic::commands::UpdateSymbolsFromLibraryResponse;


void API_HANDLER_SCH::registerEditHandlers()
{
    registerHandler<MoveItems, MoveItemsResponse>( &API_HANDLER_SCH::handleMoveItems, false, true );
    registerHandler<ConnectPins, ConnectPinsResponse>( &API_HANDLER_SCH::handleConnectPins, false, true );
    registerHandler<AutoplaceFields, AutoplaceFieldsResponse>( &API_HANDLER_SCH::handleAutoplaceFields, false, true );
    registerHandler<UpdateSymbolsFromLibrary, UpdateSymbolsFromLibraryResponse>(
            &API_HANDLER_SCH::handleUpdateSymbolsFromLibrary, false, true );
    registerHandler<GetBoundingBox, GetBoundingBoxResponse>( &API_HANDLER_SCH::handleGetBoundingBox );
    registerHandler<GetItemBounds, ItemBoundsResponse>( &API_HANDLER_SCH::handleGetItemBounds );
    registerHandler<GetTextOverlaps, TextOverlapsResponse>( &API_HANDLER_SCH::handleGetTextOverlaps );
    registerHandler<GetItemNets, ItemNetsResponse>( &API_HANDLER_SCH::handleGetItemNets );
}


int API_HANDLER_SCH::commitFlags() const
{
    return FINISH_EDIT;
}


std::string API_HANDLER_SCH::problemIn( const google::protobuf::Any& aResponse ) const
{
    MoveItemsResponse       moved;
    ConnectPinsResponse     connected;
    AutoplaceFieldsResponse autoplaced;

    UpdateSymbolsFromLibraryResponse updated;

    if( aResponse.UnpackTo( &moved ) )
    {
        if( moved.status() == schematic::commands::MS_OK )
            return {};

        return moved.message().empty() ? schematic::commands::MoveStatus_Name( moved.status() ) : moved.message();
    }

    if( aResponse.UnpackTo( &connected ) )
    {
        for( int ii = 0; ii < connected.pairs_size(); ++ii )
        {
            const PairResult& pair = connected.pairs( ii );

            if( pair.status() == schematic::commands::CS_OK || pair.status() == schematic::commands::CS_ALREADY_CONNECTED )
                continue;

            const std::string status = schematic::commands::ConnectStatus_Name( pair.status() );

            return fmt::format( "pair {} of {}: {}", ii + 1, connected.pairs_size(),
                                pair.message().empty() ? status : pair.message() );
        }

        return {};
    }

    if( aResponse.UnpackTo( &autoplaced ) )
        return {};

    if( aResponse.UnpackTo( &updated ) )
    {
        if( updated.status() != schematic::commands::MS_OK )
            return updated.message();

        for( const SymbolUpdateResult& result : updated.symbols() )
        {
            if( !result.message().empty() )
                return fmt::format( "{}: {}", result.reference(), result.message() );
        }

        return {};
    }

    return API_HANDLER_EDITOR::problemIn( aResponse );
}


std::optional<ApiResponseStatus> API_HANDLER_SCH::checkEditRequest( const DocumentSpecifier& aDocument )
{
    if( HANDLER_RESULT<bool> valid = validateDocument( aDocument ); !valid )
        return valid.error();

    return checkForBusy();
}


std::optional<ApiResponseStatus> API_HANDLER_SCH::prepareToReadNets()
{
    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
    {
        // What the person has half done must not get into the nets, but mostly they are known from before
        return !checkForBusy( true ) && schematic()->IsConnectivityCurrent() ? std::nullopt : busy;
    }

    return ADVANCED_CFG::GetCfg().m_ConnectivityEngine ? rebuildConnectivity() : std::nullopt;
}


std::optional<ApiResponseStatus> API_HANDLER_SCH::rebuildConnectivity()
{
    try
    {
        schematic()->RebuildConnectivity();
        return std::nullopt;
    }
    catch( const std::exception& error )
    {
        if( m_frame )
        {
            m_frame->ShowInfoBarError( _( "Unable to rebuild schematic connectivity." ), true );
            frame()->RefreshConnectivity( true );
        }

        wxLogTrace( traceApi, wxS( "Connectivity rebuild failed: %s" ), wxString::FromUTF8( error.what() ) );

        return MakeResponseStatus( ApiStatusCode::AS_UNKNOWN, error.what() );
    }
}


void API_HANDLER_SCH::applyStaged( const std::string& aClientName )
{
    // Of a client who may not edit, getCurrentCommit() complains
    if( m_activeClients.contains( aClientName ) || refusal( aClientName ) )
        static_cast<SCH_COMMIT*>( getCurrentCommit( aClientName ) )->ApplyStaged();
}


COMMIT* API_HANDLER_SCH::getCurrentCommit( const std::string& aClientName )
{
    SCH_COMMIT* commit = static_cast<SCH_COMMIT*>( API_HANDLER_EDITOR::getCurrentCommit( aClientName ) );

    commit->SetOnNewEntry(
            [this, commit]( const EDA_ITEM* aItem )
            {
                if( m_commits.size() > 1 )
                    EndCommitsWith( { aItem }, commit );
            } );

    return commit;
}


bool API_HANDLER_SCH::commitTouches( const COMMIT& aCommit, const EDA_ITEM* aItem ) const
{
    const SCH_COMMIT& commit = static_cast<const SCH_COMMIT&>( aCommit );

    return API_HANDLER_EDITOR::commitTouches( aCommit, commit.undoLevelItem( const_cast<EDA_ITEM*>( aItem ) ) );
}


void API_HANDLER_SCH::EndCommitsWith( const std::vector<const EDA_ITEM*>& aItems, const COMMIT* aExcept )
{
    // The step of an ended commit goes on the undo list as well
    if( m_endingCommits )
        return;

    SCOPED_SET_RESET<bool> ending( m_endingCommits, true );

    for( auto it = m_commits.begin(); it != m_commits.end(); )
    {
        const std::string client = it->first;
        const COMMIT&     open = *it->second.second;
        auto              shared = std::ranges::find_if( aItems,
                                                         [&]( const EDA_ITEM* aItem )
                                                         {
                                                             return commitTouches( open, aItem );
                                                         } );

        if( &open == aExcept || shared == aItems.end() )
        {
            ++it;
            continue;
        }

        const std::string       item = describe( *shared );
        const std::string       id = it->second.first.AsStdString();
        const wxString          message = _( "Unfinished edit through the API" );
        API_CHANGE_SCOPE        changeScope( it->second.first );
        std::unique_ptr<COMMIT> commit = std::move( it->second.second );

        it = m_commits.erase( it );
        m_activeClients.erase( client );
        noteSavedEdit( client, !commit->Empty() );

        if( !static_cast<SCH_COMMIT*>( commit.get() )->HandOver( message ) )
        {
            noteEnded( client, fmt::format( "the commit was dropped, as somebody else has edited {}: nothing of it is in "
                                            "the document", item ) );
        }
        else if( m_frame )
        {
            noteEnded( client, fmt::format( "the commit has ended, as somebody else has edited {}: what was applied until "
                                            "then stayed as undo step {}, '{}'; the rest was dropped",
                                            item, id, message.utf8_string() ) );
        }
        else
        {
            noteEnded( client, fmt::format( "the commit has ended, as somebody else has edited {}: what was applied until "
                                            "then stayed in the document; the rest was dropped", item ) );
        }
    }
}


SCH_SHEET_PATH API_HANDLER_SCH::requestedSheet( const DocumentSpecifier& aDocument ) const
{
    SCH_SHEET_LIST hierarchy = schematic()->Hierarchy();

    if( aDocument.has_sheet_path() )
    {
        // Checked by validateDocument()
        return hierarchy.GetSheetPathByKIIDPath( UnpackSheetPath( aDocument.sheet_path() ) ).value();
    }

    return m_context->GetCurrentSheet().value_or( *hierarchy.begin() );
}


HANDLER_RESULT<std::vector<SCH_ITEM*>>
API_HANDLER_SCH::findOnSheet( const SCH_SHEET_PATH&                                    aSheet,
                              const google::protobuf::RepeatedPtrField<types::KIID>& aIds ) const
{
    std::vector<SCH_ITEM*> items;

    for( const types::KIID& id : aIds )
    {
        SCH_ITEM* item = aSheet.ResolveItem( KIID( id.value() ) );

        if( !item )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       fmt::format( "item {} is not on the sheet", id.value() ) ) );
        }

        if( !alg::contains( items, item ) )
            items.push_back( item );
    }

    return items;
}


HANDLER_RESULT<SCH_ITEM*> API_HANDLER_SCH::findPin( const SCH_SHEET_PATH& aSheet, const SymbolPin& aPin ) const
{
    const auto error =
            [&]( const std::string& aProblem )
            {
                return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                           fmt::format( "item {} {}", aPin.symbol().value(), aProblem ) ) );
            };

    SCH_ITEM* item = aSheet.ResolveItem( KIID( aPin.symbol().value() ) );

    if( !item )
        return error( "is not on the sheet" );

    if( item->Type() != SCH_SYMBOL_T )
        return error( "is no symbol" );

    const wxString number = wxString::FromUTF8( aPin.number() );
    SCH_PIN*       found = nullptr;

    for( SCH_PIN* pin : static_cast<SCH_SYMBOL*>( item )->GetPins( &aSheet ) )
    {
        if( pin->GetNumber() != number )
            continue;

        if( found && found->GetPosition() != pin->GetPosition() )
            return error( fmt::format( "has several pins {}", aPin.number() ) );

        found = pin;
    }

    if( !found )
        return error( fmt::format( "has no pin {} on this unit", aPin.number() ) );

    return found;
}


/// Shows text as it is on one of the sheets that use a screen, as SCH_PLOTTER does.
class SHEET_SCOPE
{
public:
    SHEET_SCOPE( SCHEMATIC& aSchematic, const SCH_SHEET_PATH& aSheet ) :
            m_schematic( aSchematic ),
            m_previous( aSchematic.CurrentSheet() )
    {
        m_schematic.SetCurrentSheet( aSheet );
    }

    ~SHEET_SCOPE() { m_schematic.SetCurrentSheet( m_previous ); }

private:
    SCHEMATIC&     m_schematic;
    SCH_SHEET_PATH m_previous;
};


static std::vector<SCH_FIELD>* fieldsOf( SCH_ITEM* aItem )
{
    if( aItem->Type() == SCH_SYMBOL_T )
        return &static_cast<SCH_SYMBOL*>( aItem )->GetFields();

    if( aItem->Type() == SCH_SHEET_T )
        return &static_cast<SCH_SHEET*>( aItem )->GetFields();

    if( aItem->IsType( { SCH_LABEL_LOCATE_ANY_T } ) )
        return &static_cast<SCH_LABEL_BASE*>( aItem )->GetFields();

    return nullptr;
}


//------------------------------------------------------------------------------------------------------- moving

namespace
{

/// The pins, labels and no-connect flags of a schematic, each with its net, in the design variant shown
struct NETS
{
    enum class PINS
    {
        BY_ID,     ///< Pins that come and go don't count
        BY_PAD     ///< What a netlist has: the pad that a pin goes to is what is on a net
    };

    /// Sheet, item and the pad
    using KEY = std::tuple<KIID_PATH, KIID, wxString>;

    struct ENTRY
    {
        wxString       net;
        wxString       description;
        SCH_SHEET_PATH path;
        KIID           item;
        bool           isPin = false;
    };

    std::map<KEY, ENTRY> entries;
    PINS                 pins;

    /// The items on each net but for no-connect flags, of which there may be none
    std::map<wxString, std::set<std::pair<KIID_PATH, KIID>>> members;

    explicit NETS( const SCHEMATIC& aSchematic, PINS aPins = PINS::BY_ID ) :
            pins( aPins )
    {
        const wxString variant = aSchematic.GetCurrentVariant();

        for( const SCH_SHEET_PATH& path : aSchematic.Hierarchy() )
        {
            const KIID_PATH kiidPath = path.Path();

            auto add =
                    [&]( const SCH_ITEM* aItem, const wxString& aDescription )
                    {
                        const wxString net = aItem->GetConnectionName( &path ).value_or( wxS( "" ) );

                        entries[{ kiidPath, aItem->m_Uuid, wxEmptyString }] = { net, aDescription, path, aItem->m_Uuid,
                                                                                aItem->Type() == SCH_PIN_T };

                        if( aItem->Type() != SCH_NO_CONNECT_T )
                            members[net].emplace( kiidPath, aItem->m_Uuid );
                    };

            // Several pins may go to pads of one number
            auto addPads =
                    [&]( SCH_SYMBOL* aSymbol, const wxString& aRef )
                    {
                        std::vector<std::tuple<wxString, wxString, KIID>> pads;

                        for( const SCH_PIN* pin : aSymbol->GetPins( &path ) )
                        {
                            const wxString net = pin->GetConnectionName( &path ).value_or( wxS( "" ) );

                            const wxString number = pin->GetEffectivePadNumber( path, variant );

                            for( const wxString& pad : ExpandStackedPinNotation( number ) )
                                pads.emplace_back( pad, net, pin->m_Uuid );

                            members[net].emplace( kiidPath, pin->m_Uuid );
                        }

                        std::ranges::sort( pads );
                        std::map<wxString, int> count;

                        for( const auto& [pad, net, pin] : pads )
                        {
                            entries[{ kiidPath, aSymbol->m_Uuid, wxString::Format( wxS( "%s %d" ), pad, count[pad]++ ) }] =
                                    { net, wxString::Format( wxS( "%s pin %s" ), aRef, pad ), path, pin, true };
                        }
                    };

            for( SCH_ITEM* item : path.LastScreen()->Items() )
            {
                if( item->Type() == SCH_SYMBOL_T )
                {
                    SCH_SYMBOL*    symbol = static_cast<SCH_SYMBOL*>( item );
                    const wxString ref = symbol->GetRef( &path );

                    if( pins == PINS::BY_PAD && !ref.StartsWith( wxS( "#" ) ) )
                    {
                        addPads( symbol, ref );
                        continue;
                    }

                    for( const SCH_PIN* pin : symbol->GetPins( &path ) )
                        add( pin, wxString::Format( wxS( "%s pin %s" ), ref, pin->GetShownNumber() ) );
                }
                else if( item->Type() == SCH_SHEET_T )
                {
                    SCH_SHEET* sheet = static_cast<SCH_SHEET*>( item );

                    for( const SCH_SHEET_PIN* pin : sheet->GetPins() )
                    {
                        add( pin, wxString::Format( wxS( "sheet %s pin %s" ), sheet->GetName(),
                                                    pin->GetShownText( &path, INTERNAL ) ) );
                    }
                }
                else if( item->IsType( { SCH_LABEL_LOCATE_ANY_T } ) )
                {
                    add( item, wxString::Format( wxS( "label %s" ),
                                                 static_cast<SCH_LABEL_BASE*>( item )->GetShownText( &path, INTERNAL ) ) );
                }
                else if( item->Type() == SCH_NO_CONNECT_T )
                {
                    add( item, wxS( "no-connect flag" ) );
                }
            }
        }
    }

    /// Makes one net of the two in which the items are, if this instance of their sheet has both.
    void Join( const SCH_SHEET_PATH& aPath, const SCH_ITEM* aFirst, const SCH_ITEM* aSecond )
    {
        auto first = entries.find( { aPath.Path(), aFirst->m_Uuid, wxEmptyString } );
        auto second = entries.find( { aPath.Path(), aSecond->m_Uuid, wxEmptyString } );

        if( first == entries.end() || second == entries.end() )
            return;

        for( auto it : { first, second } )
        {
            if( it->second.net.IsEmpty() )
                it->second.net = std::get<0>( it->first ).AsString() + it->second.item.AsString();
        }

        const wxString other = second->second.net;

        for( auto& [key, entry] : entries )
        {
            if( entry.net == other )
                entry.net = first->second.net;
        }
    }

    /// @return whether more than one item is on a net
    bool IsShared( const wxString& aNet ) const
    {
        auto it = members.find( aNet );
        return !aNet.IsEmpty() && it != members.end() && it->second.size() > 1;
    }

    /**
     * Which entries are connected to others than in @p aBefore.  Net names alone don't count.  By pad, a pin that is new or
     * gone counts if others are or were on its net.
     *
     * @param aSummary receives what happened to the nets, for a person.
     */
    std::vector<NetChange> ChangesSince( const NETS& aBefore, std::set<wxString>& aSummary ) const
    {
        std::map<std::pair<wxString, wxString>, int> common;

        for( const auto& [key, entry] : entries )
        {
            if( auto it = aBefore.entries.find( key ); it != aBefore.entries.end() )
                common[{ it->second.net, entry.net }]++;
        }

        // Pair each net with the one it was, or with most of it
        std::vector<std::tuple<int, wxString, wxString>> candidates;

        for( const auto& [nets, count] : common )
            candidates.emplace_back( -count, nets.first, nets.second );

        std::ranges::sort( candidates );

        std::map<wxString, wxString> sameNet;
        std::map<wxString, wxString> wasNet;

        for( const auto& [count, before, after] : candidates )
        {
            if( !sameNet.contains( before ) && wasNet.emplace( after, before ).second )
                sameNet[before] = after;
        }

        std::vector<NetChange> changes;

        auto add =
                [&]( const ENTRY& aEntry, const wxString& aOldNet, const wxString& aNewNet )
                {
                    NetChange change;
                    PackSheetPath( *change.mutable_path(), aEntry.path );
                    change.mutable_item()->set_value( aEntry.item.AsStdString() );
                    change.set_description( aEntry.description.utf8_string() );
                    change.set_old_net( aOldNet.utf8_string() );
                    change.set_new_net( aNewNet.utf8_string() );
                    changes.push_back( change );
                };

        if( pins == PINS::BY_PAD )
        {
            for( const auto& [key, entry] : aBefore.entries )
            {
                if( entry.isPin && !entries.contains( key ) && aBefore.IsShared( entry.net ) )
                {
                    aSummary.insert( wxString::Format( wxS( "%s would go, which is on '%s'" ), entry.description,
                                                       entry.net ) );
                    add( entry, entry.net, wxEmptyString );
                }
            }
        }

        for( const auto& [key, entry] : entries )
        {
            auto it = aBefore.entries.find( key );

            if( it == aBefore.entries.end() )
            {
                if( pins == PINS::BY_PAD && entry.isPin && IsShared( entry.net ) )
                {
                    aSummary.insert( wxString::Format( wxS( "%s would be new on '%s'" ), entry.description, entry.net ) );
                    add( entry, wxEmptyString, entry.net );
                }

                continue;
            }

            auto same = sameNet.find( it->second.net );

            if( same != sameNet.end() && same->second == entry.net )
                continue;

            if( auto other = wasNet.find( entry.net ); other != wasNet.end() && other->second != it->second.net )
            {
                aSummary.insert( wxString::Format( wxS( "%s of '%s' would be connected to '%s'" ), entry.description,
                                                   it->second.net, other->second ) );
            }
            else
            {
                aSummary.insert( wxString::Format( wxS( "%s would be cut off from '%s'" ), entry.description,
                                                   it->second.net ) );
            }

            add( entry, it->second.net, entry.net );
        }

        return changes;
    }
};


/// Where the items of a screen are, to find out what an operation did
struct PLACES : public std::map<KIID, std::pair<VECTOR2I, VECTOR2I>>
{
    explicit PLACES( const SCH_SCREEN& aScreen )
    {
        for( const SCH_ITEM* item : const_cast<SCH_SCREEN&>( aScreen ).Items() )
            emplace( item->m_Uuid, Of( item ) );
    }

    static std::pair<VECTOR2I, VECTOR2I> Of( const SCH_ITEM* aItem )
    {
        if( aItem->Type() == SCH_LINE_T )
        {
            const SCH_LINE* line = static_cast<const SCH_LINE*>( aItem );
            return { line->GetStartPoint(), line->GetEndPoint() };
        }

        return { aItem->GetPosition(), aItem->GetPosition() };
    }

    /// Lists what is new, elsewhere or gone since, and @p aTouched in any case.
    template <typename RESPONSE>
    void PackChanges( RESPONSE& aResponse, SCH_SCREEN& aScreen, const std::vector<SCH_ITEM*>& aTouched,
                      const std::function<void( google::protobuf::Any&, SCH_ITEM* )>& aPack ) const
    {
        std::set<KIID> left;

        for( SCH_ITEM* item : aScreen.Items() )
        {
            left.insert( item->m_Uuid );

            auto it = find( item->m_Uuid );

            if( it == end() )
                aPack( *aResponse.add_created_items(), item );
            else if( it->second != Of( item ) || alg::contains( aTouched, item ) )
                aPack( *aResponse.add_updated_items(), item );
        }

        for( const auto& [id, place] : *this )
        {
            if( !left.contains( id ) )
                aResponse.add_removed_items()->set_value( id.AsStdString() );
        }
    }
};


std::string inBrief( const std::set<wxString>& aSummary )
{
    if( aSummary.empty() )
        return {};

    if( aSummary.size() == 1 )
        return aSummary.begin()->utf8_string();

    return fmt::format( "{}, and {} more", aSummary.begin()->utf8_string(), aSummary.size() - 1 );
}

} // namespace


HANDLER_RESULT<MoveItemsResponse> API_HANDLER_SCH::handleMoveItems( const HANDLER_CONTEXT<MoveItems>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( std::optional<ApiResponseStatus> error = checkEditRequest( document ) )
        return tl::unexpected( *error );

    const SCH_SHEET_PATH path = requestedSheet( document );
    SCH_SCREEN*          screen = path.LastScreen();

    applyStaged( aCtx.ClientName );

    HANDLER_RESULT<std::vector<SCH_ITEM*>> found = findOnSheet( path, aCtx.Request.items() );

    if( !found )
        return tl::unexpected( found.error() );

    std::vector<SCH_ITEM*> items;

    for( SCH_ITEM* item : *found )
    {
        std::string problem;

        if( item->IsType( { SCH_PIN_T, SCH_FIELD_T, SCH_SHEET_PIN_T, SCH_TABLECELL_T } ) )
            problem = "moves only with its parent";
        else if( item->IsLocked() )
            problem = "is locked";

        if( !problem.empty() )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       fmt::format( "item {} {}", item->m_Uuid.AsStdString(),
                                                                    problem ) ) );
        }

        // A group takes its members along
        bool inGroup = false;

        for( EDA_GROUP* group = item->GetParentGroup(); group; group = group->AsEdaItem()->GetParentGroup() )
            inGroup |= alg::contains( *found, static_cast<SCH_ITEM*>( group->AsEdaItem() ) );

        if( !inGroup )
            items.push_back( item );
    }

    const VECTOR2I offset = UnpackVector2( aCtx.Request.offset(), schIUScale );
    const bool     drag = aCtx.Request.mode() != schematic::commands::MM_MOVE;

    if( std::optional<ApiResponseStatus> error = rebuildConnectivity() )
        return tl::unexpected( *error );

    const PLACES      before( *screen );
    const NETS        netsBefore( *schematic() );
    MoveItemsResponse response;

    HANDLER_RESULT<bool> done = tryEdit(
            aCtx.ClientName, drag ? _( "Dragged items via API" ) : _( "Moved items via API" ),
            [&]( SCH_COMMIT* aCommit )
            {
                SCH_MOVE_TOOL::MoveItems( toolManager(), aCommit, screen, items, offset,
                                          drag ? SCH_MOVE_TOOL::DRAG : SCH_MOVE_TOOL::MOVE );
            },
            [&]()
            {
                std::set<wxString> summary;

                for( const NetChange& change : NETS( *schematic() ).ChangesSince( netsBefore, summary ) )
                    *response.add_net_changes() = change;

                response.set_message( inBrief( summary ) );
                return !drag || response.net_changes().empty() || aCtx.Request.allow_net_changes();
            } );

    if( !done )
        return tl::unexpected( done.error() );

    if( !*done )
    {
        response.set_status( schematic::commands::MS_NETS_WOULD_CHANGE );
        return response;
    }

    response.set_status( schematic::commands::MS_OK );
    response.clear_message();
    before.PackChanges( response, *screen, items,
                        [&]( google::protobuf::Any& aOut, SCH_ITEM* aItem )
                        {
                            packSchItem( aOut, aItem, path );
                        } );
    return response;
}


HANDLER_RESULT<bool> API_HANDLER_SCH::tryEdit( const std::string& aClientName, const wxString& aDescription,
                                               const std::function<void( SCH_COMMIT* )>& aEdit,
                                               const std::function<bool()>&              aAccept )
{
    // Nobody sees this one if it is reverted
    std::unique_ptr<COMMIT> ownCommit = createCommit();
    SCH_COMMIT*             trial = static_cast<SCH_COMMIT*>( ownCommit.get() );

    // The edit takes it apart where it replaces or restores wires
    const USER_SELECTION selection = userSelection();

    auto revert =
            [&]()
            {
                trial->Revert();
                restoreSelection( selection );
                return rebuildConnectivity();
            };

    try
    {
        aEdit( trial );
    }
    catch( const std::exception& )
    {
        revert();
        throw;
    }

    if( std::optional<ApiResponseStatus> error = rebuildConnectivity() )
    {
        revert();
        return tl::unexpected( *error );
    }

    if( !aAccept() )
    {
        if( std::optional<ApiResponseStatus> error = revert() )
            return tl::unexpected( *error );

        return false;
    }

    // Not done again in the client's commit: what was accepted is what they get
    static_cast<SCH_COMMIT*>( getCurrentCommit( aClientName ) )->Absorb( *trial );

    if( !m_activeClients.contains( aClientName ) )
        pushCurrentCommit( aClientName, aDescription );

    restoreSelection( selection );
    return true;
}


//------------------------------------------------------------------------------------- updating from the libraries

namespace
{

/// A symbol that an update from the library is asked for
struct SYMBOL_TO_UPDATE
{
    SCH_SYMBOL*                 symbol = nullptr;
    std::vector<SCH_SHEET_PATH> instances;
    std::shared_ptr<LIB_SYMBOL> library;       ///< Flattened
    SymbolUpdateResult          result;
    std::vector<SCH_SHEET_PATH> pinPaths;      ///< The sheet that each of result.pins was found on

    SCH_SCREEN* Screen() const { return instances.front().LastScreen(); }
};


SYMBOL_UPDATE_OPTIONS unpackOptions( const SymbolUpdateOptions& aOptions )
{
    SYMBOL_UPDATE_OPTIONS options;

    for( const std::string& field : aOptions.reset_fields() )
        options.fields.insert( wxString::FromUTF8( field ) );

    options.otherUneditedFields = true;
    options.removeExtraFields = aOptions.remove_extra_fields();
    options.resetEmptyFields = aOptions.reset_empty_fields();
    options.resetFieldVisibilities = aOptions.reset_field_visibilities();
    options.resetFieldEffects = aOptions.reset_field_styles();
    options.resetFieldPositions = aOptions.reset_field_positions();
    options.resetAttributes = aOptions.reset_attributes();
    options.resetPinTextVisibility = aOptions.reset_pin_text_visibility();
    options.resetAlternatePins = aOptions.reset_alternate_pins();
    options.resetCustomPower = aOptions.reset_custom_power();
    options.resetPinMapOverrides = aOptions.reset_pin_maps();

    return options;
}


void addTextChange( google::protobuf::RepeatedPtrField<FieldTextChange>* aChanges, const wxString& aField,
                    const wxString& aOld, const wxString& aNew )
{
    FieldTextChange* change = aChanges->Add();
    change->set_field( aField.utf8_string() );
    change->set_old_text( aOld.utf8_string() );
    change->set_new_text( aNew.utf8_string() );
}


bool sameLook( const SCH_FIELD& aField, const SCH_FIELD& aOther )
{
    return aField.GetTextPos() == aOther.GetTextPos() && aField.IsVisible() == aOther.IsVisible()
           && aField.IsNameShown() == aOther.IsNameShown() && aField.GetAttributes() == aOther.GetAttributes();
}


/// Tells how the fields differ, and which of them don't follow a change of the library
void compareFields( SYMBOL_TO_UPDATE& aUpdate, const SCH_SYMBOL& aAfter )
{
    SymbolUpdateResult& result = aUpdate.result;
    const SCH_SYMBOL&   before = *aUpdate.symbol;
    const LIB_SYMBOL* former = before.GetLibSymbolRef().get();

    for( const SCH_FIELD& field : before.GetFields() )
    {
        const SCH_FIELD* after = field.IsMandatory() ? aAfter.GetField( field.GetId() )
                                                     : aAfter.GetField( field.GetName() );
        const wxString   text = after ? after->GetText() : wxString();

        if( !after || text != field.GetText() )
            addTextChange( result.mutable_fields(), field.GetUntranslatedName(), field.GetText(), text );

        if( after && !sameLook( field, *after ) )
        {
            result.add_differences( fmt::format( "Text of '{}' placed or shown differently.",
                                                  field.GetUntranslatedName().utf8_string() ) );
        }
    }

    for( const SCH_FIELD& field : aAfter.GetFields() )
    {
        if( !field.IsMandatory() && !before.GetField( field.GetName() ) )
            addTextChange( result.mutable_fields(), field.GetUntranslatedName(), wxEmptyString, field.GetText() );
    }

    std::vector<SCH_FIELD*> libFields;
    aUpdate.library->GetFields( libFields );

    for( const SCH_FIELD* libField : libFields )
    {
        // A power symbol's value names its net, and a reference is the schematic's in any case
        if( libField->GetId() == FIELD_T::REFERENCE || ( libField->GetId() == FIELD_T::VALUE && before.IsPower() ) )
            continue;

        const auto find =
                [&]( const auto& aSymbol )
                {
                    return libField->IsMandatory() ? aSymbol.GetField( libField->GetId() )
                                                   : aSymbol.GetField( libField->GetName() );
                };

        const SCH_FIELD* formerField = former ? find( *former ) : nullptr;
        const SCH_FIELD* after = find( aAfter );
        const wxString   text = after ? after->GetText() : wxString();

        if( ( !formerField || formerField->GetText() != libField->GetText() ) && text != libField->GetText() )
            addTextChange( result.mutable_kept_fields(), libField->GetUntranslatedName(), text, libField->GetText() );
    }
}


wxString inMillimetres( const VECTOR2I& aPosition )
{
    return wxString::FromUTF8( fmt::format( "{:g},{:g}", schIUScale.IUTomm( aPosition.x ), schIUScale.IUTomm( aPosition.y ) ) );
}


/// Tells which pins are other ones on a sheet.  Another one may have another unit
void comparePins( SYMBOL_TO_UPDATE& aUpdate, const SCH_SYMBOL& aAfter, const SCH_SHEET_PATH& aPath )
{
    // Several may have the same number.  Those that stay where they are belong together
    std::vector<const SCH_PIN*> before = std::as_const( *aUpdate.symbol ).GetPins( &aPath );

    auto add =
            [&]( PinChangeKind aKind, const SCH_PIN* aPin, const wxString& aDescription )
            {
                PinChange change;
                change.set_kind( aKind );
                change.set_number( aPin->GetShownNumber().utf8_string() );
                change.set_description( aDescription.utf8_string() );

                const bool known = std::ranges::any_of( aUpdate.result.pins(),
                                                        [&]( const PinChange& aOther )
                                                        {
                                                            return aOther.kind() == change.kind()
                                                                   && aOther.number() == change.number()
                                                                   && aOther.description() == change.description();
                                                        } );

                if( !known )
                {
                    *aUpdate.result.add_pins() = change;
                    aUpdate.pinPaths.push_back( aPath );
                }
            };

    auto nameAndPlace =
            []( const SCH_PIN* aPin )
            {
                return wxString::Format( wxS( "name %s, at %s" ), aPin->GetBaseName(), inMillimetres( aPin->GetPosition() ) );
            };

    std::vector<const SCH_PIN*> unmatched;

    auto compare =
            [&]( const SCH_PIN* aOld, const SCH_PIN* aNew )
            {
                wxString words;

                auto tell =
                        [&]( const wxString& aText )
                        {
                            words += ( words.IsEmpty() ? wxS( "" ) : wxS( ", " ) ) + aText;
                        };

                if( aOld->GetPosition() != aNew->GetPosition() )
                {
                    tell( wxString::Format( wxS( "at %s -> %s" ), inMillimetres( aOld->GetPosition() ),
                                            inMillimetres( aNew->GetPosition() ) ) );
                }

                if( aOld->GetBaseName() != aNew->GetBaseName() )
                    tell( wxString::Format( wxS( "name %s -> %s" ), aOld->GetBaseName(), aNew->GetBaseName() ) );

                if( aOld->GetType() != aNew->GetType() )
                {
                    tell( wxString::Format( wxS( "type %s -> %s" ), aOld->GetElectricalTypeName(),
                                            aNew->GetElectricalTypeName() ) );
                }

                if( aOld->GetAlt() != aNew->GetAlt() )
                {
                    tell( wxString::Format( wxS( "alternate function '%s' -> '%s'" ), aOld->GetAlt(), aNew->GetAlt() ) );
                }

                if( aOld->IsVisible() != aNew->IsVisible() )
                    tell( aNew->IsVisible() ? wxS( "is visible now" ) : wxS( "is hidden now" ) );

                if( !words.IsEmpty() )
                    add( aOld->GetPosition() != aNew->GetPosition() ? PCHK_MOVED : PCHK_CHANGED, aNew, words );
            };

    auto take =
            [&]( const SCH_PIN* aPin, bool aSamePlace ) -> const SCH_PIN*
            {
                auto it = std::ranges::find_if( before,
                                                [&]( const SCH_PIN* aOld )
                                                {
                                                    return aOld->GetNumber() == aPin->GetNumber()
                                                           && ( !aSamePlace || aOld->GetPosition() == aPin->GetPosition() );
                                                } );

                if( it == before.end() )
                    return nullptr;

                const SCH_PIN* found = *it;
                before.erase( it );
                return found;
            };

    for( const SCH_PIN* pin : aAfter.GetPins( &aPath ) )
    {
        if( const SCH_PIN* old = take( pin, true ) )
            compare( old, pin );
        else
            unmatched.push_back( pin );
    }

    for( const SCH_PIN* pin : unmatched )
    {
        if( const SCH_PIN* old = take( pin, false ) )
            compare( old, pin );
        else
            add( PCHK_ADDED, pin, nameAndPlace( pin ) );
    }

    for( const SCH_PIN* pin : before )
        add( PCHK_REMOVED, pin, nameAndPlace( pin ) );
}


/// @return whether they look the same and mean the same, their library symbols apart
bool sameButForLibSymbol( const SCH_SYMBOL& aSymbol, const SCH_SYMBOL& aOther )
{
    const std::vector<SCH_FIELD>& fields = aSymbol.GetFields();
    const std::vector<SCH_FIELD>& others = aOther.GetFields();

    return aSymbol.GetExcludedFromSim() == aOther.GetExcludedFromSim()
           && aSymbol.GetExcludedFromBOM() == aOther.GetExcludedFromBOM()
           && aSymbol.GetExcludedFromBoard() == aOther.GetExcludedFromBoard()
           && aSymbol.GetExcludedFromPosFiles() == aOther.GetExcludedFromPosFiles()
           && aSymbol.GetShowPinNames() == aOther.GetShowPinNames()
           && aSymbol.GetShowPinNumbers() == aOther.GetShowPinNumbers()
           && std::ranges::equal( fields, others,
                                  []( const SCH_FIELD& aField, const SCH_FIELD& aOtherField )
                                  {
                                      return aField.GetName() == aOtherField.GetName()
                                             && aField.GetText() == aOtherField.GetText()
                                             && sameLook( aField, aOtherField );
                                  } );
}


/// SCH_SCREEN::Append() gives a library symbol a name of its own if the screen has another one under the name.  But it has no
/// eye for all that a file holds, so see to it that an equal one is there, or none.
void setLibraryName( SCH_SYMBOL& aSymbol, const SCH_SCREEN& aScreen )
{
    const std::map<wxString, LIB_SYMBOL*>& libSymbols = aScreen.GetLibSymbols();
    wxString                               name = aSymbol.GetSchSymbolLibraryName();

    for( int ii = 1; ; ++ii )
    {
        auto it = libSymbols.find( name );

        if( it == libSymbols.end() || !it->second || it->second->IsSameInFile( *aSymbol.GetLibSymbolRef() ) )
            break;

        name = wxString::Format( wxS( "%s_%d" ), aSymbol.GetLibId().GetUniStringLibItemName(), ii );
    }

    if( name != aSymbol.GetSchSymbolLibraryName() )
    {
        aSymbol.GetLibSymbolRef()->SetLibId( LIB_ID( wxEmptyString, name ) );
        aSymbol.GetLibSymbolRef()->SetName( name );
        aSymbol.SetSchSymbolLibraryName( name );
    }
}

} // namespace


HANDLER_RESULT<UpdateSymbolsFromLibraryResponse>
API_HANDLER_SCH::handleUpdateSymbolsFromLibrary( const HANDLER_CONTEXT<UpdateSymbolsFromLibrary>& aCtx )
{
    if( std::optional<ApiResponseStatus> error = checkEditRequest( aCtx.Request.header().document() ) )
        return tl::unexpected( *error );

    applyStaged( aCtx.ClientName );

    // All symbols, each once with the sheets it is on
    std::vector<SYMBOL_TO_UPDATE>       all;
    std::map<const SCH_SYMBOL*, size_t> indices;

    for( const SCH_SHEET_PATH& path : schematic()->Hierarchy() )
    {
        for( SCH_ITEM* item : path.LastScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );
            auto [it, isNew] = indices.try_emplace( symbol, all.size() );

            if( isNew )
                all.emplace_back().symbol = symbol;

            all[it->second].instances.push_back( path );
        }
    }

    const bool       isNamed = !aCtx.Request.symbols().empty();
    std::set<size_t> chosen;

    for( const types::KIID& id : aCtx.Request.symbols() )
    {
        auto it = std::ranges::find_if( all,
                                        [&]( const SYMBOL_TO_UPDATE& aUpdate )
                                        {
                                            return aUpdate.symbol->m_Uuid == KIID( id.value() );
                                        } );

        if( it == all.end() )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       fmt::format( "no symbol {} in the schematic", id.value() ) ) );
        }

        chosen.insert( it - all.begin() );
    }

    // The other units, on every sheet, and with them those that share a reference with one of these
    auto addOtherUnits =
            [&]( std::set<size_t>& aSymbols )
            {
                for( size_t known = 0; known != aSymbols.size(); )
                {
                    std::set<std::pair<wxString, LIB_ID>> parts;
                    known = aSymbols.size();

                    for( size_t ii : aSymbols )
                    {
                        for( const SCH_SHEET_PATH& path : all[ii].instances )
                        {
                            if( const wxString ref = all[ii].symbol->GetRef( &path ); !ref.EndsWith( wxS( "?" ) ) )
                                parts.emplace( ref, all[ii].symbol->GetLibId() );
                        }
                    }

                    for( size_t ii = 0; ii < all.size(); ++ii )
                    {
                        for( const SCH_SHEET_PATH& path : all[ii].instances )
                        {
                            if( parts.contains( { all[ii].symbol->GetRef( &path ), all[ii].symbol->GetLibId() } ) )
                                aSymbols.insert( ii );
                        }
                    }
                }
            };

    if( isNamed )
    {
        addOtherUnits( chosen );
    }
    else
    {
        for( size_t ii = 0; ii < all.size(); ++ii )
            chosen.insert( ii );
    }

    SYMBOL_LIBRARY_ADAPTER* adapter = PROJECT_SCH::SymbolLibAdapter( &project() );

    // A load that was started already must not run beside this one
    adapter->BlockUntilLoaded();

    // The library symbol, or why there is none
    std::map<LIB_ID, std::pair<std::shared_ptr<LIB_SYMBOL>, wxString>> library;

    auto load =
            [&]( const LIB_ID& aId ) -> const std::pair<std::shared_ptr<LIB_SYMBOL>, wxString>&
            {
                auto [it, isNew] = library.try_emplace( aId );

                if( !isNew )
                    return it->second;

                auto& [symbol, problem] = it->second;
                const wxString nickname = aId.GetLibNickname();

                try
                {
                    if( !aId.IsValid() )
                    {
                        problem = wxS( "it has no library" );
                    }
                    else if( !adapter->LoadEnabledLibrary( nickname ) )
                    {
                        const std::optional<LIBRARY_ERROR> error = adapter->LibraryError( nickname );

                        problem = error ? error->message
                                        : wxString::Format( wxS( "no library '%s' in the symbol library table" ), nickname );
                    }
                    else
                    {
                        const LIB_SYMBOL* found = adapter->LoadSymbol( aId );
                        problem = adapter->LibraryReadError( nickname );

                        if( found && problem.IsEmpty() )
                        {
                            symbol = found->Flatten();
                        }
                        else if( problem.IsEmpty() )
                        {
                            problem = wxString::Format( wxS( "no '%s' in library '%s'" ), aId.GetUniStringLibItemName(),
                                                        nickname );
                        }
                    }
                }
                catch( const IO_ERROR& error )
                {
                    problem = error.What();
                }

                return it->second;
            };

    auto fits =
            []( const SYMBOL_TO_UPDATE& aUpdate, const LIB_SYMBOL& aLibSymbol )
            {
                return std::max( aLibSymbol.GetBodyStyleCount(), 1 ) >= aUpdate.symbol->GetBodyStyle()
                       && std::ranges::all_of( aUpdate.instances,
                                               [&]( const SCH_SHEET_PATH& aPath )
                                               {
                                                   return aUpdate.symbol->GetUnitSelection( &aPath )
                                                          <= aLibSymbol.GetUnitCount();
                                               } );
            };

    // Alternate symbols of design variants are updated with the symbol that has them
    auto variantsThatDiffer =
            [&]( const SYMBOL_TO_UPDATE& aUpdate )
            {
                std::vector<wxString> names;

                for( const LIB_ID& alternate : aUpdate.symbol->GetVariantSymbolOverrides() )
                {
                    const wxString name = alternate.Format().wx_str();
                    const auto&    copies = aUpdate.Screen()->GetLibSymbols();
                    auto           copy = copies.find( name );

                    if( alternate == aUpdate.symbol->GetLibId() || copy == copies.end() )
                        continue;

                    const bool isBase = std::ranges::any_of( all,
                                                             [&]( const SYMBOL_TO_UPDATE& aOther )
                                                             {
                                                                 return aOther.Screen() == aUpdate.Screen()
                                                                        && aOther.symbol->GetSchSymbolLibraryName() == name;
                                                             } );

                    if( const std::shared_ptr<LIB_SYMBOL>& libSymbol = load( alternate ).first;
                        libSymbol && !isBase && !copy->second->IsSameInFile( *libSymbol ) )
                    {
                        names.push_back( name );
                    }
                }

                return names;
            };

    std::set<size_t> locked;
    std::set<size_t> misfits;

    for( size_t ii : chosen )
    {
        all[ii].library = load( all[ii].symbol->GetLibId() ).first;

        if( !isNamed && all[ii].symbol->IsLocked() )
            locked.insert( ii );

        if( all[ii].library && !fits( all[ii], *all[ii].library ) )
            misfits.insert( ii );
    }

    addOtherUnits( locked );
    addOtherUnits( misfits );

    const int ercFlags = schematic()->Settings().SymbolCompareFlags();
    const int allFlags = ~( SCH_ITEM::COMPARE_FLAGS::UUID | SCH_ITEM::COMPARE_FLAGS::UNIT
                            | SCH_ITEM::COMPARE_FLAGS::IDENTITY );

    const SYMBOL_UPDATE_OPTIONS    options = unpackOptions( aCtx.Request.options() );
    SYMBOL_LIBRARY_UPDATER         trialUpdater( *schematic(), options );
    std::vector<SYMBOL_TO_UPDATE*> updates;
    std::vector<SYMBOL_TO_UPDATE*> told;

    for( size_t ii : chosen )
    {
        SYMBOL_TO_UPDATE&   update = all[ii];
        SymbolUpdateResult& result = update.result;
        SCH_SYMBOL*         symbol = update.symbol;
        const LIB_SYMBOL*   former = symbol->GetLibSymbolRef().get();

        std::vector<std::string> references;

        for( const SCH_SHEET_PATH& path : update.instances )
        {
            if( const std::string ref = symbol->GetRef( &path ).utf8_string(); !alg::contains( references, ref ) )
                references.push_back( ref );
        }

        result.mutable_symbol()->set_value( symbol->m_Uuid.AsStdString() );
        PackSheetPath( *result.mutable_path(), update.instances.front() );
        result.set_reference( fmt::format( "{}", fmt::join( references, " " ) ) );
        result.set_unit( symbol->GetUnit() );
        PackLibId( result.mutable_lib_id(), symbol->GetLibId() );

        if( !update.library )
        {
            result.set_status( LUS_NOT_FOUND );
            result.set_message( load( symbol->GetLibId() ).second.utf8_string() );
            told.push_back( &update );
            continue;
        }

        if( misfits.contains( ii ) )
        {
            result.set_status( LUS_DOES_NOT_FIT );
            result.set_message( fits( update, *update.library )
                                        ? "another of its units has no place in the library's"
                                        : fmt::format( "the library's has {} units and {} body styles, this is unit {} in "
                                                       "body style {}",
                                                       update.library->GetUnitCount(), update.library->GetBodyStyleCount(),
                                                       symbol->GetUnit(), symbol->GetBodyStyle() ) );
            told.push_back( &update );
            continue;
        }

        std::unique_ptr<SCH_SYMBOL> after( static_cast<SCH_SYMBOL*>( symbol->Clone() ) );
        after->SetParent( nullptr );   // nothing of the sheet is to change
        trialUpdater.Update( *after, symbol->GetLibId(), *update.library, update.instances, nullptr );

        const LIB_SYMBOL&           libSymbol = *after->GetLibSymbolRef();
        const std::vector<wxString> variants = variantsThatDiffer( update );

        compareFields( update, *after );

        for( const SCH_SHEET_PATH& path : update.instances )
            comparePins( update, *after, path );

        if( former && former->GetPinMaps() == libSymbol.GetPinMaps()
            && former->GetAssociatedFootprints() == libSymbol.GetAssociatedFootprints() )
        {
            if( libSymbol.GetPinMaps() != update.library->GetPinMaps() )
                result.add_kept( "Pin maps differ." );

            if( libSymbol.GetAssociatedFootprints() != update.library->GetAssociatedFootprints() )
                result.add_kept( "Associated footprints differ." );
        }

        if( former && variants.empty() && result.pins().empty() && former->IsSameInFile( libSymbol )
            && sameButForLibSymbol( *symbol, *after ) )
        {
            result.set_status( LUS_UNCHANGED );

            if( isNamed || !result.kept().empty() )
                told.push_back( &update );

            continue;
        }

        WX_STRING_REPORTER differences;

        if( former && former->Compare( libSymbol, ercFlags, &differences ) == 0 )
            former->Compare( libSymbol, allFlags, &differences );

        // Fields come in any order
        wxArrayString lines = wxSplit( differences.GetMessages(), '\n', '\0' );
        lines.Sort();

        for( const wxString& line : lines )
        {
            if( !line.IsEmpty() )
                result.add_differences( line.utf8_string() );
        }

        if( former
            && ( former->GetDuplicatePinNumbersAreJumpers() != libSymbol.GetDuplicatePinNumbersAreJumpers()
                 || former->JumperPinGroups().GetAll() != libSymbol.JumperPinGroups().GetAll() ) )
        {
            result.add_differences( "Other pins are joined by jumpers." );
        }

        for( const wxString& name : variants )
            result.add_differences( fmt::format( "Symbol '{}' of a design variant differs.", name.utf8_string() ) );

        told.push_back( &update );

        if( locked.contains( ii ) )
        {
            result.set_status( LUS_LOCKED );

            if( !symbol->IsLocked() )
                result.set_message( "another of its units is locked" );
        }
        else
        {
            result.set_status( LUS_UPDATED );
            updates.push_back( &update );
        }
    }

    UpdateSymbolsFromLibraryResponse response;
    response.set_status( schematic::commands::MS_OK );

    auto finish =
            [&]()
            {
                for( SYMBOL_TO_UPDATE* update : told )
                    *response.add_symbols() = std::move( update->result );
            };

    if( updates.empty() )
    {
        finish();
        return response;
    }

    if( std::optional<ApiResponseStatus> error = rebuildConnectivity() )
        return tl::unexpected( *error );

    // The nets in the design variant shown, then those in the others: fields are different there, and with them the names of
    // power nets and the pads that pins go to
    std::vector<wxString> variants( schematic()->GetVariantNames().begin(), schematic()->GetVariantNames().end() );
    variants.push_back( wxEmptyString );
    std::erase( variants, schematic()->GetCurrentVariant() );
    variants.insert( variants.begin(), schematic()->GetCurrentVariant() );

    auto readNets =
            [&]() -> HANDLER_RESULT<std::vector<NETS>>
            {
                std::vector<NETS>                nets;
                std::optional<ApiResponseStatus> error;

                for( const wxString& variant : variants )
                {
                    if( variant != schematic()->GetCurrentVariant() )
                    {
                        schematic()->SetCurrentVariant( variant );

                        if( ( error = rebuildConnectivity() ) )
                            break;
                    }

                    nets.emplace_back( *schematic(), NETS::PINS::BY_PAD );
                }

                if( variants.size() > 1 )
                {
                    schematic()->SetCurrentVariant( variants.front() );

                    if( std::optional<ApiResponseStatus> last = rebuildConnectivity(); last && !error )
                        error = last;
                }

                if( error )
                    return tl::unexpected( *error );

                return nets;
            };

    // Of each pin with a change its net, by number, if others are on it
    auto tellNets =
            [&]( const NETS& aNets, PinChangeKind aMissing, auto aSetNet )
            {
                for( SYMBOL_TO_UPDATE* update : updates )
                {
                    for( int ii = 0; ii < update->result.pins_size(); ++ii )
                    {
                        PinChange&            change = *update->result.mutable_pins( ii );
                        const SCH_SHEET_PATH& path = update->pinPaths[ii];

                        if( change.kind() == aMissing )
                            continue;

                        for( const SCH_PIN* pin : update->symbol->GetPins( &path ) )
                        {
                            if( pin->GetShownNumber().utf8_string() != change.number() )
                                continue;

                            const wxString net = pin->GetConnectionName( &path ).value_or( wxS( "" ) );

                            if( aNets.IsShared( net ) )
                                aSetNet( change, net.utf8_string() );

                            break;
                        }
                    }
                }
            };

    const HANDLER_RESULT<std::vector<NETS>> netsBefore = readNets();

    if( !netsBefore )
        return tl::unexpected( netsBefore.error() );

    tellNets( netsBefore->front(), PCHK_ADDED,
              []( PinChange& aChange, const std::string& aNet )
              {
                  aChange.set_old_net( aNet );
              } );

    // Of its own: the trial has numbered parts whose prefix changes
    SYMBOL_LIBRARY_UPDATER           updater( *schematic(), options );
    std::optional<ApiResponseStatus> failure;

    HANDLER_RESULT<bool> done = tryEdit(
            aCtx.ClientName, _( "Update Symbols" ),
            [&]( SCH_COMMIT* aCommit )
            {
                for( SYMBOL_TO_UPDATE* update : updates )
                {
                    SCH_SYMBOL* image = static_cast<SCH_SYMBOL*>( update->symbol->Clone() );

                    update->Screen()->KeepVariantSymbols( *image );
                    aCommit->Modified( update->symbol, image, update->Screen() );
                }

                for( SYMBOL_TO_UPDATE* update : updates )
                    update->Screen()->Remove( update->symbol );

                for( SYMBOL_TO_UPDATE* update : updates )
                {
                    SCH_SYMBOL*  symbol = update->symbol;
                    SCH_SCREEN*  screen = update->Screen();
                    const BOX2I  extent = symbol->GetBodyAndPinsBoundingBox();
                    const bool   placed = updater.Update( *symbol, symbol->GetLibId(), *update->library,
                                                          update->instances, screen );

                    setLibraryName( *symbol, *screen );
                    screen->Append( symbol );

                    if( placed )
                    {
                        symbol->SetFieldsAutoplaced( AUTOPLACE_NONE );
                    }
                    else if( symbol->GetFieldsAutoplaced() != AUTOPLACE_NONE && IsAutoplaceEnabled()
                             && symbol->GetBodyAndPinsBoundingBox() != extent )
                    {
                        symbol->AutoplaceFields( screen, symbol->GetFieldsAutoplaced() );
                    }
                }

                if( m_frame && options.fields.contains( GetDefaultFieldName( FIELD_T::REFERENCE, UNTRANSLATED ) ) )
                    frame()->GetCurrentSheet().UpdateAllScreenReferences();
            },
            [&]()
            {
                const HANDLER_RESULT<std::vector<NETS>> nets = readNets();

                if( !nets )
                {
                    failure = nets.error();
                    return false;
                }

                tellNets( nets->front(), PCHK_REMOVED,
                          []( PinChange& aChange, const std::string& aNet )
                          {
                              aChange.set_new_net( aNet );
                          } );

                std::set<wxString>    summary;
                std::set<std::string> known;

                for( size_t ii = 0; ii < nets->size(); ++ii )
                {
                    std::set<wxString> ofVariant;

                    for( NetChange& change : ( *nets )[ii].ChangesSince( ( *netsBefore )[ii], ofVariant ) )
                    {
                        if( !known.insert( change.SerializeAsString() ).second )
                            continue;

                        if( ii > 0 )
                        {
                            change.set_description( fmt::format( "{} in variant '{}'", change.description(),
                                                                 variants[ii].IsEmpty()
                                                                         ? GetDefaultVariantName().utf8_string()
                                                                         : variants[ii].utf8_string() ) );
                        }

                        *response.add_net_changes() = change;
                    }

                    summary.merge( ofVariant );
                }

                response.set_message( inBrief( summary ) );

                return !aCtx.Request.dry_run() && ( response.net_changes().empty() || aCtx.Request.allow_net_changes() );
            } );

    if( !done )
        return tl::unexpected( done.error() );

    if( failure )
        return tl::unexpected( *failure );

    if( *done || aCtx.Request.dry_run() )
        response.clear_message();
    else
        response.set_status( schematic::commands::MS_NETS_WOULD_CHANGE );

    finish();
    return response;
}


//--------------------------------------------------------------------------------------------------- connecting

HANDLER_RESULT<ConnectPinsResponse> API_HANDLER_SCH::handleConnectPins( const HANDLER_CONTEXT<ConnectPins>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( std::optional<ApiResponseStatus> error = checkEditRequest( document ) )
        return tl::unexpected( *error );

    const SCH_SHEET_PATH path = requestedSheet( document );
    SCH_SCREEN*          screen = path.LastScreen();

    applyStaged( aCtx.ClientName );

    if( std::optional<ApiResponseStatus> error = rebuildConnectivity() )
        return tl::unexpected( *error );

    std::vector<std::pair<SCH_ITEM*, SCH_ITEM*>> pairs;

    for( const PinPair& pair : aCtx.Request.pairs() )
    {
        google::protobuf::RepeatedPtrField<types::KIID> ids;
        *ids.Add() = pair.first();
        *ids.Add() = pair.second();

        for( int ii = 0; ii < 2; ++ii )
        {
            if( ii == 0 ? pair.has_first_pin() : pair.has_second_pin() )
            {
                HANDLER_RESULT<SCH_ITEM*> pin = findPin( path, ii == 0 ? pair.first_pin() : pair.second_pin() );

                if( !pin )
                    return tl::unexpected( pin.error() );

                ids[ii].set_value( ( *pin )->m_Uuid.AsStdString() );
            }
        }

        HANDLER_RESULT<std::vector<SCH_ITEM*>> found = findOnSheet( path, ids );

        if( !found )
            return tl::unexpected( found.error() );

        std::string problem;

        for( SCH_ITEM* item : *found )
        {
            if( !item->IsType( { SCH_PIN_T, SCH_SHEET_PIN_T, SCH_LABEL_T, SCH_GLOBAL_LABEL_T, SCH_HIER_LABEL_T } ) )
                problem = "is no pin or label";
            else if( const SCH_CONNECTION* connection = item->Connection( &path ); connection && connection->IsBus() )
                problem = "is a bus";
            else if( item->Type() == SCH_PIN_T
                     && !alg::contains( static_cast<SCH_SYMBOL*>( item->GetParentSymbol() )->GetPins( &path ), item ) )
                problem = "belongs to another unit";

            if( !problem.empty() )
            {
                problem = fmt::format( "item {} {}", item->m_Uuid.AsStdString(), problem );
                break;
            }
        }

        if( found->size() != 2 )
            problem = fmt::format( "item {} is paired with itself", ids[0].value() );

        if( !problem.empty() )
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST, problem ) );

        pairs.emplace_back( found->front(), found->back() );
    }

    const PLACES before( *screen );
    NETS         wanted( *schematic() ); // What the nets should be afterwards

    ConnectPinsResponse                          response;
    std::vector<std::pair<VECTOR2I, VECTOR2I>>   ends;
    std::vector<std::pair<SCH_ITEM*, SCH_ITEM*>> toConnect;
    std::vector<PairResult*>                     results;

    for( const auto& [first, second] : pairs )
    {
        PairResult*    result = response.add_pairs();
        const wxString net = wanted.entries.at( { path.Path(), first->m_Uuid, wxEmptyString } ).net;

        if( !net.IsEmpty() && net == wanted.entries.at( { path.Path(), second->m_Uuid, wxEmptyString } ).net )
        {
            result->set_status( schematic::commands::CS_ALREADY_CONNECTED );
            continue;
        }

        ends.emplace_back( first->GetPosition(), second->GetPosition() );
        toConnect.emplace_back( first, second );
        results.push_back( result );
    }

    SCH_WIRE_ROUTER router( *screen, path, schematic()->Settings().m_ConnectionGridSize );
    const auto      routes = router.RouteAll( ends );
    bool            isAny = false;

    for( size_t ii = 0; ii < routes.size(); ++ii )
    {
        PairResult* result = results[ii];

        if( !routes[ii].problem.empty() )
        {
            result->set_status( schematic::commands::CS_USE_LABELS );
            result->set_message( routes[ii].problem );
            continue;
        }

        // By the wires of the other pairs
        if( routes[ii].points.empty() )
        {
            result->set_status( schematic::commands::CS_ALREADY_CONNECTED );
            continue;
        }

        isAny = true;
        result->set_status( schematic::commands::CS_OK );
        result->set_crossings( routes[ii].crossings );

        for( const VECTOR2I& point : routes[ii].points )
            PackVector2( *result->add_path(), point, schIUScale );

        // A sheet that is used several times is changed in all places
        for( const SCH_SHEET_PATH& instance : schematic()->Hierarchy() )
        {
            if( instance.LastScreen() == screen )
                wanted.Join( instance, toConnect[ii].first, toConnect[ii].second );
        }
    }

    if( !isAny )
        return response;

    std::set<wxString> summary;

    HANDLER_RESULT<bool> done = tryEdit(
            aCtx.ClientName, _( "Connected pins via API" ),
            [&]( SCH_COMMIT* aCommit )
            {
                SCH_WIRING_EDIT wiring( *aCommit, screen, frame() );

                std::deque<EDA_ITEM*> wires;

                for( const SCH_WIRE_ROUTER::ROUTE& route : routes )
                {
                    for( SCH_LINE* wire : wiring.AddWires( route.points ) )
                        wires.push_back( wire );
                }

                // First where they end on others: two on a third from both sides would pass for one that crosses it
                for( const SCH_WIRE_ROUTER::ROUTE& route : routes )
                {
                    if( route.points.empty() )
                        continue;

                    for( const VECTOR2I& end : { route.points.front(), route.points.back() } )
                    {
                        int ways = 0;

                        for( const SCH_LINE* wire : screen->GetBusesAndWires( end ) )
                            ways += wire->IsEndPoint( end ) ? 1 : 2;

                        if( ways >= 3 && !screen->GetItem( end, 0, SCH_JUNCTION_T ) )
                            wiring.AddJunction( end );
                    }
                }

                wiring.AddNeededJunctions( wires );

                schematic()->CleanUp( aCommit, screen );
            },
            [&]()
            {
                return NETS( *schematic() ).ChangesSince( wanted, summary ).empty();
            } );

    if( !done )
        return tl::unexpected( done.error() );

    if( *done )
    {
        before.PackChanges( response, *screen, {},
                            [&]( google::protobuf::Any& aOut, SCH_ITEM* aItem )
                            {
                                packSchItem( aOut, aItem, path );
                            } );
        return response;
    }

    for( PairResult* result : results )
    {
        if( result->status() == schematic::commands::CS_OK )
        {
            result->Clear();
            result->set_status( schematic::commands::CS_NETS_WOULD_CHANGE );
            result->set_message( inBrief( summary ) );
        }
    }

    return response;
}


HANDLER_RESULT<AutoplaceFieldsResponse>
API_HANDLER_SCH::handleAutoplaceFields( const HANDLER_CONTEXT<AutoplaceFields>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( std::optional<ApiResponseStatus> error = checkEditRequest( document ) )
        return tl::unexpected( *error );

    const SCH_SHEET_PATH path = requestedSheet( document );
    SCH_SCREEN*          screen = path.LastScreen();

    applyStaged( aCtx.ClientName );

    HANDLER_RESULT<std::vector<SCH_ITEM*>> items = findOnSheet( path, aCtx.Request.items() );

    if( !items )
        return tl::unexpected( items.error() );

    for( SCH_ITEM* item : *items )
    {
        const std::vector<SCH_FIELD>* fields = fieldsOf( item );

        if( !fields || fields->empty() || item->IsLocked() )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       fmt::format( "item {} {}", item->m_Uuid.AsStdString(),
                                                                    item->IsLocked() ? "is locked"
                                                                                     : "has no fields" ) ) );
        }
    }

    {
        SHEET_SCOPE scope( *schematic(), path );
        COMMIT*     commit = getCurrentCommit( aCtx.ClientName );

        for( SCH_ITEM* item : *items )
        {
            commit->Modify( item, screen );
            item->AutoplaceFields( screen, AUTOPLACE_MANUAL );
        }
    }

    if( !m_activeClients.contains( aCtx.ClientName ) )
        pushCurrentCommit( aCtx.ClientName, _( "Autoplaced fields via API" ) );

    AutoplaceFieldsResponse response;

    for( SCH_ITEM* item : *items )
        packSchItem( *response.add_items(), item, path );

    return response;
}


//------------------------------------------------------------------------------------------------------- looking

/// Without the fields of the item
static BOX2I bodyBox( const SCH_ITEM* aItem, bool aIncludePins )
{
    if( aItem->Type() == SCH_SYMBOL_T )
    {
        const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( aItem );
        return aIncludePins ? symbol->GetBodyAndPinsBoundingBox() : symbol->GetBodyBoundingBox();
    }

    if( aItem->Type() == SCH_SHEET_T )
        return static_cast<const SCH_SHEET*>( aItem )->GetBodyBoundingBox();

    if( aItem->IsType( { SCH_LABEL_LOCATE_ANY_T } ) )
        return static_cast<const SCH_LABEL_BASE*>( aItem )->GetBodyBoundingBox( nullptr );

    return aItem->GetBoundingBox();
}


/// The extent of the strokes, tighter than GetBoundingBox(), which has room for a line of text
static BOX2I drawnBox( const SCH_FIELD& aField )
{
    return aField.GetEffectiveTextShape( false, aField.GetBoundingBox(), aField.GetDrawRotation() )->BBox();
}


static BOX2I drawnBox( const SCH_TEXT& aText )
{
    BOX2I box = aText.GetEffectiveTextShape( false )->BBox();
    box.Move( aText.GetSchematicTextOffset( nullptr ) );
    return box;
}


static bool isShown( const SCH_FIELD& aField )
{
    return aField.IsVisible() && !aField.GetShownText( FOR_CANVAS ).Trim().IsEmpty();
}


HANDLER_RESULT<GetBoundingBoxResponse>
API_HANDLER_SCH::handleGetBoundingBox( const HANDLER_CONTEXT<GetBoundingBox>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( HANDLER_RESULT<bool> valid = validateDocument( document ); !valid )
        return tl::unexpected( valid.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    const SCH_SHEET_PATH path = requestedSheet( document );
    SHEET_SCOPE          scope( *schematic(), path );

    GetBoundingBoxResponse response;

    for( const types::KIID& id : aCtx.Request.items() )
    {
        const SCH_ITEM* item = path.ResolveItem( KIID( id.value() ) );

        // As for boards
        if( !item )
            continue;

        response.add_items()->set_value( id.value() );
        PackBox2( *response.add_boxes(),
                  aCtx.Request.mode() == BoundingBoxMode::BBM_ITEM_AND_CHILD_TEXT ? item->GetBoundingBox()
                                                                                  : bodyBox( item, true ),
                  schIUScale );
    }

    return response;
}


HANDLER_RESULT<ItemBoundsResponse>
API_HANDLER_SCH::handleGetItemBounds( const HANDLER_CONTEXT<GetItemBounds>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( HANDLER_RESULT<bool> valid = validateDocument( document ); !valid )
        return tl::unexpected( valid.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    const SCH_SHEET_PATH                   path = requestedSheet( document );
    HANDLER_RESULT<std::vector<SCH_ITEM*>> items = findOnSheet( path, aCtx.Request.items() );

    if( !items )
        return tl::unexpected( items.error() );

    if( aCtx.Request.items().empty() )
    {
        for( SCH_ITEM* item : path.LastScreen()->Items() )
            items->push_back( item );
    }

    SHEET_SCOPE        scope( *schematic(), path );
    ItemBoundsResponse response;

    auto addPin =
            []( ItemBounds* aBounds, const SCH_ITEM* aPin, const wxString& aNumber, const wxString& aName,
                const VECTOR2I& aDirection )
            {
                PinBounds* bounds = aBounds->add_pins();
                bounds->mutable_id()->set_value( aPin->m_Uuid.AsStdString() );
                bounds->set_number( aNumber.utf8_string() );
                bounds->set_name( aName.utf8_string() );
                PackVector2( *bounds->mutable_position(), aPin->GetPosition(), schIUScale );
                bounds->set_direction_x( aDirection.x );
                bounds->set_direction_y( aDirection.y );
                return bounds;
            };

    for( SCH_ITEM* item : *items )
    {
        ItemBounds* bounds = response.add_items();
        bounds->mutable_id()->set_value( item->m_Uuid.AsStdString() );
        PackBox2( *bounds->mutable_body(), bodyBox( item, false ), schIUScale );
        PackBox2( *bounds->mutable_full(), item->GetBoundingBox(), schIUScale );

        if( const std::vector<SCH_FIELD>* fields = fieldsOf( item ) )
        {
            for( const SCH_FIELD& field : *fields )
            {
                if( !isShown( field ) )
                    continue;

                auto* fieldBounds = bounds->add_fields();
                fieldBounds->set_name( field.GetName( false ).utf8_string() );
                fieldBounds->set_text( field.GetShownText( FOR_CANVAS ).utf8_string() );
                PackBox2( *fieldBounds->mutable_box(), drawnBox( field ), schIUScale );
            }
        }

        if( item->Type() == SCH_SYMBOL_T )
        {
            SCH_SYMBOL* symbol = static_cast<SCH_SYMBOL*>( item );

            for( const SCH_PIN* pin : symbol->GetPins( &path ) )
            {
                addPin( bounds, pin, pin->GetShownNumber(), pin->GetShownName(),
                        SCH_WIRE_ROUTER::ExitOf( *pin, *symbol ) )
                        ->set_hidden( !pin->IsVisible() );
            }
        }
        else if( item->Type() == SCH_SHEET_T )
        {
            for( const SCH_SHEET_PIN* pin : static_cast<SCH_SHEET*>( item )->GetPins() )
            {
                addPin( bounds, pin, wxEmptyString, pin->GetShownText( &path, INTERNAL ),
                        SCH_WIRE_ROUTER::ExitOf( *pin ) );
            }
        }
    }

    return response;
}


namespace
{

/// A piece of text on the sheet
struct TEXT
{
    const SCH_ITEM* item; ///< that owns it, not the pin or field
    wxString        field;
    wxString        text;
    BOX2I           box;
    bool            ofPin = false;

    /// Of a text of several lines the box of each: beside the shorter ones it's free.  Of others as @ref box
    std::vector<BOX2I> lines = { box };
};


/// @return the boxes of the lines of a text that is drawn as @p aShape, with @p aPitch from one to the next.
std::vector<BOX2I> lineBoxes( const SHAPE_COMPOUND& aShape, const VECTOR2I& aOffset, bool aVertical, int aPitch )
{
    const BOX2I          all = aShape.BBox();
    std::map<int, BOX2I> lines;

    for( const SHAPE* piece : aShape.Shapes() )
    {
        const BOX2I    box = piece->BBox();
        const VECTOR2I in = box.GetCenter() - all.GetOrigin();
        auto [it, isNew] = lines.emplace( ( aVertical ? in.x : in.y ) / std::max( aPitch, 1 ), box );

        if( !isNew )
            it->second.Merge( box );
    }

    std::vector<BOX2I> boxes;

    for( auto& [index, box] : lines )
    {
        box.Move( aOffset );
        boxes.push_back( box );
    }

    return boxes;
}


/// Whether a line that is drawn for the item runs through the box.
bool linesCross( const SCH_ITEM* aItem, const BOX2I& aBox, const SCH_SHEET_PATH& aPath )
{
    auto polylineCrosses =
            [&]( const std::vector<VECTOR2I>& aPoints )
            {
                for( size_t ii = 1; ii < aPoints.size(); ++ii )
                {
                    if( aBox.Intersects( aPoints[ii - 1], aPoints[ii] ) )
                        return true;
                }

                return false;
            };

    auto frameCrosses =
            [&]( const BOX2I& aFrame )
            {
                return polylineCrosses( { aFrame.GetOrigin(),
                                          { aFrame.GetRight(), aFrame.GetTop() },
                                          aFrame.GetEnd(),
                                          { aFrame.GetLeft(), aFrame.GetBottom() },
                                          aFrame.GetOrigin() } );
            };

    switch( aItem->Type() )
    {
    case SCH_SYMBOL_T:
    {
        const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( aItem );

        if( !symbol->GetBodyAndPinsBoundingBox().Intersects( aBox ) )
            return false;

        for( const SCH_PIN* pin : symbol->GetPins( &aPath ) )
        {
            if( pin->IsVisible() && aBox.Intersects( pin->GetPosition(), pin->GetPinRoot() ) )
                return true;
        }

        const LIB_SYMBOL* libSymbol = symbol->GetEffectiveLibSymbol( &aPath );

        if( !libSymbol )
            return false;

        BOX2I box = aBox;
        box.Move( -symbol->GetPosition() );
        box = symbol->GetTransform().InverseTransform().TransformCoordinate( box );
        box.Normalize();

        for( const SCH_ITEM& drawing : libSymbol->GetDrawItems()[SCH_SHAPE_T] )
        {
            if( ( drawing.GetUnit() == 0 || drawing.GetUnit() == symbol->GetUnitSelection( &aPath ) )
                && ( drawing.GetBodyStyle() == 0 || drawing.GetBodyStyle() == symbol->GetBodyStyle() )
                && drawing.HitTest( box, false ) )
            {
                return true;
            }
        }

        return false;
    }

    case SCH_SHEET_T:
        return frameCrosses( static_cast<const SCH_SHEET*>( aItem )->GetBodyBoundingBox() );

    case SCH_LINE_T:
    {
        const SCH_LINE* line = static_cast<const SCH_LINE*>( aItem );
        return aBox.Intersects( line->GetStartPoint(), line->GetEndPoint() );
    }

    case SCH_BUS_WIRE_ENTRY_T:
    case SCH_BUS_BUS_ENTRY_T:
        return aBox.Intersects( aItem->GetPosition(), static_cast<const SCH_BUS_ENTRY_BASE*>( aItem )->GetEnd() );

    case SCH_GLOBAL_LABEL_T:
    case SCH_HIER_LABEL_T:
    case SCH_DIRECTIVE_LABEL_T:
    {
        const SCH_LABEL_BASE* label = static_cast<const SCH_LABEL_BASE*>( aItem );
        std::vector<VECTOR2I> outline;

        label->CreateGraphicShape( nullptr, outline, label->GetTextPos() );
        return polylineCrosses( outline );
    }

    case SCH_TABLE_T:
        return frameCrosses( aItem->GetBoundingBox() );

    case SCH_SHAPE_T:
    case SCH_RULE_AREA_T:
    case SCH_TEXTBOX_T:
        return aItem->HitTest( aBox, false );

    case SCH_NO_CONNECT_T:
        return aItem->GetBoundingBox().Intersects( aBox );

    default:
        return false;
    }
}

} // namespace


HANDLER_RESULT<TextOverlapsResponse>
API_HANDLER_SCH::handleGetTextOverlaps( const HANDLER_CONTEXT<GetTextOverlaps>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( HANDLER_RESULT<bool> valid = validateDocument( document ); !valid )
        return tl::unexpected( valid.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    const SCH_SHEET_PATH                   path = requestedSheet( document );
    HANDLER_RESULT<std::vector<SCH_ITEM*>> requested = findOnSheet( path, aCtx.Request.items() );

    if( !requested )
        return tl::unexpected( requested.error() );

    SHEET_SCOPE       scope( *schematic(), path );
    std::vector<TEXT> texts;

    auto addText =
            [&]( const SCH_ITEM* aItem, const wxString& aField, const wxString& aText, const BOX2I& aBox )
            {
                if( aBox.GetWidth() > 0 || aBox.GetHeight() > 0 )
                    texts.push_back( { aItem, aField, aText, aBox } );
            };

    auto addLines =
            [&]( const SCH_ITEM* aItem, const auto& aText, const VECTOR2I& aOffset )
            {
                const std::shared_ptr<SHAPE_COMPOUND> shape = aText.GetEffectiveTextShape( false );

                if( shape->Empty() )
                    return;

                BOX2I box = shape->BBox();
                box.Move( aOffset );

                texts.push_back( { aItem, wxEmptyString, aText.GetShownText( FOR_CANVAS ), box, false,
                                   lineBoxes( *shape, aOffset, aText.GetTextAngle().IsVertical(),
                                              aText.GetInterline( nullptr ) ) } );
            };

    for( SCH_ITEM* item : path.LastScreen()->Items() )
    {
        if( const std::vector<SCH_FIELD>* fields = fieldsOf( item ) )
        {
            for( const SCH_FIELD& field : *fields )
            {
                if( isShown( field ) )
                    addText( item, field.GetName( false ), field.GetShownText( FOR_CANVAS ), drawnBox( field ) );
            }
        }

        if( item->Type() == SCH_SYMBOL_T )
        {
            const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( item );
            const LIB_SYMBOL* libSymbol = symbol->GetEffectiveLibSymbol( &path );

            if( !libSymbol )
                continue;

            // The layout of a pin knows nothing of the symbol's orientation, so take a turned symbol as SCH_PAINTER does
            const int             unit = symbol->GetUnitSelection( &path );
            LIB_SYMBOL            turned( *libSymbol, nullptr, false );
            std::vector<SCH_PIN*> turnedPins = turned.GetGraphicalPins( unit, symbol->GetBodyStyle() );
            std::vector<SCH_PIN*> pins =
                    symbol->MapLibPins( libSymbol->GetGraphicalPins( unit, symbol->GetBodyStyle() ),
                                        libSymbol != symbol->GetLibSymbolRef().get() );

            OrientAndMirrorSymbolItems( &turned, symbol->GetOrientation() );

            for( size_t ii = 0; ii < turnedPins.size(); ++ii )
            {
                SCH_PIN* pin = turnedPins[ii];

                if( !pin->IsVisible() )
                    continue;

                if( pins[ii] )
                    pin->SetName( pins[ii]->GetShownName() );

                pin->Move( symbol->GetPosition() );

                OPT_BOX2I name = pin->GetLayoutCache().GetPinNameBBox();
                OPT_BOX2I number = pin->GetLayoutCache().GetPinNumberBBox();

                if( name && symbol->GetShowPinNames() )
                    texts.push_back( { item, wxEmptyString, pin->GetShownName(), *name, true } );

                if( number && symbol->GetShowPinNumbers() )
                    texts.push_back( { item, wxEmptyString, pin->GetShownNumber(), *number, true } );
            }
        }
        else if( item->Type() == SCH_SHEET_T )
        {
            for( const SCH_SHEET_PIN* pin : static_cast<SCH_SHEET*>( item )->GetPins() )
                texts.push_back( { item, wxEmptyString, pin->GetShownText( &path, FOR_CANVAS ), drawnBox( *pin ), true } );
        }
        else if( item->Type() == SCH_TEXTBOX_T )
        {
            addLines( item, *static_cast<const SCH_TEXTBOX*>( item ), {} );
        }
        else if( item->Type() == SCH_TABLE_T )
        {
            for( const SCH_TABLECELL* cell : static_cast<const SCH_TABLE*>( item )->GetCells() )
                addLines( item, *cell, {} );
        }
        else if( const SCH_TEXT* text = dynamic_cast<const SCH_TEXT*>( item ) )
        {
            // The text of a directive label is in its fields
            if( item->Type() != SCH_DIRECTIVE_LABEL_T )
                addLines( item, *text, text->GetSchematicTextOffset( nullptr ) );
        }
    }

    auto isRequested =
            [&]( const SCH_ITEM* aItem )
            {
                return requested->empty() || alg::contains( *requested, const_cast<SCH_ITEM*>( aItem ) );
            };

    TextOverlapsResponse response;

    auto addOverlap =
            [&]( const TEXT& aText, const SCH_ITEM* aOther ) -> TextOverlap*
            {
                TextOverlap* overlap = response.add_overlaps();
                overlap->mutable_item()->set_value( aText.item->m_Uuid.AsStdString() );
                overlap->set_field( aText.field.utf8_string() );
                overlap->set_text( aText.text.utf8_string() );
                PackBox2( *overlap->mutable_box(), aText.box, schIUScale );
                overlap->mutable_other_item()->set_value( aOther->m_Uuid.AsStdString() );
                return overlap;
            };

    // Texts that merely touch, or stand on a line, are readable
    const int margin = schIUScale.mmToIU( 0.12 );

    for( size_t ii = 0; ii < texts.size(); ++ii )
    {
        const TEXT& text = texts[ii];

        if( text.ofPin )
            continue;

        std::vector<BOX2I> lines = text.lines;

        for( BOX2I& line : lines )
            line.Inflate( -margin );

        auto overlaps =
                [&]( const TEXT& aOther )
                {
                    return std::ranges::any_of( lines,
                                                [&]( const BOX2I& aLine )
                                                {
                                                    return std::ranges::any_of( aOther.lines,
                                                                                [&]( const BOX2I& aOtherLine )
                                                                                {
                                                                                    return aLine.Intersects( aOtherLine );
                                                                                } );
                                                } );
                };

        auto crossedBy =
                [&]( const SCH_ITEM* aOther )
                {
                    return std::ranges::any_of( lines,
                                                [&]( const BOX2I& aLine )
                                                {
                                                    return linesCross( aOther, aLine, path );
                                                } );
                };

        for( size_t jj = 0; jj < texts.size(); ++jj )
        {
            const TEXT& other = texts[jj];

            // A pair of texts once
            if( jj == ii || ( jj < ii && !other.ofPin )
                || !( isRequested( text.item ) || isRequested( other.item ) ) || !overlaps( other ) )
            {
                continue;
            }

            TextOverlap* overlap = addOverlap( text, other.item );
            overlap->set_other_field( other.field.utf8_string() );
            overlap->set_other_text( other.text.utf8_string() );
        }

        for( const SCH_ITEM* other : path.LastScreen()->Items() )
        {
            // The text of a label or a textbox belongs inside its outline
            const bool own = other == text.item && text.field.IsEmpty();

            if( !own && ( isRequested( text.item ) || isRequested( other ) ) && crossedBy( other ) )
                addOverlap( text, other );
        }
    }

    return response;
}


HANDLER_RESULT<ItemNetsResponse> API_HANDLER_SCH::handleGetItemNets( const HANDLER_CONTEXT<GetItemNets>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( HANDLER_RESULT<bool> valid = validateDocument( document ); !valid )
        return tl::unexpected( valid.error() );

    if( std::optional<ApiResponseStatus> error = prepareToReadNets() )
        return tl::unexpected( *error );

    std::set<KIID> ids;
    std::set<KIID> found;

    for( const types::KIID& id : aCtx.Request.items() )
        ids.insert( KIID( id.value() ) );

    const bool       engine = ADVANCED_CFG::GetCfg().m_ConnectivityEngine;
    ItemNetsResponse response;

    auto add =
            [&]( const SCH_ITEM* aItem, const SCH_SHEET_PATH& aPath, const KIID_PATH& aKiidPath )
            {
                ItemNet* net = response.add_items();
                PackSheetPath( *net->mutable_path(), aPath );
                net->mutable_item()->set_value( aItem->m_Uuid.AsStdString() );

                auto pack =
                        [&]( const auto& aConnection )
                        {
                            net->set_net( aConnection->Name().utf8_string() );
                            net->set_short_name( aConnection->Name( true ).utf8_string() );
                            net->set_is_bus( aConnection->IsBus() );
                        };

                if( engine )
                {
                    if( const auto connection = schematic()->Connectivity().Connection( aItem->m_Uuid, aKiidPath ) )
                        pack( connection );
                }
                else if( const SCH_CONNECTION* connection = aItem->Connection( &aPath ) )
                {
                    pack( connection );
                }
            };

    for( const SCH_SHEET_PATH& path : schematic()->Hierarchy() )
    {
        const KIID_PATH kiidPath = path.Path();

        if( document.has_sheet_path() && kiidPath != UnpackSheetPath( document.sheet_path() ) )
            continue;

        auto isRequested =
                [&]( const SCH_ITEM* aItem )
                {
                    if( !ids.contains( aItem->m_Uuid ) )
                        return ids.empty();

                    found.insert( aItem->m_Uuid );
                    return true;
                };

        for( SCH_ITEM* item : path.LastScreen()->Items() )
        {
            const bool requested = isRequested( item );

            if( item->Type() == SCH_SYMBOL_T )
            {
                for( const SCH_PIN* pin : static_cast<SCH_SYMBOL*>( item )->GetPins( &path ) )
                {
                    if( isRequested( pin ) || requested )
                        add( pin, path, kiidPath );
                }
            }
            else if( item->Type() == SCH_SHEET_T )
            {
                for( const SCH_SHEET_PIN* pin : static_cast<SCH_SHEET*>( item )->GetPins() )
                {
                    if( isRequested( pin ) || requested )
                        add( pin, path, kiidPath );
                }
            }
            else if( requested && item->IsConnectable() )
            {
                add( item, path, kiidPath );
            }
        }
    }

    for( const KIID& id : ids )
    {
        if( !found.contains( id ) )
        {
            return tl::unexpected( MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                       fmt::format( "item {} does not exist", id.AsStdString() ) ) );
        }
    }

    return response;
}
