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

#include <api/plane_check.h>

#include <algorithm>
#include <numeric>
#include <thread>

#include <api/api_router_iface.h>
#include <api/net_copper.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_algo.h>
#include <connectivity/connectivity_data.h>
#include <project/net_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_item.h>
#include <drc/drc_provider.h>
#include <drc/drc_rule.h>
#include <footprint.h>
#include <ki_exception.h>
#include <geometry/shape_poly_tri_index.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <router/pns_solid.h>
#include <widgets/progress_reporter_base.h>
#include <zone.h>
#include <zone_filler.h>


/// The DRC providers are there once for the whole program and work for the engine that was set up last.
struct PROVIDERS_LOAN
{
    PROVIDERS_LOAN( DRC_ENGINE* aOwner ) :
            m_owner( aOwner )
    {
    }

    ~PROVIDERS_LOAN()
    {
        for( DRC_PROVIDER* provider : DRC_PROVIDER_REGISTRY::Instance().GetTestProviders() )
            provider->SetDRCEngine( m_owner );
    }

    DRC_ENGINE* m_owner;
};


/// Breaks the filler off when the time is up.
class TIMEKEEPER : public PROGRESS_REPORTER_BASE
{
public:
    TIMEKEEPER( PLANE_CHECK::TIME aEnd ) :
            PROGRESS_REPORTER_BASE( 1 ),
            m_least( std::chrono::steady_clock::now() + PLANE_CHECK::s_leastPerFill ),
            m_end( aEnd )
    {
    }

    bool IsCancelled() const override { return std::chrono::steady_clock::now() > m_end; }

private:
    bool updateUI() override
    {
        std::this_thread::sleep_until( std::min( m_least, m_end ) );
        return true;
    }

    const PLANE_CHECK::TIME m_least;
    const PLANE_CHECK::TIME m_end;
};


/// How long the last fill of a board took, by the board's id
static std::map<KIID, double> s_secondsPerFill;


PLANE_CHECK::PLANE_CHECK( BOARD* aBoard, BOARD_COMMIT* aCommit, const API_ROUTER_IFACE* aIface ) :
        m_board( aBoard ),
        m_commit( aCommit ),
        m_iface( aIface )
{
}


PLANE_CHECK::PARTITION PLANE_CHECK::partitionOf( PNS::NODE* aNode, NETINFO_ITEM* aNet,
                                                 const std::vector<PIECE>& aPieces ) const
{
    const NET_COPPER   copper( aNode, aNet );
    const int          items = copper.Size();
    std::vector<int>   parent( items + aPieces.size() );
    std::vector<BOX2I> boxes;
    PARTITION          partition;

    std::iota( parent.begin(), parent.end(), 0 );

    auto root =
            [&]( int aIndex )
            {
                while( parent[aIndex] != aIndex )
                    aIndex = parent[aIndex] = parent[parent[aIndex]];

                return aIndex;
            };

    for( int i = 0; i < items; ++i )
        parent[i] = copper.Group( i );

    for( const PIECE& piece : aPieces )
        boxes.push_back( piece.shape.BBox() );

    for( size_t p = 0; p < aPieces.size(); ++p )
    {
        const int layer = m_iface->GetPNSLayerFromBoardLayer( aPieces[p].layer );

        // SHAPE_POLY_SET::Collide() takes these for most pads, but hashes all of the polygon for each, to see if they are
        // up to date
        std::vector<std::unique_ptr<SHAPE_POLY_SET::TRIANGULATED_POLYGON>> triangles;
        std::unique_ptr<TRIANGULATION_INDEX>                               index;

        auto collides =
                [&]( const SHAPE* aShape )
                {
                    if( aShape->Type() == SH_SEGMENT || aShape->Type() == SH_CIRCLE )
                        return aPieces[p].shape.Collide( aShape, 0 );

                    if( !index )
                    {
                        SHAPE_POLY_SET& fill = *aPieces[p].fill;
                        fill.CacheTriangulation();

                        for( unsigned int t = 0; t < fill.TriangulatedPolyCount(); ++t )
                        {
                            const SHAPE_POLY_SET::TRIANGULATED_POLYGON& polygon = *fill.TriangulatedPolygon( t );

                            if( polygon.GetSourceOutlineIndex() == aPieces[p].outline )
                                triangles.push_back( std::make_unique<SHAPE_POLY_SET::TRIANGULATED_POLYGON>( polygon ) );
                        }

                        index = std::make_unique<TRIANGULATION_INDEX>( triangles );
                    }

                    return AnyTriangleHit( index.get(), triangles, aShape );
                };

        for( int i = 0; i < items; ++i )
        {
            const PNS::ITEM* item = copper.Item( i );

            if( root( i ) != root( items + p ) && item->Layers().Overlaps( layer )
                && item->Shape( layer )->BBox().Intersects( boxes[p] )
                && collides( item->Shape( layer ) ) )
            {
                parent[root( i )] = root( items + p );
            }
        }

        // Zones of one net that border on each other; pieces of one zone don't
        for( size_t q = p + 1; q < aPieces.size(); ++q )
        {
            if( aPieces[p].layer == aPieces[q].layer && aPieces[p].zone != aPieces[q].zone
                && root( items + p ) != root( items + q )
                && boxes[p].Intersects( boxes[q] ) && aPieces[p].shape.Collide( &aPieces[q].shape, 0 ) )
            {
                parent[root( items + p )] = root( items + q );
            }
        }
    }

    for( int i = 0; i < items; ++i )
    {
        if( const std::optional<NET_COPPER::KEY> key = copper.Key( i ) )
            partition[*key] = root( i );
    }

    return partition;
}


