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

// Taking up what lies already: to make room for a connection that finds none, and to lay connections again that can be shorter

#include <api/api_router_iface.h>

#include <algorithm>
#include <deque>

#include <base_units.h>
#include <board.h>
#include <board_commit.h>
#include <connectivity/connectivity_items.h>
#include <geometry/shape_line_chain.h>
#include <router/pns_arc.h>
#include <router/pns_joint.h>
#include <router/pns_router.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>

using namespace kiapi::board::commands;

/// What a path through a connection that would have to be laid anew costs, in mm of track; more each time its net was ripped up
constexpr double RIP_COST = 5.0;

/// How many connections may be ripped up for one
constexpr int MAX_RIPPED = 20;

/// How often the router may try in all before the whole thing is given up; KiCad does nothing else meanwhile
constexpr int MAX_FOLLOWED = 30;


bool API_ROUTER::mayTakeUp( const PNS::ITEM* aItem )
{
    return aItem->OfKind( PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T ) && !aItem->IsVirtual()
           && aItem->Net() && handsOff( aItem ) == HANDS_OFF::NO;
}


bool API_ROUTER::isPlain( const std::vector<PNS::ITEM*>& aConnection )
{
    std::set<int>                 widths;
    std::set<std::pair<int, int>> vias;

    for( const PNS::ITEM* item : aConnection )
    {
        if( item->OfKind( PNS::ITEM::ARC_T ) )
            return false;

        if( const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( item ) )
            widths.insert( segment->Width() );
        else if( const PNS::VIA* via = dyn_cast<const PNS::VIA*>( item ) )
            vias.emplace( via->Diameter( 0 ), via->Drill() );
    }

    return widths.size() <= 1 && vias.size() <= 1;
}


std::vector<PNS::ITEM*> API_ROUTER::connectionOf( PNS::ITEM* aItem )
{
    constexpr int TRACK = PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T;

    PNS::NODE*              world = m_router->GetWorld();
    std::vector<PNS::ITEM*> found = { aItem };

    for( size_t i = 0; i < found.size(); ++i )
    {
        for( int a = 0; a < found[i]->AnchorCount(); ++a )
        {
            const PNS::JOINT* joint = world->FindJoint( found[i]->Anchor( a ), found[i] );

            if( !joint )
                continue;

            // A via that is in the way itself takes along all that meet there
            const bool through = joint->LinkCount( TRACK ) <= 2 && !joint->LinkCount( PNS::ITEM::SOLID_T );

            if( !through && !( i == 0 && aItem->OfKind( PNS::ITEM::VIA_T ) ) )
                continue;

            for( PNS::ITEM* linked : joint->LinkList() )
            {
                if( !linked->OfKind( TRACK | PNS::ITEM::VIA_T ) || linked->IsVirtual()
                    || std::ranges::find( found, linked ) != found.end() )
                {
                    continue;
                }

                // The rest of it would lead nowhere
                if( !mayTakeUp( linked ) )
                    return {};

                found.push_back( linked );
            }
        }
    }

    return found;
}


void API_ROUTER::addTo( PNS::NODE* aNode, std::unique_ptr<PNS::ITEM> aItem )
{
    switch( aItem->Kind() )
    {
    case PNS::ITEM::SOLID_T:
        aNode->Add( std::unique_ptr<PNS::SOLID>( static_cast<PNS::SOLID*>( aItem.release() ) ) );
        break;

    case PNS::ITEM::SEGMENT_T:
        aNode->Add( std::unique_ptr<PNS::SEGMENT>( static_cast<PNS::SEGMENT*>( aItem.release() ) ), true );
        break;

    case PNS::ITEM::ARC_T:
        aNode->Add( std::unique_ptr<PNS::ARC>( static_cast<PNS::ARC*>( aItem.release() ) ), true );
        break;

    case PNS::ITEM::VIA_T:
        aNode->Add( std::unique_ptr<PNS::VIA>( static_cast<PNS::VIA*>( aItem.release() ) ) );
        break;

    default:
        break;
    }
}


