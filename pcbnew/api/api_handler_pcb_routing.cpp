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

#include <api/api_handler_pcb.h>

#include <algorithm>
#include <set>

#include <fmt.h>

#include <api/api_enums.h>
#include <api/api_pcb_utils.h>
#include <api/api_router.h>
#include <api/api_utils.h>
#include <api/board/board_routing.pb.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_algo.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/connectivity_items.h>
#include <footprint.h>
#include <ratsnest/ratsnest_data.h>

using kiapi::board::types::BoardLayer;


static ApiResponseStatus badRequest( const std::string& aMessage )
{
    ApiResponseStatus e;
    e.set_status( ApiStatusCode::AS_BAD_REQUEST );
    e.set_error_message( aMessage );
    return e;
}


/// The item as aCommit leaves it, or null if it does not exist (any more).  aFromBoard is what the board has by that id.
static BOARD_ITEM* itemInCommit( BOARD_COMMIT* aCommit, const KIID& aId, std::optional<BOARD_ITEM*> aFromBoard )
{
    if( aFromBoard )
        return ( aCommit->GetStatus( *aFromBoard ) & CHT_TYPE ) == CHT_REMOVE ? nullptr : *aFromBoard;

    BOARD_ITEM* found = nullptr;

    for( const auto& [staged, change] : aCommit->StagedItems() )
    {
        if( ( change & CHT_TYPE ) != CHT_ADD || !staged->IsBOARD_ITEM() )
            continue;

        if( staged->m_Uuid == aId )
            return static_cast<BOARD_ITEM*>( staged );

        static_cast<BOARD_ITEM*>( staged )->RunOnChildren(
                [&]( BOARD_ITEM* aChild )
                {
                    if( aChild->m_Uuid == aId )
                        found = aChild;
                },
                RECURSE_MODE::RECURSE );
    }

    return found;
}


static tl::expected<PNS::PNS_MODE, ApiResponseStatus> routerMode( RouterMode aMode )
{
    switch( aMode )
    {
    case RM_UNKNOWN:
    case RM_SHOVE:                return PNS::RM_Shove;
    case RM_WALK_AROUND:          return PNS::RM_Walkaround;
    case RM_HIGHLIGHT_COLLISIONS: return PNS::RM_MarkObstacles;
    default:                      return tl::unexpected( badRequest( "unknown router mode" ) );
    }
}


/// UNDEFINED_LAYER if none was named; sets aError if it is not a copper layer of the board.
static PCB_LAYER_ID copperLayer( const BOARD& aBoard, BoardLayer aInput, std::string& aError )
{
    if( aInput == BoardLayer::BL_UNKNOWN || aInput == BoardLayer::BL_UNDEFINED )
        return UNDEFINED_LAYER;

    const PCB_LAYER_ID layer = FromProtoEnum<PCB_LAYER_ID, BoardLayer>( aInput );

    if( layer < 0 || !( aBoard.GetEnabledLayers() & LSET::AllCuMask() ).test( layer ) )
        aError = fmt::format( "{} is not a copper layer of this board", board::types::BoardLayer_Name( aInput ) );

    return layer;
}


/// How long a request may take.  Sets aError if the client asks for nonsense.
template <typename REQUEST>
static double maxSeconds( const REQUEST& aRequest, std::string& aError )
{
    const double seconds = aRequest.has_max_seconds() ? aRequest.max_seconds() : 5;

    if( !( seconds > 0 && seconds <= 3600 ) )
        aError = "max_seconds is from 0 to 3600";

    return seconds;
}


std::vector<const BOARD_COMMIT*> API_HANDLER_PCB::commitsOfOthers( const std::string& aClientName ) const
{
    std::vector<const BOARD_COMMIT*> commits;

    for( const auto& [client, commit] : m_commits )
    {
        if( client != aClientName )
            commits.push_back( static_cast<const BOARD_COMMIT*>( commit.second.get() ) );
    }

    return commits;
}