void PLANE_CHECK::addPieces( const std::shared_ptr<SHAPE_POLY_SET>& aFill, PCB_LAYER_ID aLayer, const ZONE* aZone,
                             std::vector<PIECE>& aPieces )
{
    for( int i = 0; i < aFill->OutlineCount(); ++i )
        aPieces.push_back( { aFill->UnitSet( i ), aLayer, aZone, aFill, i } );
}


std::vector<PLANE_CHECK::PIECE> PLANE_CHECK::piecesOf( const std::vector<ZONE*>& aZones, int aNetCode )
{
    std::vector<PIECE> pieces;

    for( const ZONE* zone : aZones )
    {
        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
        {
            if( zone->GetNetCode() == aNetCode && zone->HasFilledPolysForLayer( layer ) )
                addPieces( zone->GetFilledPolysList( layer ), layer, zone, pieces );
        }
    }

    return pieces;
}


bool PLANE_CHECK::isParted( const PARTITION& aBefore, const PARTITION& aAfter )
{
    std::map<int, int> now;     // where the first pad of a set is

    for( const auto& [pad, group] : aBefore )
    {
        if( auto it = aAfter.find( pad );
            it != aAfter.end() && now.try_emplace( group, it->second ).first->second != it->second )
        {
            return true;
        }
    }

    return false;
}


int PLANE_CHECK::ReachOf( const THERMAL& aThermal, int aTrackWidth ) const
{
    const auto& [padId, zoneId, layer] = aThermal;
    const PAD*  pad = static_cast<const PAD*>( m_board->ResolveItem( padId ) );
    const ZONE* zone = static_cast<const ZONE*>( m_board->ResolveItem( zoneId ) );

    // Not the zone's own gap, as a rule may set another
    const DRC_CONSTRAINT gap = m_board->GetDesignSettings().m_DRCEngine->EvalRules( THERMAL_RELIEF_GAP_CONSTRAINT, pad,
                                                                                   zone, layer );

    // The filler leaves out what is narrower than the zone's minimum
    return pad->GetBoundingRadius() + gap.GetValue().Min() + zone->GetMinThickness()
           + zone->GetOwnClearance( layer ) + aTrackWidth / 2;
}