std::unique_ptr<PNS::NODE> API_ROUTER::sinceStart( PNS::NODE* aNode ) const
{
    typedef std::tuple<decltype( API_ROUTER_IFACE::PlaceOf( std::declval<PNS::ITEM>() ) ), int, int, int, int> SELF;

    auto selfOf =
            []( const PNS::ITEM* aItem ) -> SELF
            {
                const auto place = API_ROUTER_IFACE::PlaceOf( *aItem );

                if( const PNS::VIA* via = dyn_cast<const PNS::VIA*>( aItem ) )
                    return { place, via->Diameter( 0 ), via->Drill(), via->Layers().End(), 0 };

                if( const PNS::ARC* arc = dyn_cast<const PNS::ARC*>( aItem ) )
                    return { place, arc->Width(), 0, arc->CArc().GetArcMid().x, arc->CArc().GetArcMid().y };

                return { place, static_cast<const PNS::SEGMENT*>( aItem )->Width(), 0, 0, 0 };
            };

    auto isTrack =
            []( const PNS::ITEM* aItem )
            {
                return !aItem->IsVirtual()
                       && aItem->OfKind( PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T );
            };

    std::map<SELF, std::vector<PNS::ITEM*>> before;
    std::map<SELF, const PNS::ITEM*>        now;
    PNS::NODE::ITEM_VECTOR                  removed;
    PNS::NODE::ITEM_VECTOR                  added;

    aNode->GetUpdatedItems( removed, added );

    const std::set<PNS::ITEM*> gone( removed.begin(), removed.end() );

    for( PNS::ITEM* item : m_start->AllItems() )
    {
        if( isTrack( item ) )
            before[selfOf( item )].push_back( item );
    }

    for( PNS::ITEM* item : m_router->GetWorld()->AllItems() )
    {
        if( isTrack( item ) && !gone.count( item ) )
            now.try_emplace( selfOf( item ), item );
    }

    for( PNS::ITEM* item : added )
    {
        if( isTrack( item ) )
            now.try_emplace( selfOf( item ), item );
    }

    std::unique_ptr<PNS::NODE> branch( m_start->Branch() );

    for( const auto& [self, items] : before )
    {
        for( PNS::ITEM* item : items )
        {
            if( !now.count( self ) )
                branch->Remove( item );
        }
    }

    for( const auto& [self, item] : now )
    {
        if( !before.count( self ) )
            addTo( branch.get(), std::unique_ptr<PNS::ITEM>( item->Clone() ) );
    }

    return branch;
}


void API_ROUTER::rememberStart()
{
    const PNS::NODE* world = m_router->GetWorld();

    m_start = std::make_unique<PNS::NODE>();
    m_start->SetRuleResolver( m_iface->GetRuleResolver() );
    m_start->SetMaxClearance( world->GetMaxClearance() );

    for( const PNS::ITEM* item : world->AllItems() )
    {
        if( !item->IsVirtual() )
            addTo( m_start.get(), std::unique_ptr<PNS::ITEM>( item->Clone() ) );
    }

    m_start->FixupVirtualVias();
}


API_ROUTER::TAKEN API_ROUTER::takeUp( const std::vector<PNS::ITEM*>& aItems )
{
    PNS::NODE* world = m_router->GetWorld();

    if( !m_start )
        rememberStart();

    PNS::NODE* branch = world->Branch();
    TAKEN      taken;

    for( PNS::ITEM* item : aItems )
    {
        for( int i = 0; i < item->AnchorCount(); ++i )
            m_loosened.push_back( item->Anchor( i ) );

        taken.emplace_back( item->Clone() );
        m_iface->Replaced( item, taken.back().get() );
        branch->Remove( item );
    }

    world->Commit( branch );
    return taken;
}


void API_ROUTER::putBack( TAKEN& aTaken )
{
    PNS::NODE* world = m_router->GetWorld();
    PNS::NODE* branch = world->Branch();

    for( std::unique_ptr<PNS::ITEM>& item : aTaken )
        addTo( branch, std::move( item ) );

    world->Commit( branch );
}


API_ROUTER::PROMISE API_ROUTER::promiseOf( const NET_COPPER& aCopper )
{
    std::map<int, std::vector<NET_COPPER::KEY>> groups;

    for( int i = 0; i < aCopper.Size(); ++i )
    {
        if( const std::optional<NET_COPPER::KEY> key = aCopper.Key( i ) )
            groups[aCopper.Group( i )].push_back( *key );
    }

    PROMISE promise;

    for( auto& [group, members] : groups )
        promise.push_back( std::move( members ) );

    return promise;
}