HANDLER_RESULT<RatsnestResponse> API_HANDLER_PCB::handleGetRatsnest( const HANDLER_CONTEXT<GetRatsnest>& aCtx )
{
    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() ); !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    std::set<int> nets;

    for( const board::types::Net& net : aCtx.Request.nets() )
    {
        NETINFO_ITEM* info = board()->FindNet( wxString::FromUTF8( net.name() ) );

        if( !info )
            return tl::unexpected( badRequest( fmt::format( "there is no net '{}'", net.name() ) ) );

        nets.insert( info->GetNetCode() );
    }

    auto packEnd =
            []( RatsnestEnd* aOutput, const CN_ANCHOR& aAnchor )
            {
                const BOARD_CONNECTED_ITEM* parent = aAnchor.Parent();
                LSET                        layers = parent->GetLayerSet() & LSET::AllCuMask();

                if( const CN_ZONE_LAYER* island = dynamic_cast<const CN_ZONE_LAYER*>( aAnchor.Item() ) )
                    layers = LSET( { island->GetLayer() } );

                aOutput->mutable_item()->set_value( parent->m_Uuid.AsStdString() );
                kiapi::common::PackVector2( *aOutput->mutable_position(), aAnchor.Pos() );
                board::PackLayerSet( *aOutput->mutable_layers(), layers );
            };

    std::vector<RatsnestEdge> edges;

    board()->GetConnectivity()->RunOnUnconnectedEdges(
            [&]( CN_EDGE& aEdge )
            {
                std::shared_ptr<const CN_ANCHOR> start = aEdge.GetSourceNode();
                std::shared_ptr<const CN_ANCHOR> end = aEdge.GetTargetNode();

                if( !start || !end || !start->Valid() || !end->Valid() )
                    return true;

                NETINFO_ITEM* net = start->Parent()->GetNet();

                if( !nets.empty() && !nets.count( net->GetNetCode() ) )
                    return true;

                // A route can end in a zone but not begin in one
                if( start->Parent()->Type() == PCB_ZONE_T )
                    std::swap( start, end );

                RatsnestEdge& edge = edges.emplace_back();
                edge.mutable_net()->set_name( net->GetNetname().ToUTF8() );
                edge.mutable_net()->mutable_code()->set_value( net->GetNetCode() );
                packEnd( edge.mutable_start(), *start );
                packEnd( edge.mutable_end(), *end );
                edge.mutable_length()->set_value_nm( KiROUND( ( start->Pos() - end->Pos() ).EuclideanNorm() ) );
                return true;
            } );

    std::stable_sort( edges.begin(), edges.end(),
                      []( const RatsnestEdge& aLeft, const RatsnestEdge& aRight )
                      {
                          return aLeft.length().value_nm() < aRight.length().value_nm();
                      } );

    RatsnestResponse response;

    for( RatsnestEdge& edge : edges )
        response.mutable_edges()->Add( std::move( edge ) );

    return response;
}