double PLANE_CHECK::SecondsPerFill() const
{
    // Boards from 60'000 corners to 1.3 million took 5 to 18 us for each, with eight cores
    constexpr double SECONDS_PER_CORNER = 20e-6;
    constexpr int    CORNERS_PER_ITEM = 16;

    size_t corners = 0;
    bool   any = false;

    for( const ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() || zone->IsTeardropArea() )
            continue;

        const LSET layers = zone->GetLayerSet() & LSET::AllCuMask();

        for( PCB_LAYER_ID layer : layers )
        {
            any = true;

            // One that was never filled has an empty list
            if( zone->IsFilled() && zone->HasFilledPolysForLayer( layer ) )
            {
                corners += zone->GetFilledPolysList( layer )->TotalVertices();
                continue;
            }

            const BOX2I box = zone->GetBoundingBox();

            auto isInside =
                    [&]( const BOARD_ITEM* aItem )
                    { return aItem->IsOnLayer( layer ) && aItem->GetBoundingBox().Intersects( box ); };

            corners += CORNERS_PER_ITEM * ( std::ranges::count_if( m_board->GetPads(), isInside )
                                            + std::ranges::count_if( m_board->Tracks(), isInside ) );
        }
    }

    if( !any )
        return 0;

    const auto   it = s_secondsPerFill.find( m_board->m_Uuid );
    const double guess = corners * SECONDS_PER_CORNER;

    return it != s_secondsPerFill.end() ? std::min( it->second, guess ) : guess;
}


double PLANE_CHECK::SecondsLastFill() const
{
    const auto it = s_secondsPerFill.find( m_board->m_Uuid );
    return it != s_secondsPerFill.end() ? it->second : SecondsPerFill();
}


PLANE_CHECK::HARM PLANE_CHECK::Judge( PNS::NODE* aWorld, PNS::NODE* aNode, const MOVE& aMove, TIME aEnd )
{
    PNS::NODE::ITEM_VECTOR  removed;
    PNS::NODE::ITEM_VECTOR  added;
    std::set<NETINFO_ITEM*> changed;
    HARM                    harm;

    auto fill =
            [&]( PNS::NODE* aBranch, const MOVE& aStep ) -> std::optional<FILLED>
            {
                const double needed = SecondsPerFill();
                const auto   now = std::chrono::steady_clock::now();

                // Next to nothing to do
                if( needed == 0 )
                    return fillCopy( aWorld, aBranch, removed, added, aStep, TIME::max() );

                if( needed > std::chrono::duration<double>( aEnd - now ).count() )
                    return std::nullopt;

                return fillCopy( aWorld, aBranch, removed, added, aStep, aEnd );
            };

    aNode->GetUpdatedItems( removed, added );

    for( const PNS::NODE::ITEM_VECTOR* items : { &removed, &added } )
    {
        for( const PNS::ITEM* item : *items )
        {
            if( NETINFO_ITEM* net = static_cast<NETINFO_ITEM*>( item->Net() ); net && net->GetNetCode() > 0 )
                changed.insert( net );
        }
    }

    const std::optional<FILLED> after = fill( aNode, aMove );

    if( !after )
    {
        harm.unknown = true;
        return harm;
    }

    harm.starved = after->starved;

    for( const auto& [net, partition] : after->partitions )
    {
        const auto isElsewhere = [&]( const auto& aPad ) { return aPad.second != partition.begin()->second; };

        if( std::ranges::any_of( partition, isElsewhere ) )
            harm.parted.insert( net );
    }

    // Nets without zones hang together by their tracks alone
    std::set<NETINFO_ITEM*> cut;

    for( NETINFO_ITEM* net : changed )
    {
        if( !after->partitions.contains( net )
            && isParted( partitionOf( aWorld, net, {} ), partitionOf( aNode, net, {} ) ) )
        {
            cut.insert( net );
        }
    }

    if( harm.IsNone() )
    {
        harm.parted = std::move( cut );
        return harm;
    }

    // It may have been so before.  Not by the fills that are there: they may be old
    if( !m_before )
    {
        removed.clear();
        added.clear();
        m_before = fill( aWorld, {} );
    }

    if( !m_before )
    {
        harm.unknown = true;
        return harm;
    }

    std::erase_if( harm.parted,
                   [&]( NETINFO_ITEM* aNet )
                   { return !isParted( m_before->partitions.at( aNet ), after->partitions.at( aNet ) ); } );
    std::erase_if( harm.starved, [&]( const THERMAL& aThermal ) { return m_before->starved.contains( aThermal ); } );
    harm.parted.merge( cut );

    return harm;
}


