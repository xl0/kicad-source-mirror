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
#include <wx/log.h>

#include <advanced_config.h>
#include <api/api_sch_utils.h>
#include <api/api_utils.h>
#include <connectivity/conn_facade.h>
#include <core/kicad_algo.h>
#include <geometry/shape_compound.h>
#include <pin_layout_cache.h>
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
#include <schematic.h>
#include <symb_transforms_utils.h>
#include <tools/sch_move_tool.h>
#include <trace_helpers.h>

using namespace kiapi::common::commands;

using kiapi::schematic::commands::AutoplaceFields;
using kiapi::schematic::commands::AutoplaceFieldsResponse;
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
using kiapi::schematic::commands::PinBounds;
using kiapi::schematic::commands::TextOverlap;
using kiapi::schematic::commands::TextOverlapsResponse;


void API_HANDLER_SCH::registerEditHandlers()
{
    registerHandler<MoveItems, MoveItemsResponse>( &API_HANDLER_SCH::handleMoveItems );
    registerHandler<AutoplaceFields, AutoplaceFieldsResponse>( &API_HANDLER_SCH::handleAutoplaceFields );
    registerHandler<GetBoundingBox, GetBoundingBoxResponse>( &API_HANDLER_SCH::handleGetBoundingBox );
    registerHandler<GetItemBounds, ItemBoundsResponse>( &API_HANDLER_SCH::handleGetItemBounds );
    registerHandler<GetTextOverlaps, TextOverlapsResponse>( &API_HANDLER_SCH::handleGetTextOverlaps );
    registerHandler<GetItemNets, ItemNetsResponse>( &API_HANDLER_SCH::handleGetItemNets );
}


int API_HANDLER_SCH::commitFlags() const
{
    return FINISH_EDIT;
}