int API_ROUTER::broken( const PROMISE& aPromise, const NET_COPPER& aCopper )
{
    std::map<NET_COPPER::KEY, int> groupOf;
    int                            count = 0;

    for( int i = 0; i < aCopper.Size(); ++i )
    {
        if( const std::optional<NET_COPPER::KEY> key = aCopper.Key( i ) )
            groupOf[*key] = aCopper.Group( i );
    }

    for( const std::vector<NET_COPPER::KEY>& members : aPromise )
    {
        std::set<int> parts;

        for( const NET_COPPER::KEY& member : members )
            parts.insert( groupOf.at( member ) );

        count += (int) parts.size() - 1;
    }

    return count;
}


tl::expected<std::optional<API_ROUTER::PLAN>, wxString>
API_ROUTER::rejoin( const PROMISE& aPromise, const NET_COPPER& aCopper,
                    const std::map<int, PNS::SIZES_SETTINGS>& aSizes )
{
    std::map<NET_COPPER::KEY, int> groupOf;
    std::map<int, int>             itemsIn;

    for( int i = 0; i < aCopper.Size(); ++i )
    {
        if( const std::optional<NET_COPPER::KEY> key = aCopper.Key( i ) )
            groupOf[*key] = aCopper.Group( i );

        itemsIn[aCopper.Group( i )] += aCopper.Item( i ) != nullptr;
    }

    for( const std::vector<NET_COPPER::KEY>& members : aPromise )
    {
        for( const NET_COPPER::KEY& member : members )
        {
            int from = groupOf.at( member );
            int to = groupOf.at( members.front() );

            if( from == to )
                continue;

            // A route starts at an item, and the search is quicker from few places
            if( itemsIn[from] == 0 || ( itemsIn[to] > 0 && itemsIn[to] < itemsIn[from] ) )
                std::swap( from, to );

            if( itemsIn[from] == 0 )
                return tl::unexpected( wxString( wxT( "two fills" ) ) );

            PLAN plan;

            for( int i = 0; i < aCopper.Size(); ++i )
            {
                PNS::ITEM* item = aCopper.Item( i );

                if( aCopper.Group( i ) == to )
                    addGoal( plan, aCopper, i, std::nullopt );

                if( aCopper.Group( i ) != from || !item )
                    continue;

                for( int a = 0; a < item->AnchorCount(); ++a )
                {
                    for( const auto& [layer, sizes] : aSizes )
                    {
                        if( item->Layers().Overlaps( layer ) )
                            plan.starts.push_back( { item, { item->Anchor( a ), layer } } );
                    }
                }
            }

            if( plan.starts.empty() )
                return tl::unexpected( wxString( wxT( "no start on these layers" ) ) );

            return plan;
        }
    }

    return std::nullopt;
}


bool API_ROUTER::resizeAs( NETINFO_ITEM* aNet, const std::vector<PNS::ITEM*>& aItems, const LSET& aLayers )
{
    CONNECTION as;
    as.layers = aLayers;

    for( const PNS::ITEM* item : aItems )
    {
        if( const PNS::VIA* via = dyn_cast<const PNS::VIA*>( item ) )
        {
            as.viaDiameter = via->Diameter( 0 );
            as.viaDrill = via->Drill();
        }
        else
        {
            as.layers.set( boardLayer( item->Layers().Start() ) );
            as.trackWidth = static_cast<const PNS::SEGMENT*>( item )->Width();
        }
    }

    m_net = aNet;
    m_sizes.clear();
    return !resolveSizes( as, aItems.front()->Anchor( 0 ) );
}