HANDLER_RESULT<RouteConnectionResponse> API_HANDLER_PCB::handleRouteConnection(
        const HANDLER_CONTEXT<RouteConnection>& aCtx )
{
    if( auto container = validateItemHeaderDocument( aCtx.Request.header() ); !container )
        return tl::unexpected( container.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( std::optional<ApiResponseStatus> busy = bringRulesUpToDate() )
        return tl::unexpected( *busy );

    const RouteConnection&                         request = aCtx.Request;
    tl::expected<PNS::PNS_MODE, ApiResponseStatus> mode = routerMode( request.mode() );

    if( !mode )
        return tl::unexpected( mode.error() );

    BOARD_COMMIT*          commit = static_cast<BOARD_COMMIT*>( getCurrentCommit( aCtx.ClientName ) );
    API_ROUTER::CONNECTION connection;
    std::string            error;

    // What is far off would have the router search all the way to it
    BOX2I sane = board()->GetBoundingBox();
    sane.Inflate( pcbIUScale.mmToIU( 100 ) );

    auto unpackPosition =
            [&]( const types::Vector2& aInput )
            {
                const VECTOR2I position = UnpackVector2( aInput );

                if( !sane.Contains( position ) )
                    error = "a position is more than 100 mm off the board";

                return position;
            };

    auto unpackEnd =
            [&]( const RouteEnd& aInput )
            {
                API_ROUTER::END end;

                if( aInput.has_position() )
                    end.position = unpackPosition( aInput.position() );

                if( !aInput.item().value().empty() )
                {
                    const KIID id( aInput.item().value() );

                    end.item = itemInCommit( commit, id, getItemById( id, commit ) );

                    if( !end.item )
                        error = fmt::format( "an item with UUID {} does not exist", aInput.item().value() );
                }
                else if( !end.position )
                {
                    error = "an end of the connection has neither an item nor a position";
                }

                return end;
            };

    auto unpackLayer = [&]( BoardLayer aInput ) { return copperLayer( *board(), aInput, error ); };

    connection.start = unpackEnd( request.start() );

    if( connection.start.item && connection.start.item->Type() == PCB_ZONE_T )
        error = "a route can end in a zone, but not start from one";

    if( request.has_end() )
        connection.end = unpackEnd( request.end() );

    if( !request.net().name().empty() )
    {
        connection.net = board()->FindNet( wxString::FromUTF8( request.net().name() ) );

        if( !connection.net )
            error = fmt::format( "there is no net '{}'", request.net().name() );
    }

    connection.startLayer = unpackLayer( request.start_layer() );

    for( int input : request.layers() )
    {
        if( const PCB_LAYER_ID layer = unpackLayer( static_cast<BoardLayer>( input ) ); layer >= 0 )
            connection.layers.set( layer );
        else
            error = "UNDEFINED is not a layer to route on";
    }

    if( request.layers().empty() )
        connection.layers = LSET( { F_Cu, B_Cu } );

    for( const RouteWaypoint& waypoint : request.waypoints() )
    {
        connection.waypoints.push_back( { unpackPosition( waypoint.position() ), unpackLayer( waypoint.layer() ) } );

        if( connection.waypoints.back().layer != UNDEFINED_LAYER )
            connection.layers.set( connection.waypoints.back().layer );
    }

    if( connection.startLayer != UNDEFINED_LAYER )
        connection.layers.set( connection.startLayer );

    if( request.has_track_width() )
        connection.trackWidth = UnpackDistance( request.track_width() );

    if( request.has_via_diameter() )
        connection.viaDiameter = UnpackDistance( request.via_diameter() );

    if( request.has_via_drill() )
        connection.viaDrill = UnpackDistance( request.via_drill() );

    connection.vias = !request.no_vias();
    connection.ripUp = request.rip_up();

    connection.maxSeconds = maxSeconds( request, error );

    if( !error.empty() )
        return tl::unexpected( badRequest( error ) );

    API_ROUTER                                 router( board(), commit, commitsOfOthers( aCtx.ClientName ), *mode );
    tl::expected<API_ROUTER::RESULT, wxString> result = router.Route( connection );

    if( !result )
        return tl::unexpected( badRequest( result.error().ToStdString( wxConvUTF8 ) ) );

    RouteConnectionResponse response;
    response.set_status( result->status );
    response.set_message( result->message.ToUTF8() );
    response.set_judging_seconds( router.SecondsJudging() );

    auto pack =
            [&]( const std::vector<BOARD_ITEM*>& aItems, NETINFO_ITEM* aNet )
            {
                for( BOARD_ITEM* item : aItems )
                {
                    const bool ownNet = static_cast<BOARD_CONNECTED_ITEM*>( item )->GetNet() == aNet;

                    SerializeApiItem( *item, ownNet ? *response.add_created_items() : *response.add_shoved_items(),
                                      aCtx.ActiveCapabilities );
                }
            };

    pack( result->created, result->net );
    pack( result->updated, result->net );

    for( const KIID& id : result->removed )
        response.add_removed_items()->set_value( id.AsStdString() );

    for( const KIID& id : result->obstacles )
        response.add_obstacles()->set_value( id.AsStdString() );

    for( const API_ROUTER::RIPPED& ripped : result->ripped )
    {
        // Empty for what was laid by this very request
        if( ripped.items.empty() )
            continue;

        RippedConnection& output = *response.add_ripped_up();

        output.mutable_net()->set_name( ripped.net->GetNetname().ToUTF8() );
        output.mutable_net()->mutable_code()->set_value( ripped.net->GetNetCode() );

        for( const KIID& id : ripped.items )
            output.add_items()->set_value( id.AsStdString() );
    }

    if( result->status == RTS_OK )
    {
        response.mutable_length()->set_value_nm( KiROUND( result->length ) );
        response.set_via_count( result->vias );
    }
    else if( result->status != RTS_ALREADY_CONNECTED )
    {
        PackVector2( *response.mutable_reached(), result->reached );
        response.set_reached_layer( ToProtoEnum<PCB_LAYER_ID, BoardLayer>( result->reachedLayer ) );
        response.mutable_remaining()->set_value_nm( KiROUND( result->remaining ) );
    }

    if( !m_activeClients.count( aCtx.ClientName ) )
        pushCurrentCommit( aCtx.ClientName, _( "Routed a connection via API" ) );

    return response;
}


HANDLER_RESULT<ShortenTracksResponse> API_HANDLER_PCB::handleShortenTracks( const HANDLER_CONTEXT<ShortenTracks>& aCtx )
{
    if( HANDLER_RESULT<bool> documentValidation = validateDocument( aCtx.Request.board() ); !documentValidation )
        return tl::unexpected( documentValidation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( std::optional<ApiResponseStatus> busy = bringRulesUpToDate() )
        return tl::unexpected( *busy );

    tl::expected<PNS::PNS_MODE, ApiResponseStatus> mode = routerMode( aCtx.Request.mode() );

    if( !mode )
        return tl::unexpected( mode.error() );

    if( *mode == PNS::RM_MarkObstacles )
        return tl::unexpected( badRequest( "tracks can't be shortened regardless of collisions" ) );

    std::vector<NETINFO_ITEM*> nets;
    std::string                error;
    LSET                       layers;

    for( const board::types::Net& net : aCtx.Request.nets() )
    {
        nets.push_back( board()->FindNet( wxString::FromUTF8( net.name() ) ) );

        if( !nets.back() )
            error = fmt::format( "there is no net '{}'", net.name() );
    }

    if( nets.empty() )
    {
        for( NETINFO_ITEM* net : board()->GetNetInfo() )
        {
            if( net->GetNetCode() > 0 )
                nets.push_back( net );
        }
    }

    for( int input : aCtx.Request.layers() )
    {
        if( const PCB_LAYER_ID layer = copperLayer( *board(), static_cast<BoardLayer>( input ), error ); layer >= 0 )
            layers.set( layer );
        else
            error = "UNDEFINED is not a layer to route on";
    }

    if( aCtx.Request.layers().empty() )
        layers = LSET( { F_Cu, B_Cu } );

    const double seconds = maxSeconds( aCtx.Request, error );

    if( !error.empty() )
        return tl::unexpected( badRequest( error ) );

    BOARD_COMMIT* commit = static_cast<BOARD_COMMIT*>( getCurrentCommit( aCtx.ClientName ) );

    API_ROUTER                                 router( board(), commit, commitsOfOthers( aCtx.ClientName ), *mode );
    tl::expected<API_ROUTER::RESULT, wxString> result = router.Shorten( nets, layers, seconds );

    if( !result )
        return tl::unexpected( badRequest( result.error().ToStdString( wxConvUTF8 ) ) );

    ShortenTracksResponse response;

    for( const std::vector<BOARD_ITEM*>* items : { &result->created, &result->updated } )
    {
        for( BOARD_ITEM* item : *items )
            SerializeApiItem( *item, *response.add_items(), aCtx.ActiveCapabilities );
    }

    for( const KIID& id : result->removed )
        response.add_removed_items()->set_value( id.AsStdString() );

    response.mutable_length()->set_value_nm( KiROUND( result->length ) );
    response.set_via_count( result->vias );
    response.set_message( result->message.ToUTF8() );
    response.set_judging_seconds( router.SecondsJudging() );

    if( !m_activeClients.count( aCtx.ClientName ) )
        pushCurrentCommit( aCtx.ClientName, _( "Shortened tracks via API" ) );

    return response;
}


HANDLER_RESULT<DragItemsResponse> API_HANDLER_PCB::handleDragItems( const HANDLER_CONTEXT<DragItems>& aCtx )
{
    if( auto container = validateItemHeaderDocument( aCtx.Request.header() ); !container )
        return tl::unexpected( container.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy() )
        return tl::unexpected( *busy );

    if( std::optional<ApiResponseStatus> busy = bringRulesUpToDate() )
        return tl::unexpected( *busy );

    tl::expected<PNS::PNS_MODE, ApiResponseStatus> mode = routerMode( aCtx.Request.mode() );

    if( !mode )
        return tl::unexpected( mode.error() );

    BOARD_COMMIT*            commit = static_cast<BOARD_COMMIT*>( getCurrentCommit( aCtx.ClientName ) );
    std::vector<BOARD_ITEM*> items;

    for( const types::KIID& input : aCtx.Request.items() )
    {
        const KIID  id( input.value() );
        BOARD_ITEM* item = itemInCommit( commit, id, getItemById( id, commit ) );

        if( !item )
        {
            return tl::unexpected( badRequest( fmt::format( "an item with UUID {} does not exist", input.value() ) ) );
        }

        if( !item->IsType( { PCB_FOOTPRINT_T, PCB_TRACE_T, PCB_ARC_T, PCB_VIA_T } ) )
        {
            return tl::unexpected( badRequest( fmt::format( "item {} is not a footprint, track, arc or via",
                                                            input.value() ) ) );
        }

        if( item->IsLocked() )
            return tl::unexpected( badRequest( fmt::format( "item {} is locked", input.value() ) ) );

        if( std::find( items.begin(), items.end(), item ) == items.end() )
            items.push_back( item );
    }

    if( items.empty() )
        return tl::unexpected( badRequest( "there are no items to drag" ) );

    if( UnpackVector2( aCtx.Request.offset() ).EuclideanNorm() > pcbIUScale.mmToIU( 1000 ) )
        return tl::unexpected( badRequest( "the offset is more than a meter" ) );

    std::string  error;
    const double seconds = maxSeconds( aCtx.Request, error );

    if( !error.empty() )
        return tl::unexpected( badRequest( error ) );

    const VECTOR2I                             offset = UnpackVector2( aCtx.Request.offset() );
    API_ROUTER                                 router( board(), commit, commitsOfOthers( aCtx.ClientName ), *mode );
    tl::expected<API_ROUTER::RESULT, wxString> result = router.Drag( items, offset, seconds );

    if( !result )
        return tl::unexpected( badRequest( result.error().ToStdString( wxConvUTF8 ) ) );

    DragItemsResponse response;
    response.set_status( result->status );
    response.set_message( result->message.ToUTF8() );
    response.set_judging_seconds( router.SecondsJudging() );

    for( BOARD_ITEM* item : result->updated )
        SerializeApiItem( *item, *response.add_updated_items(), aCtx.ActiveCapabilities );

    for( BOARD_ITEM* item : result->created )
        SerializeApiItem( *item, *response.add_created_items(), aCtx.ActiveCapabilities );

    for( const KIID& id : result->removed )
        response.add_removed_items()->set_value( id.AsStdString() );

    for( const KIID& id : result->obstacles )
        response.add_obstacles()->set_value( id.AsStdString() );

    if( !m_activeClients.count( aCtx.ClientName ) )
        pushCurrentCommit( aCtx.ClientName, _( "Dragged items via API" ) );

    return response;
}