std::set<PLANE_CHECK::THERMAL> PLANE_CHECK::starvedOf( BOARD& aBoard )
{
    std::set<THERMAL> starved;
    DRC_ENGINE*       engine = aBoard.GetDesignSettings().m_DRCEngine.get();

    // What DRC_CACHE_GENERATOR prepares for this provider
    for( ZONE* zone : aBoard.Zones() )
    {
        if( zone->GetIsRuleArea() || !zone->IsOnCopperLayer() )
            continue;

        aBoard.m_DRCCopperZones.push_back( zone );

        for( PCB_LAYER_ID layer : zone->GetLayerSet() )
            aBoard.m_ZoneIsolatedIslandsMap[zone][layer] = ISOLATED_ISLANDS();
    }

    aBoard.GetConnectivity()->Build( &aBoard );
    aBoard.GetConnectivity()->FillIsolatedIslandsMap( aBoard.m_ZoneIsolatedIslandsMap, true );

    engine->SetViolationHandler(
            [&]( const std::shared_ptr<DRC_ITEM>& aItem, const VECTOR2I&, int aLayer, const std::function<void( PCB_MARKER* )>& )
            {
                starved.insert( { aItem->GetAuxItemID(), aItem->GetMainItemID(), ToLAYER_ID( aLayer ) } );
            } );

    for( DRC_PROVIDER* provider : DRC_PROVIDER_REGISTRY::Instance().GetTestProviders() )
    {
        if( provider->GetName() == wxS( "zone connections" ) )
            provider->Run();
    }

    engine->ClearViolationHandler();
    return starved;
}