bool API_ROUTER::ripUp( PNS::ITEM* aItem )
{
    if( !mayTakeUp( aItem ) || m_staying.count( aItem ) || (int) m_ripped.size() >= MAX_RIPPED
        || m_followed >= MAX_FOLLOWED )
        return false;

    PNS::NODE*                    world = m_router->GetWorld();
    NETINFO_ITEM*                 net = static_cast<NETINFO_ITEM*>( aItem->Net() );
    const std::vector<PNS::ITEM*> connection = connectionOf( aItem );

    if( connection.empty() || !isPlain( connection ) )
    {
        m_staying.insert( aItem );
        m_staying.insert( connection.begin(), connection.end() );
        return false;
    }

    // Sizes first, as those of the net at hand are needed again
    NETINFO_ITEM* const                      currentNet = m_net;
    const std::map<int, PNS::SIZES_SETTINGS> currentSizes = m_sizes;
    DEBT                                     debt;
    bool                                     possible = resizeAs( net, connection, m_layers );

    debt.sizes = m_sizes;
    m_net = currentNet;
    m_sizes = currentSizes;

    if( possible )
    {
        debt.promise = promiseOf( NET_COPPER( world, net, islandsOf( net ) ) );

        PNS::NODE* branch = world->Branch();

        for( PNS::ITEM* item : connection )
            branch->Remove( item );

        // What nothing hangs on is a loop or a stub; what for, only its maker knows
        const auto plan = rejoin( debt.promise, NET_COPPER( branch, net, islandsOf( net ) ), debt.sizes );
        possible = plan && *plan;
        delete branch;
    }

    if( !possible )
    {
        m_staying.insert( connection.begin(), connection.end() );
        return false;
    }

    // What was promised earlier and is not kept yet counts more than how it is now
    if( auto it = m_debts.find( net ); it != m_debts.end() )
    {
        it->second.sizes = debt.sizes;
    }
    else
    {
        m_debts[net] = std::move( debt );
        m_queue.push_back( net );
    }

    RIPPED ripped = { net, {} };

    for( const std::unique_ptr<PNS::ITEM>& item : takeUp( connection ) )
    {
        if( item->Parent() )
            ripped.items.push_back( item->Parent()->m_Uuid );

        m_iface->RemoveItem( item.get() );
    }

    m_ripped.push_back( std::move( ripped ) );
    m_ripCount[net]++;
    return true;
}


bool API_ROUTER::makeRoom( const PLAN& aPlan, const std::vector<WAYPOINT>& aWaypoints, bool aVias )
{
    if( isLate() )
        return false;

    const AREAS        areas = searchAreas( aPlan, aWaypoints );
    const int          coarse = pcbIUScale.mmToIU( 0.1 );
    ROUTE_SEARCH::SPEC spec = searchSpec( aVias );
    const bool         shove = spec.mode == PNS::RM_Shove;

    if( spec.mode == PNS::RM_MarkObstacles )
        return false;

    spec.ripCost = [&]( const PNS::ITEM* aItem )
                   {
                       if( !mayTakeUp( aItem ) || m_staying.count( aItem ) )
                           return 0.0;

                       auto it = m_ripCount.find( aItem->Net() );
                       return RIP_COST * ( it == m_ripCount.end() ? 1 : 1 + it->second );
                   };

    // Those in the way of a path: only what it leads right through, or all that are too close to it
    auto inTheWay =
            [&]( const std::vector<ROUTE_SEARCH::POINT>& aPath, bool aAll )
            {
                std::vector<PNS::ITEM*> found;

                auto collect =
                        [&]( const PNS::ITEM* aHead, const SEG& aSpine )
                        {
                            PNS::NODE::OBSTACLES obstacles;
                            m_router->GetWorld()->QueryColliding( aHead, obstacles );

                            for( const PNS::OBSTACLE& obstacle : obstacles )
                            {
                                PNS::ITEM* item = obstacle.m_item->ParentPadVia() ? obstacle.m_item->ParentPadVia()
                                                                                  : obstacle.m_item;
                                int        distance = coarse;

                                if( const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( item ) )
                                    distance = segment->Seg().Distance( aSpine );
                                else if( item->OfKind( PNS::ITEM::VIA_T ) )
                                    distance = aSpine.Distance( item->Anchor( 0 ) );

                                const bool right = aAll || !shove || item->IsLocked() || distance < coarse;

                                if( right && std::find( found.begin(), found.end(), item ) == found.end() )
                                    found.push_back( item );
                            }
                        };

                for( size_t i = 1; i < aPath.size(); ++i )
                {
                    const SEG                  leg( aPath[i - 1].pos, aPath[i].pos );
                    const PNS::SIZES_SETTINGS& sizes = m_sizes.begin()->second;

                    if( aPath[i - 1].layer == aPath[i].layer )
                    {
                        PNS::SEGMENT track( leg, m_net );
                        track.SetLayer( aPath[i].layer );
                        track.SetWidth( m_sizes.at( aPath[i].layer ).TrackWidth() );
                        collect( &track, leg );
                    }
                    else
                    {
                        PNS::VIA via( leg.A, m_iface->GetViaLayerRange( sizes ), sizes.ViaDiameter(), sizes.ViaDrill(),
                                      m_net );
                        collect( &via, leg );
                        collect( via.Hole(), leg );
                    }
                }

                std::sort( found.begin(), found.end(),
                           []( const PNS::ITEM* a, const PNS::ITEM* b )
                           { return API_ROUTER_IFACE::PlaceOf( *a ) < API_ROUTER_IFACE::PlaceOf( *b ); } );
                return found;
            };

    // One at a time, as taking up a connection frees its other items
    auto ripUpAny =
            [&]( const std::vector<ROUTE_SEARCH::POINT>& aPath, bool aAll )
            {
                bool ripped = false;

                for( bool more = true; more; )
                {
                    more = false;

                    for( PNS::ITEM* item : inTheWay( aPath, aAll ) )
                    {
                        if( ripUp( item ) )
                        {
                            ripped = more = true;
                            break;
                        }
                    }
                }

                return ripped;
            };

    for( const auto& [area, step] : { std::make_pair( areas.nearby, coarse ), std::make_pair( areas.board, coarse ),
                                      std::make_pair( areas.nearby, coarse / 2 ) } )
    {
        // That a connection can't be ripped up shows only when it is tried; then there may be a way through others
        for( size_t staying = m_staying.size();; staying = m_staying.size() )
        {
            const ROUTE_SEARCH::RESULT found = findPath( ROUTE_SEARCH( *m_router, spec, area, step ), aPlan, aWaypoints, true );

            if( !found.found )
                break;

            if( ripUpAny( found.path, false ) || ripUpAny( found.path, true ) )
                return true;

            if( m_staying.size() == staying || isLate() )
                return false;
        }
    }

    return false;
}