std::optional<ApiResponseStatus> API_HANDLER_SCH::checkEditRequest( const DocumentSpecifier& aDocument )
{
    if( HANDLER_RESULT<bool> valid = validateDocument( aDocument ); !valid )
        return valid.error();

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return busy;

    if( m_frame && !m_frame->ToolStackIsEmpty() )
        return MakeResponseStatus( ApiStatusCode::AS_BUSY, "an interactive operation is in progress" );

    return std::nullopt;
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

/// The pins, labels and no-connect flags of a schematic, each with its net
struct NETS
{
    using KEY = std::pair<KIID_PATH, KIID>;

    struct ENTRY
    {
        wxString       net;
        wxString       description;
        SCH_SHEET_PATH path;
    };

    std::map<KEY, ENTRY> entries;

    explicit NETS( const SCHEMATIC& aSchematic )
    {
        for( const SCH_SHEET_PATH& path : aSchematic.Hierarchy() )
        {
            const KIID_PATH kiidPath = path.Path();

            auto add =
                    [&]( const SCH_ITEM* aItem, const wxString& aDescription )
                    {
                        entries[{ kiidPath, aItem->m_Uuid }] = { aItem->GetConnectionName( &path ).value_or( wxS( "" ) ),
                                                                 aDescription, path };
                    };

            for( SCH_ITEM* item : path.LastScreen()->Items() )
            {
                if( item->Type() == SCH_SYMBOL_T )
                {
                    SCH_SYMBOL*    symbol = static_cast<SCH_SYMBOL*>( item );
                    const wxString ref = symbol->GetRef( &path );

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

    /**
     * Which entries are connected to others than in @p aBefore.  Net names alone don't count.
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

        for( const auto& [key, entry] : entries )
        {
            auto it = aBefore.entries.find( key );

            if( it == aBefore.entries.end() )
                continue;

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

            NetChange change;
            PackSheetPath( *change.mutable_path(), entry.path );
            change.mutable_item()->set_value( key.second.AsStdString() );
            change.set_description( entry.description.utf8_string() );
            change.set_old_net( it->second.net.utf8_string() );
            change.set_new_net( entry.net.utf8_string() );
            changes.push_back( change );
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
};

} // namespace


HANDLER_RESULT<MoveItemsResponse> API_HANDLER_SCH::handleMoveItems( const HANDLER_CONTEXT<MoveItems>& aCtx )
{
    const DocumentSpecifier& document = aCtx.Request.header().document();

    if( std::optional<ApiResponseStatus> error = checkEditRequest( document ) )
        return tl::unexpected( *error );

    const bool           inCommit = m_activeClients.contains( aCtx.ClientName );
    const SCH_SHEET_PATH path = requestedSheet( document );
    SCH_SCREEN*          screen = path.LastScreen();

    if( inCommit )
        static_cast<SCH_COMMIT*>( getCurrentCommit( aCtx.ClientName ) )->ApplyStaged();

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

    // Nobody sees this one if it is reverted
    std::unique_ptr<COMMIT> ownCommit = createCommit();
    SCH_COMMIT*             trial = static_cast<SCH_COMMIT*>( ownCommit.get() );

    auto move =
            [&]( SCH_COMMIT* aCommit )
            {
                SCH_MOVE_TOOL::MoveItems( toolManager(), aCommit, screen, items, offset,
                                          drag ? SCH_MOVE_TOOL::DRAG : SCH_MOVE_TOOL::MOVE );
            };

    auto revert =
            [&]()
            {
                trial->Revert();
                return rebuildConnectivity();
            };

    try
    {
        move( trial );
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

    std::set<wxString> summary;

    for( const NetChange& change : NETS( *schematic() ).ChangesSince( netsBefore, summary ) )
        *response.add_net_changes() = change;

    if( drag && response.net_changes_size() > 0 && !aCtx.Request.allow_net_changes() )
    {
        if( std::optional<ApiResponseStatus> error = revert() )
            return tl::unexpected( *error );

        response.set_status( schematic::commands::MS_NETS_WOULD_CHANGE );
        response.set_message( fmt::format( "{}{}", summary.begin()->utf8_string(),
                                           summary.size() > 1 ? fmt::format( ", and {} more", summary.size() - 1 )
                                                              : std::string() ) );
        return response;
    }

    if( inCommit )
    {
        if( std::optional<ApiResponseStatus> error = revert() )
            return tl::unexpected( *error );

        move( static_cast<SCH_COMMIT*>( getCurrentCommit( aCtx.ClientName ) ) );
    }
    else
    {
        trial->Push( drag ? _( "Dragged items via API" ) : _( "Moved items via API" ), commitFlags() );
    }

    response.set_status( schematic::commands::MS_OK );

    std::set<KIID> left;

    for( SCH_ITEM* item : screen->Items() )
    {
        left.insert( item->m_Uuid );

        auto it = before.find( item->m_Uuid );

        if( it == before.end() )
            packSchItem( *response.add_created_items(), item, path );
        else if( it->second != PLACES::Of( item ) || alg::contains( items, item ) )
            packSchItem( *response.add_updated_items(), item, path );
    }

    for( const auto& [id, place] : before )
    {
        if( !left.contains( id ) )
            response.add_removed_items()->set_value( id.AsStdString() );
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

    if( m_activeClients.contains( aCtx.ClientName ) )
        static_cast<SCH_COMMIT*>( getCurrentCommit( aCtx.ClientName ) )->ApplyStaged();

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
                VECTOR2I direction;

                switch( pin->PinDrawOrient( symbol->GetTransform() ) )
                {
                case PIN_ORIENTATION::PIN_LEFT: direction = { 1, 0 };  break;
                case PIN_ORIENTATION::PIN_UP:   direction = { 0, 1 };  break;
                case PIN_ORIENTATION::PIN_DOWN: direction = { 0, -1 }; break;
                default:                        direction = { -1, 0 }; break;
                }

                addPin( bounds, pin, pin->GetShownNumber(), pin->GetShownName(), direction );
            }
        }
        else if( item->Type() == SCH_SHEET_T )
        {
            for( const SCH_SHEET_PIN* pin : static_cast<SCH_SHEET*>( item )->GetPins() )
            {
                VECTOR2I direction;

                switch( pin->GetSide() )
                {
                case SHEET_SIDE::RIGHT:  direction = { 1, 0 };  break;
                case SHEET_SIDE::TOP:    direction = { 0, -1 }; break;
                case SHEET_SIDE::BOTTOM: direction = { 0, 1 };  break;
                default:                 direction = { -1, 0 }; break;
                }

                addPin( bounds, pin, wxEmptyString, pin->GetShownText( &path, INTERNAL ), direction );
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

    if( std::optional<ApiResponseStatus> error = checkEditRequest( document ) )
        return tl::unexpected( *error );

    if( std::optional<ApiResponseStatus> error = rebuildConnectivity() )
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