std::optional<PLANE_CHECK::FILLED> PLANE_CHECK::fillCopy( PNS::NODE* aWorld, PNS::NODE* aNode,
                                                          const PNS::NODE::ITEM_VECTOR& aRemoved,
                                                          const PNS::NODE::ITEM_VECTOR& aAdded, const MOVE& aMove,
                                                          TIME aEnd )
{
    const auto started = std::chrono::steady_clock::now();

    // Without a project, view, listeners or undo list: nobody else knows of it
    BOARD                  copy;
    BOARD_DESIGN_SETTINGS& settings = copy.GetDesignSettings();
    PROVIDERS_LOAN         loan( m_board->GetDesignSettings().m_DRCEngine.get() );

    settings = m_board->GetDesignSettings();
    copy.SetCopperLayerCount( m_board->GetCopperLayerCount() );
    copy.SetEnabledLayers( m_board->GetEnabledLayers() );

    std::map<int, NETINFO_ITEM*> nets;

    for( NETINFO_ITEM* net : m_board->GetNetInfo() )
    {
        if( net->GetNetCode() > 0 )
            nets[net->GetNetCode()] = net;
    }

    // Everything finds its net by the code it has on the original board, but a board gives out the codes in the order
    // in which nets are added: hence in that order, and with a stand-in for each code that is not in use
    for( int code = 1; !nets.empty() && code <= nets.rbegin()->first; ++code )
    {
        const auto     it = nets.find( code );
        const wxString name = it == nets.end() ? wxString::Format( wxS( "\x01%d" ), code ) : it->second->GetNetname();
        NETINFO_ITEM*  added = new NETINFO_ITEM( &copy, name, code );

        copy.Add( added );
        added->SetNetClass( settings.m_NetSettings->GetEffectiveNetClass( name ) );
        wxASSERT( added->GetNetCode() == code );
    }

    auto add =
            [&]( const BOARD_ITEM* aItem )
            {
                BOARD_ITEM* item = static_cast<BOARD_ITEM*>( aItem->Clone() );

                auto adopt =
                        [&]( BOARD_ITEM* aPart )
                        {
                            aPart->SetParentGroup( nullptr );

                            // The net still is the one of the original board
                            if( BOARD_CONNECTED_ITEM* connected = dynamic_cast<BOARD_CONNECTED_ITEM*>( aPart ) )
                                connected->SetNet( copy.FindNet( connected->GetNetCode() ) );
                        };

                item->SetParent( &copy );
                adopt( item );
                item->RunOnChildren( adopt, RECURSE_MODE::RECURSE );
                copy.Add( item, ADD_MODE::APPEND, true );
            };

    auto isThere =
            [&]( const BOARD_ITEM* aItem )
            { return ( m_commit->GetStatus( const_cast<BOARD_ITEM*>( aItem ) ) & CHT_TYPE ) != CHT_REMOVE; };

    for( const ZONE* zone : m_board->Zones() )
    {
        if( isThere( zone ) && !zone->IsTeardropArea() )
            add( zone );
    }

    for( const BOARD_ITEM* drawing : m_board->Drawings() )
    {
        if( isThere( drawing ) )
            add( drawing );
    }

    for( const FOOTPRINT* footprint : m_board->Footprints() )
    {
        if( isThere( footprint ) )
            add( footprint );
    }

    for( const auto& [item, change] : m_commit->StagedItems() )
    {
        if( change != CHT_ADD || !item->IsBOARD_ITEM() )
            continue;

        switch( item->Type() )
        {
        // The router has them
        case PCB_TRACE_T:
        case PCB_ARC_T:
        case PCB_VIA_T:

        // No copper of their own, and a copy would still point to what is on the original board
        case PCB_NETINFO_T:
        case PCB_GROUP_T:
        case PCB_GENERATOR_T:
        case PCB_MARKER_T:
        case PCB_CONSTRAINT_T:
            break;

        default:
            add( static_cast<BOARD_ITEM*>( item ) );
            break;
        }
    }

    for( FOOTPRINT* footprint : copy.Footprints() )
    {
        if( std::ranges::any_of( aMove.footprints,
                                 [&]( const FOOTPRINT* aMoved ) { return aMoved->m_Uuid == footprint->m_Uuid; } ) )
        {
            footprint->Move( aMove.offset );
        }
    }

    // Tracks as the router has them
    const std::set<PNS::ITEM*> gone( aRemoved.begin(), aRemoved.end() );
    std::vector<PNS::ITEM*>    tracks( aAdded.begin(), aAdded.end() );

    for( PNS::ITEM* item : aWorld->AllItems() )
    {
        if( !gone.count( item ) )
            tracks.push_back( item );
    }

    for( const PNS::ITEM* item : tracks )
    {
        std::unique_ptr<PCB_TRACK> track = item->IsVirtual() ? nullptr : m_iface->StandInFor( *item );

        if( !track )
            continue;

        track->ClearFlags( ROUTER_TRANSIENT );
        track->SetParent( &copy );
        track->SetNet( item->Net() ? copy.FindNet( static_cast<NETINFO_ITEM*>( item->Net() )->GetNetCode() ) : nullptr );
        copy.Add( track.release(), ADD_MODE::APPEND, true );
    }

    settings.m_DRCEngine = std::make_shared<DRC_ENGINE>( &copy, &settings );

    try
    {
        settings.m_DRCEngine->InitEngine( wxFileName( m_board->GetDesignRulesPath() ) );
    }
    catch( PARSE_ERROR& )
    {
        // The board does without them too then: InitEngine() has loaded the implicit ones
    }

    copy.BuildConnectivity();

    std::vector<ZONE*> zones( copy.Zones().begin(), copy.Zones().end() );
    ZONE_FILLER        filler( &copy, nullptr );
    TIMEKEEPER         timekeeper( aEnd );

    auto secondsSoFar =
            [&]() { return std::chrono::duration<double>( std::chrono::steady_clock::now() - started ).count(); };

    filler.SetProgressReporter( &timekeeper );

    if( !filler.Fill( zones ) )
    {
        double& known = s_secondsPerFill[m_board->m_Uuid];

        known = std::max( known, secondsSoFar() );
        m_secondsSpent += secondsSoFar();
        return std::nullopt;
    }

    FILLED filled;

    for( const ZONE* zone : zones )
    {
        if( !zone->GetIsRuleArea() && zone->GetNetCode() > 0 )
            filled.partitions.try_emplace( nets.at( zone->GetNetCode() ) );
    }

    for( auto& [net, partition] : filled.partitions )
        partition = partitionOf( aNode, net, piecesOf( zones, net->GetNetCode() ) );

    if( !m_board->GetDesignSettings().Ignore( DRCE_STARVED_THERMAL ) )
        filled.starved = starvedOf( copy );

    s_secondsPerFill[m_board->m_Uuid] = secondsSoFar();
    m_secondsSpent += secondsSoFar();
    return filled;
}