bool API_ROUTER::layRipped()
{
    m_relaying = true;

    while( !m_queue.empty() )
    {
        NETINFO_ITEM* const net = m_queue.front();

        // By value, as it may be ripped up again meanwhile
        const DEBT debt = m_debts.at( net );
        const auto plan = rejoin( debt.promise, NET_COPPER( m_router->GetWorld(), net, islandsOf( net ) ), debt.sizes );

        if( !plan )
            return false;

        if( !*plan )
        {
            m_debts.erase( net );
            m_queue.pop_front();
            continue;
        }

        m_net = net;
        m_sizes = debt.sizes;

        while( lay( **plan, {}, true ).status != RTS_OK )
        {
            if( !makeRoom( **plan, {}, true ) )
                return false;
        }
    }

    dropIdleVias();
    return true;
}


void API_ROUTER::dropIdleVias()
{
    PNS::NODE* world = m_router->GetWorld();

    for( const VECTOR2I& pos : m_loosened )
    {
        for( PNS::ITEM* via : itemsAt( pos ) )
        {
            if( !via->OfKind( PNS::ITEM::VIA_T ) || via->Anchor( 0 ) != pos || !mayTakeUp( via ) )
                continue;

            const std::vector<NET_COPPER::ISLAND> islands = islandsOf( static_cast<NETINFO_ITEM*>( via->Net() ) );
            const NET_COPPER                      copper( world, via->Net(), islands );
            const PNS::JOINT*                     joint = world->FindJoint( pos, via );
            std::set<int>                         layers;

            if( !joint || joint->LinkCount( PNS::ITEM::SOLID_T ) > 0 )
                continue;

            for( int i = 0; i < copper.Size(); ++i )
            {
                const PNS::ITEM* item = copper.Item( i );

                if( !item )
                {
                    const NET_COPPER::ISLAND& island = copper.Island( i );

                    if( island.fill->Collide( const_cast<SHAPE*>( via->Shape( island.layer ) ) ) )
                        layers.insert( island.layer );
                }
                else if( item != via && item->Shape( item->Layers().Start() )->Collide( via->Shape( item->Layers().Start() ), 0 ) )
                {
                    layers.insert( item->Layers().Start() );
                    layers.insert( item->Layers().End() );
                }
            }

            if( layers.size() > 1 )
                continue;

            PNS::NODE* branch = world->Branch();
            branch->Remove( via );

            // Tracks may meet on its ring only
            if( NET_COPPER( branch, via->Net(), islands ).GroupCount() > copper.GroupCount() )
            {
                delete branch;
                continue;
            }

            m_iface->RemoveItem( via );
            world->Commit( branch );
            break;
        }
    }

    m_loosened.clear();
}


tl::expected<PLANE_CHECK::HARM, wxString> API_ROUTER::shorten( const std::vector<NETINFO_ITEM*>& aNets,
                                                               const LSET& aLayers, const NETINFO_ITEM* aCareful,
                                                               RESULT& aResult )
{
    constexpr int TRACK = PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T;
    const int     noticeable = pcbIUScale.mmToIU( 0.1 );

    m_relaying = true;

    if( std::optional<wxString> error = syncWorld() )
        return tl::unexpected( *error );

    lockLooseContacts();

    typedef decltype( API_ROUTER_IFACE::PlaceOf( std::declval<PNS::ITEM>() ) ) PLACE;

    PNS::NODE*      world = m_router->GetWorld();
    std::set<PLACE> done;    // tracks that were looked at

    auto keyOf = []( const PNS::ITEM* aItem ) { return API_ROUTER_IFACE::PlaceOf( *aItem ); };

    auto measure =
            [&]()
            {
                std::set<PNS::NET_HANDLE> nets;
                double                    length = 0;
                int                       vias = 0;

                for( const PNS::ITEM* item : world->AllItems() )
                    nets.insert( item->Net() );

                for( PNS::NET_HANDLE net : nets )
                {
                    if( net )
                    {
                        const NET_COPPER copper( world, net );
                        length += copper.Length();
                        vias += copper.ViaCount();
                    }
                }

                return std::make_pair( length, vias );
            };

    const auto [lengthBefore, viasBefore] = measure();

    auto costOf =
            []( const std::vector<PNS::ITEM*>& aItems )
            {
                double cost = 0;

                for( const PNS::ITEM* item : aItems )
                {
                    if( const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( item ) )
                        cost += segment->Seg().Length();
                    else if( item->OfKind( PNS::ITEM::VIA_T ) )
                        cost += VIA_WORTH;
                }

                return cost;
            };

    // Those with loose contacts, too
    auto anyLocked =
            []( const std::vector<PNS::ITEM*>& aItems )
            { return std::ranges::any_of( aItems, []( const PNS::ITEM* aItem ) { return aItem->IsLocked(); } ); };

    size_t finished = 0;

    for( NETINFO_ITEM* net : aNets )
    {
        m_judgeLater = net != aCareful;

        while( !isLate() )
        {
            // The most expensive connection not looked at yet
            const NET_COPPER        copper( world, net );
            std::vector<PNS::ITEM*> connection;
            double                  cost = 0;
            std::set<PNS::ITEM*>    seen;

            for( int i = 0; i < copper.Size(); ++i )
            {
                PNS::ITEM* item = copper.Item( i );

                if( !item->OfKind( TRACK ) || seen.count( item ) || done.count( keyOf( item ) ) || !mayTakeUp( item ) )
                    continue;

                std::vector<PNS::ITEM*> candidate = connectionOf( item );
                seen.insert( candidate.begin(), candidate.end() );

                if( costOf( candidate ) > cost )
                {
                    cost = costOf( candidate );
                    connection = std::move( candidate );
                }
            }

            if( connection.empty() )
                break;

            for( const PNS::ITEM* item : connection )
                done.insert( keyOf( item ) );

            if( !isPlain( connection ) || anyLocked( connection ) || !resizeAs( net, connection, aLayers ) )
                continue;

            std::set<PLACE> before;

            for( int i = 0; i < copper.Size(); ++i )
                before.insert( keyOf( copper.Item( i ) ) );

            const PROMISE    promise = promiseOf( NET_COPPER( world, net, islandsOf( net ) ) );
            TAKEN            taken = takeUp( connection );
            const NET_COPPER open( world, net, islandsOf( net ) );
            const auto       plan = rejoin( promise, open, m_sizes );

            if( !plan || broken( promise, open ) != 1 || lay( **plan, {}, true, cost - noticeable ).status != RTS_OK )
            {
                putBack( taken );
                continue;
            }

            for( const std::unique_ptr<PNS::ITEM>& item : taken )
                m_iface->RemoveItem( item.get() );

            // The new ones are as good as it gets for now
            const NET_COPPER after( world, net );

            for( int i = 0; i < after.Size(); ++i )
            {
                if( !before.count( keyOf( after.Item( i ) ) ) )
                    done.insert( keyOf( after.Item( i ) ) );
            }
        }

        if( m_wasLate )
            break;

        finished++;
    }

    dropIdleVias();

    const auto [length, vias] = measure();

    aResult.status = RTS_OK;
    aResult.length = length - lengthBefore;
    aResult.vias = vias - viasBefore;

    if( m_wasLate )
    {
        aResult.message = wxString::Format( _( "The time was up after %zu of %zu nets; the tracks laid by then are "
                                               "kept." ),
                                            finished, aNets.size() );
    }

    addRemark( timeRemark(), aResult );
    return m_start ? harmDone( world ) : PLANE_CHECK::HARM();
}


tl::expected<API_ROUTER::RESULT, wxString> API_ROUTER::Shorten( const std::vector<NETINFO_ITEM*>& aNets,
                                                                const LSET& aLayers, double aMaxSeconds )
{
    struct GROUP
    {
        std::vector<NETINFO_ITEM*> nets;
        bool                       careful = false;
    };

    startClock( aMaxSeconds );

    // As many fills as a try may need: with the tracks laid, and once as it was before
    auto fills = [&]() { return m_planes->KnowsBefore() ? 1 : 2; };

    // And at least as long for laying them
    if( std::optional<wxString> error = tooSlowToJudge( fills() + 1 ) )
        return tl::unexpected( *error );

    std::deque<GROUP>          todo = { { aNets } };
    std::vector<NETINFO_ITEM*> good;
    PLANE_CHECK::HARM          harm;
    PLANE_CHECK::HARM          known;       // that of the last try there was time to judge
    std::optional<RESULT>      best;
    std::optional<wxString>    error;

    // Those that did no harm, the best one last.  Each puts the global router back that it found: the last goes first
    std::vector<std::unique_ptr<API_ROUTER>> routers;

    while( !todo.empty() && !error && !harm.unknown && ( !best || secondsLeft() > 0 ) )
    {
        if( tooSlowToJudge( fills() + 1 ) )
        {
            harm.unknown = true;
            break;
        }

        const GROUP group = todo.front();
        todo.pop_front();

        std::vector<NETINFO_ITEM*> nets = good;
        nets.insert( nets.end(), group.nets.begin(), group.nets.end() );

        routers.push_back( std::make_unique<API_ROUTER>( m_board, m_commit, m_others, m_settings->Mode() ) );

        API_ROUTER&  router = *routers.back();
        const double left = secondsLeft();
        const double perFill = m_planes->SecondsLastFill();
        double       forLaying = left;

        // Half of it, but no more than the fills leave, with half as much again to spare: single steps of the router
        // are not cut short.  If they seem to take all, the machine may have been busy.
        if( perFill > 0 )
            forLaying = std::max( std::min( left / 2, left - 1.5 * fills() * perFill ), left / 3 );

        RESULT result;

        router.m_planes = m_planes;
        router.startClock( std::max( 0.0, forLaying ) );
        router.m_end = m_end;

        const auto done = router.shorten( nets, aLayers, group.careful ? group.nets.front() : nullptr, result );

        if( !done )
            error = done.error();
        else
            harm = *done;

        if( !harm.unknown )
            known = harm;

        if( !error && harm.IsNone() )
        {
            good = std::move( nets );

            if( !best || result.length < best->length )
            {
                best = std::move( result );
                continue;
            }
        }
        else if( group.nets.size() > 1 )
        {
            const auto middle = group.nets.begin() + group.nets.size() / 2;

            todo.push_front( { { middle, group.nets.end() } } );
            todo.push_front( { { group.nets.begin(), middle } } );
        }
        else if( !group.careful )
        {
            todo.push_front( { group.nets, true } );
        }

        routers.pop_back();
    }

    RESULT result;

    if( best )
    {
        result = std::move( *best );
        routers.back()->m_iface->Stage( *m_commit, result );

        if( !todo.empty() || harm.unknown )
            addRemark( _( "The time was up before all nets were done: some would cut filled zones apart." ), result );
    }
    else
    {
        const bool isKnown = !known.IsNone();

        result = refusal( isKnown ? known : harm );

        if( isKnown && harm.unknown )
        {
            addRemark( aNets.size() > 1
                               ? _( "There was no time left to find the nets that do none: name fewer at a time." )
                               : _( "There was no time left to try its connections one by one." ),
                       result );
        }

        addRemark( _( "All tracks stay as they are." ), result );
    }

    while( !routers.empty() )
        routers.pop_back();

    if( error )
        return tl::unexpected( *error );

    return result;
}
