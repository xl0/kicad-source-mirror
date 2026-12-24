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

#include <api/api_router.h>

#include <algorithm>
#include <limits>
#include <numeric>
#include <set>

#include <base_units.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_algo.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/connectivity_items.h>
#include <footprint.h>
#include <geometry/shape_circle.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <router/pns_arc.h>
#include <router/pns_drag_algo.h>
#include <router/pns_joint.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_placement_algo.h>
#include <router/pns_router.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>
#include <router/time_limit.h>
#include <zone.h>

using namespace kiapi::board::commands;


/// The editor's interface to the board without its view and tool, and with the changes held back until they are wanted
class API_ROUTER_IFACE : public PNS_KICAD_IFACE
{
public:
    API_ROUTER_IFACE( const BOARD_COMMIT& aStaged ) :
            m_staged( aStaged )
    {
    }

    void EraseView() override {}
    bool IsAnyLayerVisible( const PNS_LAYER_RANGE& aLayer ) const override { return true; }
    bool IsItemVisible( const PNS::ITEM* aItem ) const override { return true; }
    void HideItem( PNS::ITEM* aItem ) override {}
    void DisplayItem( const PNS::ITEM* aItem, int aClearance, bool aEdit, int aFlags ) override {}
    void DisplayPathLine( const SHAPE_LINE_CHAIN& aLine, int aImportance ) override {}
    void DisplayRatline( const SHAPE_LINE_CHAIN& aRatline, PNS::NET_HANDLE aNet ) override {}
    void UpdateNet( PNS::NET_HANDLE aNet ) override {}
    EDA_UNITS GetUnits() const override { return EDA_UNITS::MM; }

    void AddItem( PNS::ITEM* aItem ) override { keep( aItem, m_added ); }
    void UpdateItem( PNS::ITEM* aItem ) override { keep( aItem, m_updated ); }
    void RemoveItem( PNS::ITEM* aItem ) override { keep( aItem, m_removed ); }
    void Commit() override {}

    /// Put what the router has committed into aCommit.
    void Stage( BOARD_COMMIT& aCommit, API_ROUTER::RESULT& aResult )
    {
        struct LOAN
        {
            LOAN( std::unique_ptr<BOARD_COMMIT>& aHolder, BOARD_COMMIT& aLent ) :
                    m_holder( aHolder )
            {
                m_holder.reset( &aLent );
            }

            ~LOAN() { (void) m_holder.release(); }

            std::unique_ptr<BOARD_COMMIT>& m_holder;
        };

        LOAN                     loan( m_commit, aCommit );
        std::vector<BOARD_ITEM*> discarded;

        for( const std::unique_ptr<PNS::ITEM>& item : m_removed )
        {
            BOARD_ITEM* parent = item->Parent();

            if( !item->OfKind( PNS::ITEM::SOLID_T ) )
                aResult.removed.push_back( parent->m_Uuid );

            // One that was added in this same commit is freed, once nothing asks for its group or mask any more
            if( !item->OfKind( PNS::ITEM::SOLID_T ) && ( aCommit.GetStatus( parent ) & CHT_TYPE ) == CHT_ADD )
            {
                if( EDA_GROUP* group = parent->GetParentGroup() )
                    m_itemGroups[parent] = group;

                m_removedItems.insert( parent );
                discarded.push_back( parent );
            }
            else
            {
                PNS_KICAD_IFACE::RemoveItem( item.get() );
            }
        }

        for( const std::unique_ptr<PNS::ITEM>& item : m_added )
        {
            PNS_KICAD_IFACE::AddItem( item.get() );

            if( !item->OfKind( PNS::ITEM::SOLID_T ) )
                aResult.created.push_back( item->Parent() );
        }

        std::set<BOARD_ITEM*> moved;

        for( const std::unique_ptr<PNS::ITEM>& item : m_updated )
        {
            PNS_KICAD_IFACE::UpdateItem( item.get() );

            if( !item->OfKind( PNS::ITEM::SOLID_T ) )
                aResult.updated.push_back( item->Parent() );
        }

        for( const auto& [pad, offset] : m_fpOffsets )
            moved.insert( pad->GetParentFootprint() );

        aResult.updated.insert( aResult.updated.end(), moved.begin(), moved.end() );

        stageMovesAndGroups( nullptr );

        for( BOARD_ITEM* item : discarded )
            aCommit.RemoveOrDiscard( item );

        m_removed.clear();
        m_added.clear();
        m_updated.clear();
    }

protected:
    void adjustSyncedItems( std::vector<BOARD_ITEM*>& aDrawings, std::vector<ZONE*>& aZones,
                            std::vector<FOOTPRINT*>& aFootprints, std::vector<PCB_TRACK*>& aTracks ) const override
    {
        std::set<EDA_ITEM*> removed;

        for( const auto& [item, change] : m_staged.StagedItems() )
        {
            if( ( change & CHT_TYPE ) == CHT_REMOVE )
                removed.insert( item );

            if( change != CHT_ADD || !item->IsBOARD_ITEM() )
                continue;

            switch( item->Type() )
            {
            case PCB_ZONE_T:      aZones.push_back( static_cast<ZONE*>( item ) );          break;
            case PCB_FOOTPRINT_T: aFootprints.push_back( static_cast<FOOTPRINT*>( item ) ); break;
            case PCB_TRACE_T:
            case PCB_ARC_T:
            case PCB_VIA_T:       aTracks.push_back( static_cast<PCB_TRACK*>( item ) );    break;
            default:              aDrawings.push_back( static_cast<BOARD_ITEM*>( item ) ); break;
            }
        }

        auto isRemoved = [&]( EDA_ITEM* aItem ) { return removed.count( aItem ) > 0; };

        std::erase_if( aDrawings, isRemoved );
        std::erase_if( aZones, isRemoved );
        std::erase_if( aFootprints, isRemoved );
        std::erase_if( aTracks, isRemoved );
    }

private:
    static void keep( const PNS::ITEM* aItem, std::vector<std::unique_ptr<PNS::ITEM>>& aList )
    {
        // Holes come along as items of their own, but the board has them as part of their via or pad
        if( aItem->OfKind( PNS::ITEM::HOLE_T ) )
            return;

        aList.emplace_back( aItem->Clone() );

        // A lock of lockLooseContacts() is not for the board
        const BOARD_ITEM* source = aItem->Parent() ? aItem->Parent() : aItem->GetSourceItem();

        if( !source || !source->IsLocked() )
            aList.back()->Unmark( PNS::MK_LOCKED );
    }

    const BOARD_COMMIT& m_staged;

    // Copies, as the router frees its own
    std::vector<std::unique_ptr<PNS::ITEM>> m_removed;
    std::vector<std::unique_ptr<PNS::ITEM>> m_added;
    std::vector<std::unique_ptr<PNS::ITEM>> m_updated;
};


/// The router code finds the one router through a global, which belongs to the editor's tool, if there is one.
struct API_ROUTER::SINGLETON
{
    PNS::ROUTER* previous = PNS::ROUTER::GetInstance();

    ~SINGLETON() { PNS::ROUTER::SetInstance( previous ); }
};


API_ROUTER::API_ROUTER( BOARD* aBoard, BOARD_COMMIT* aCommit, PNS::PNS_MODE aMode ) :
        m_board( aBoard ),
        m_commit( aCommit ),
        m_iface( std::make_unique<API_ROUTER_IFACE>( *aCommit ) ),
        m_settings( std::make_unique<PNS::ROUTING_SETTINGS>( nullptr, "" ) ),
        m_singleton( std::make_unique<SINGLETON>() ),
        m_router( std::make_unique<PNS::ROUTER>() )
{
    m_iface->SetBoard( aBoard );

    // Led along a path, the router need not find a long way around by itself, which takes it seconds among many pads.  The
    // other settings are after Load(), which resets them.
    m_settings->Set<int>( "walkaround_iteration_limit", 10 );
    m_settings->Load();
    m_settings->SetMode( aMode );
    m_settings->SetAllowDRCViolations( aMode == PNS::RM_MarkObstacles );
    m_settings->SetFixAllSegments( true );
    m_settings->SetFreeAngleMode( false );

    m_router->SetInterface( m_iface.get() );
    m_router->LoadSettings( m_settings.get() );
    m_router->SetMode( PNS::PNS_MODE_ROUTE_SINGLE );
}


API_ROUTER::~API_ROUTER()
{
    m_router->StopRouting();
    m_router.reset();
}


PCB_LAYER_ID API_ROUTER::boardLayer( int aLayer ) const
{
    return m_iface->GetBoardLayerFromPNSLayer( aLayer );
}


std::optional<wxString> API_ROUTER::syncWorld()
{
    // The sync shows a dialog for one of these, and goes on without it
    auto malformed =
            []( ZONE* aZone )
            {
                if( !aZone->GetIsRuleArea() || !aZone->HasKeepoutParametersSet() )
                    return false;

                aZone->Outline()->CacheTriangulation();
                return !aZone->Outline()->IsTriangulationUpToDate();
            };

    bool ok = std::none_of( m_board->Zones().begin(), m_board->Zones().end(), malformed );

    for( FOOTPRINT* footprint : m_board->Footprints() )
        ok &= std::none_of( footprint->Zones().begin(), footprint->Zones().end(), malformed );

    if( !ok )
        return _( "The outline of a rule area crosses itself; the router can't work with it." );

    m_router->SyncWorld();
    return std::nullopt;
}


void API_ROUTER::lockLooseContacts()
{
    PNS::NODE* world = m_router->GetWorld();

    // Whether two items hang together by joints, over a few items at most.  Short segments of a wide track overlap others
    // of the same track than their neighbours.
    auto joined =
            [&]( const PNS::ITEM* aItem, const PNS::ITEM* aOther )
            {
                std::set<const PNS::ITEM*> seen = { aItem };
                std::vector<const PNS::ITEM*> front = { aItem };

                for( int hop = 0; hop < 4; ++hop )
                {
                    std::vector<const PNS::ITEM*> next;

                    for( const PNS::ITEM* item : front )
                    {
                        for( int i = 0; i < item->AnchorCount(); ++i )
                        {
                            const PNS::JOINT* joint = world->FindJoint( item->Anchor( i ), item );

                            if( !joint )
                                continue;

                            for( const PNS::ITEM* linked : joint->LinkList() )
                            {
                                if( linked == aOther )
                                    return true;

                                if( seen.insert( linked ).second )
                                    next.push_back( linked );
                            }
                        }
                    }

                    front = std::move( next );
                }

                return false;
            };

    for( PNS::ITEM* item : world->AllItems() )
    {
        if( !item->Net() || !item->IsRoutable() || item->IsVirtual()
            || !item->OfKind( PNS::ITEM::SOLID_T | PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T ) )
        {
            continue;
        }

        for( int i = 0; i < item->AnchorCount(); ++i )
        {
            const PNS::ITEM_SET hit = world->HitTest( item->Anchor( i ) );

            for( PNS::ITEM* other : hit.CItems() )
            {
                if( other == item || other->Net() != item->Net() || !other->Layers().Overlaps( item->Layers() )
                    || !other->OfKind( PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T )
                    || joined( item, other ) )
                {
                    continue;
                }

                other->Mark( other->Marker() | PNS::MK_LOCKED );

                if( item->OfKind( PNS::ITEM::VIA_T ) )
                    item->Mark( item->Marker() | PNS::MK_LOCKED );
            }
        }
    }
}


void API_ROUTER::splitUnderVias( PNS::NODE* aNode ) const
{
    PNS::NODE::ITEM_VECTOR removed;
    PNS::NODE::ITEM_VECTOR added;

    aNode->GetUpdatedItems( removed, added );

    for( const PNS::ITEM* via : added )
    {
        if( !via->OfKind( PNS::ITEM::VIA_T ) || via->Net() != m_net )
            continue;

        const VECTOR2I      pos = via->Anchor( 0 );
        const PNS::ITEM_SET hit = aNode->HitTest( pos );

        for( PNS::ITEM* item : hit.CItems() )
        {
            if( !item->OfKind( PNS::ITEM::SEGMENT_T ) || item->Net() != m_net )
                continue;

            const SEG seg = static_cast<PNS::SEGMENT*>( item )->Seg();

            if( seg.A == pos || seg.B == pos || seg.Distance( pos ) > 100 )
                continue;

            for( const VECTOR2I& end : { seg.A, seg.B } )
            {
                std::unique_ptr<PNS::SEGMENT> half = PNS::Clone( *static_cast<PNS::SEGMENT*>( item ) );
                half->SetEnds( end, pos );
                aNode->Add( std::move( half ), true );
            }

            aNode->Remove( item );
        }
    }
}


std::vector<PNS::ITEM*> API_ROUTER::itemsAt( const VECTOR2I& aPos ) const
{
    const PNS::ITEM_SET     hit = m_router->GetWorld()->HitTest( aPos );
    std::vector<PNS::ITEM*> found;

    for( PNS::ITEM* item : hit.CItems() )
    {
        if( item->IsRoutable() && !item->IsVirtual() && item->Net()
            && item->OfKind( PNS::ITEM::SOLID_T | PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T )
            && ( !m_net || item->Net() == m_net ) )
        {
            found.push_back( item );
        }
    }

    return found;
}


PNS::ITEM* API_ROUTER::addAnchor( const VECTOR2I& aPos, int aLayer )
{
    auto shape = std::make_unique<PCB_SHAPE>( m_board, SHAPE_T::CIRCLE );
    shape->SetLayer( boardLayer( aLayer ) );
    shape->SetNet( m_net );

    auto solid = std::make_unique<PNS::SOLID>();
    solid->SetShape( new SHAPE_CIRCLE( { 0, 0 }, m_sizes.at( aLayer ).TrackWidth() / 2 ) );
    solid->SetPos( aPos );      // moves the shape too
    solid->SetLayer( aLayer );
    solid->SetNet( m_net );
    solid->SetParent( shape.get() );

    PNS::ITEM* anchor = solid.get();
    m_router->GetWorld()->Add( std::move( solid ) );
    m_anchors.push_back( std::move( shape ) );
    return anchor;
}


std::optional<wxString> API_ROUTER::resolveNet( const CONNECTION& aConnection )
{
    std::vector<const END*> ends = { &aConnection.start };

    if( aConnection.end )
        ends.push_back( &*aConnection.end );

    m_net = aConnection.net;

    auto take =
            [&]( NETINFO_ITEM* aNet ) -> bool
            {
                if( !m_net )
                    m_net = aNet;

                return m_net == aNet;
            };

    for( const END* end : ends )
    {
        if( !end->item )
            continue;

        if( !end->item->IsConnected() || ( end->item->GetLayerSet() & LSET::AllCuMask() ).none() )
            return _( "An end of the connection is not a copper item with a net." );

        if( !take( static_cast<BOARD_CONNECTED_ITEM*>( end->item )->GetNet() ) )
            return _( "The two ends of the connection are on different nets." );
    }

    for( const END* end : ends )
    {
        if( end->item || m_net )
            continue;

        if( std::vector<PNS::ITEM*> items = itemsAt( *end->position ); !items.empty() )
            m_net = static_cast<NETINFO_ITEM*>( items.front()->Net() );
    }

    if( !m_net || m_net->GetNetCode() <= 0 )
        return _( "There is no net at either end; name one." );

    return std::nullopt;
}


std::optional<wxString> API_ROUTER::resolveSizes( const CONNECTION& aConnection, const VECTOR2I& aPos )
{
    const BOARD_DESIGN_SETTINGS& bds = m_board->GetDesignSettings();
    PNS::RULE_RESOLVER*          rules = m_iface->GetRuleResolver();

    auto choose =
            [&]( PNS::CONSTRAINT_TYPE aType, const PNS::ITEM& aItem, int aLayer, std::optional<int> aGiven,
                 int aBoardMin, const wxString& aWhat, int& aValue ) -> std::optional<wxString>
            {
                PNS::CONSTRAINT constraint;
                const bool      found = rules->QueryConstraint( aType, &aItem, nullptr, aLayer, &constraint );
                const int       min = std::max( aBoardMin, found ? constraint.m_Value.Min() : 0 );
                const int       max = found && constraint.m_Value.HasMax() ? constraint.m_Value.Max()
                                                                           : std::numeric_limits<int>::max();

                aValue = aGiven.value_or( std::max( min, found ? constraint.m_Value.PinnedOpt() : 0 ) );

                if( aValue >= min && aValue <= max )
                    return std::nullopt;

                return wxString::Format( _( "The design rules allow no %s of %g mm (the limit is %g mm)." ), aWhat,
                                         pcbIUScale.IUTomm( aValue ),
                                         pcbIUScale.IUTomm( aValue < min ? min : max ) );
            };

    for( PCB_LAYER_ID boardId : aConnection.layers )
    {
        const int           layer = m_iface->GetPNSLayerFromBoardLayer( boardId );
        PNS::SIZES_SETTINGS sizes;
        int                 value = 0;

        sizes.SetViaType( VIATYPE::THROUGH );
        m_iface->ImportSizes( sizes, nullptr, layer, m_net, aPos );

        PNS::SEGMENT track( SEG( aPos, aPos ), m_net );
        track.SetLayer( layer );

        if( auto error = choose( PNS::CONSTRAINT_TYPE::CT_WIDTH, track, layer, aConnection.trackWidth,
                                 bds.m_TrackMinWidth, _( "track width" ), value ) )
        {
            return error;
        }

        sizes.SetTrackWidth( value );
        sizes.SetTrackWidthIsExplicit( true );

        PNS::VIA via;
        via.SetPos( aPos );
        via.SetNet( m_net );
        via.SetViaType( VIATYPE::THROUGH );

        if( auto error = choose( PNS::CONSTRAINT_TYPE::CT_VIA_DIAMETER, via, layer, aConnection.viaDiameter,
                                 bds.m_ViasMinSize, _( "via diameter" ), value ) )
        {
            return error;
        }

        sizes.SetViaDiameter( value );

        if( auto error = choose( PNS::CONSTRAINT_TYPE::CT_VIA_HOLE, via, layer, aConnection.viaDrill,
                                 bds.m_MinThroughDrill, _( "via drill" ), value ) )
        {
            return error;
        }

        sizes.SetViaDrill( value );

        if( sizes.ViaDiameter() - sizes.ViaDrill() < 2 * bds.m_ViasMinAnnularWidth )
            return _( "The via's copper ring is narrower than the design rules allow." );

        m_sizes[layer] = sizes;
    }

    return std::nullopt;
}


namespace
{

/// Sets of what hangs together
class CLUSTERS
{
public:
    CLUSTERS( size_t aCount ) :
            m_parent( aCount )
    {
        std::iota( m_parent.begin(), m_parent.end(), 0 );
    }

    int Root( int aIndex )
    {
        while( m_parent[aIndex] != aIndex )
            aIndex = m_parent[aIndex] = m_parent[m_parent[aIndex]];

        return aIndex;
    }

    void Join( int aIndex, int aOther ) { m_parent[Root( aIndex )] = Root( aOther ); }

    int Count() const
    {
        int count = 0;

        for( size_t i = 0; i < m_parent.size(); ++i )
            count += m_parent[i] == (int) i;

        return count;
    }

private:
    std::vector<int> m_parent;
};


/// Everything of a net the router can connect to, in an order that is the same each time
std::vector<PNS::ITEM*> copperOf( PNS::NODE* aNode, PNS::NET_HANDLE aNet )
{
    std::set<PNS::ITEM*> items;
    aNode->AllItemsInNet( aNet, items, PNS::ITEM::SOLID_T | PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T );
    std::erase_if( items, []( const PNS::ITEM* aItem ) { return aItem->IsVirtual(); } );

    auto key = []( const PNS::ITEM* aItem )
               {
                   const VECTOR2I a = aItem->Anchor( 0 );
                   const VECTOR2I b = aItem->Anchor( aItem->AnchorCount() - 1 );
                   return std::make_tuple( a.x, a.y, b.x, b.y, aItem->Layers().Start(), aItem->Kind() );
               };

    std::vector<PNS::ITEM*> sorted( items.begin(), items.end() );
    std::sort( sorted.begin(), sorted.end(),
               [&]( const PNS::ITEM* a, const PNS::ITEM* b ) { return key( a ) < key( b ); } );

    return sorted;
}


/// Join the items of a net that touch, as the board's connectivity sees it: with an anchor of one on the other
void joinTouching( const std::vector<PNS::ITEM*>& aItems, CLUSTERS& aGroups )
{
    auto touches =
            []( const PNS::ITEM* aItem, const PNS::ITEM* aOther, int aLayer )
            {
                for( int i = 0; i < aItem->AnchorCount(); ++i )
                {
                    if( aOther->Shape( aLayer )->Collide( aItem->Anchor( i ) ) )
                        return true;
                }

                return false;
            };

    std::vector<BOX2I> boxes;

    for( const PNS::ITEM* item : aItems )
        boxes.push_back( item->Shape( item->Layers().Start() )->BBox() );

    for( size_t i = 0; i < aItems.size(); ++i )
    {
        for( size_t j = i + 1; j < aItems.size(); ++j )
        {
            if( !boxes[i].Intersects( boxes[j] ) || !aItems[i]->Layers().Overlaps( aItems[j]->Layers() )
                || aGroups.Root( i ) == aGroups.Root( j ) )
            {
                continue;
            }

            const int layer = std::max( aItems[i]->Layers().Start(), aItems[j]->Layers().Start() );

            if( touches( aItems[i], aItems[j], layer ) || touches( aItems[j], aItems[i], layer ) )
                aGroups.Join( i, j );
        }
    }
}

} // namespace


int API_ROUTER::pieces( PNS::NODE* aNode, PNS::NET_HANDLE aNet )
{
    const std::vector<PNS::ITEM*> items = copperOf( aNode, aNet );
    CLUSTERS                        groups( items.size() );

    joinTouching( items, groups );
    return groups.Count();
}


tl::expected<API_ROUTER::PLAN, wxString> API_ROUTER::makePlan( const CONNECTION& aConnection, bool& aAlreadyConnected )
{
    PNS::NODE* world = m_router->GetWorld();
    PLAN       plan;

    // The net's copper: the router's items, then the islands of its zones, joined by who touches whom.  The board's
    // connectivity won't do, as it does not know what is staged.
    const std::vector<PNS::ITEM*> items = copperOf( world, m_net );
    std::vector<CN_ZONE_LAYER*>   islands;

    std::shared_ptr<CN_CONNECTIVITY_ALGO> connectivity = m_board->GetConnectivity()->GetConnectivityAlgo();

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNet() != m_net || !connectivity->ItemExists( zone )
            || ( m_commit->GetStatus( zone ) & CHT_TYPE ) == CHT_REMOVE )
        {
            continue;
        }

        for( CN_ITEM* island : connectivity->ItemEntry( zone ).GetItems() )
        {
            if( CN_ZONE_LAYER* layer = dynamic_cast<CN_ZONE_LAYER*>( island ); layer && layer->HasValidOutline() )
                islands.push_back( layer );
        }
    }

    CLUSTERS groups( items.size() + islands.size() );

    joinTouching( items, groups );

    auto root = [&]( int aIndex ) { return groups.Root( aIndex ); };

    auto islandLayer = [&]( const CN_ZONE_LAYER* aIsland )
                       { return m_iface->GetPNSLayerFromBoardLayer( aIsland->GetLayer() ); };

    for( size_t i = 0; i < items.size(); ++i )
    {
        const BOX2I box = items[i]->Shape( items[i]->Layers().Start() )->BBox();

        for( size_t j = 0; j < islands.size(); ++j )
        {
            const int layer = islandLayer( islands[j] );

            if( items[i]->Layers().Overlaps( layer ) && islands[j]->BBox().Intersects( box )
                && islands[j]->Collide( const_cast<SHAPE*>( items[i]->Shape( layer ) ) ) )
            {
                groups.Join( i, items.size() + j );
            }
        }
    }

    // An end's own items and islands, by index
    auto membersOf =
            [&]( const END& aEnd ) -> std::vector<int>
            {
                std::vector<int> members;

                if( !aEnd.item )
                {
                    for( PNS::ITEM* item : itemsAt( *aEnd.position ) )
                    {
                        auto it = std::find( items.begin(), items.end(), item );

                        if( it != items.end() )
                            members.push_back( it - items.begin() );
                    }

                    return members;
                }

                for( size_t i = 0; i < items.size(); ++i )
                {
                    if( items[i]->Parent() == aEnd.item )
                        members.push_back( i );
                }

                if( aEnd.item->Type() != PCB_ZONE_T )
                    return members;

                double nearest = std::numeric_limits<double>::max();

                for( size_t i = 0; i < islands.size(); ++i )
                {
                    if( islands[i]->Parent() != aEnd.item )
                        continue;

                    if( !aEnd.position )
                    {
                        members.push_back( items.size() + i );
                        continue;
                    }

                    // The ratsnest names a point on the outline of the island it means
                    const SHAPE_LINE_CHAIN& outline = islands[i]->GetOutline();
                    const double distance = outline.PointInside( *aEnd.position )
                                                    ? 0.0
                                                    : outline.Distance( *aEnd.position, true );

                    if( distance < nearest )
                    {
                        nearest = distance;
                        members = { (int) ( items.size() + i ) };
                    }
                }

                return members;
            };

    auto addTarget =
            [&]( int aMember, const std::optional<VECTOR2I>& aPosition ) -> bool
            {
                if( aMember >= (int) items.size() )
                {
                    const CN_ZONE_LAYER* island = islands[aMember - items.size()];
                    plan.goals.fills.push_back( { &island->GetOutline(), islandLayer( island ) } );
                    return true;
                }

                const PNS::ITEM* item = items[aMember];

                if( aPosition && item->OfKind( PNS::ITEM::SOLID_T )
                    && !item->Shape( item->Layer() )->Collide( *aPosition ) )
                {
                    return false;
                }

                if( const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( item ) )
                {
                    if( aPosition )
                    {
                        if( !segment->Shape( segment->Layer() )->Collide( *aPosition ) )
                            return false;

                        const VECTOR2I p = segment->Seg().NearestPoint( *aPosition );
                        plan.goals.targets.push_back( { SEG( p, p ), item->Layers() } );
                    }
                    else
                    {
                        plan.goals.targets.push_back( { segment->Seg(), item->Layers() } );
                    }

                    return true;
                }

                if( aPosition && item->OfKind( PNS::ITEM::SOLID_T ) )
                {
                    plan.goals.targets.push_back( { SEG( *aPosition, *aPosition ), item->Layers() } );
                    return true;
                }

                for( int i = 0; i < item->AnchorCount(); ++i )
                    plan.goals.targets.push_back( { SEG( item->Anchor( i ), item->Anchor( i ) ), item->Layers() } );

                return true;
            };

    const wxString offItem = _( "The position given for an end is not on its item." );

    // Where to
    std::vector<int> startMembers = membersOf( aConnection.start );
    std::set<int>    startGroups;

    for( int member : startMembers )
        startGroups.insert( root( member ) );

    if( aConnection.start.item && startMembers.empty() )
        return tl::unexpected( _( "The start has no copper the router can work with." ) );

    std::vector<int> endMembers;

    if( aConnection.end )
    {
        endMembers = membersOf( *aConnection.end );

        if( endMembers.empty() && aConnection.end->item )
            return tl::unexpected( _( "The end has no copper the router can work with (is the zone filled?)." ) );
    }
    else
    {
        endMembers.resize( items.size() + islands.size() );
        std::iota( endMembers.begin(), endMembers.end(), 0 );

        // A plane may wait for its first connection, but scraps of fill nothing is connected to lead nowhere
        std::set<int> alive;

        for( size_t i = 0; i < items.size(); ++i )
            alive.insert( root( i ) );

        std::map<std::pair<const BOARD_ITEM*, int>, int> largest;

        for( int i = 0; i < (int) islands.size(); ++i )
        {
            auto [it, first] = largest.try_emplace( { islands[i]->Parent(), islandLayer( islands[i] ) }, i );

            if( !first && islands[it->second]->GetOutline().Area() < islands[i]->GetOutline().Area() )
                it->second = i;
        }

        for( const auto& [zone, i] : largest )
            alive.insert( root( items.size() + i ) );

        std::erase_if( endMembers, [&]( int aMember ) { return !alive.count( root( aMember ) ); } );
    }

    const bool anyEnd = !endMembers.empty();
    std::erase_if( endMembers, [&]( int aMember ) { return startGroups.count( root( aMember ) ) > 0; } );

    if( ( anyEnd || !aConnection.end ) && endMembers.empty() )
    {
        aAlreadyConnected = true;
        return plan;
    }

    for( int member : endMembers )
    {
        if( !addTarget( member, aConnection.end ? aConnection.end->position : std::nullopt ) )
            return tl::unexpected( offItem );
    }

    if( !anyEnd )
    {
        const VECTOR2I pos = *aConnection.end->position;

        for( const auto& [layer, sizes] : m_sizes )
        {
            addAnchor( pos, layer );
            plan.goals.targets.push_back( { SEG( pos, pos ), PNS_LAYER_RANGE( layer ) } );
        }
    }

    // Where from
    const int wantedLayer = aConnection.startLayer == UNDEFINED_LAYER
                                    ? -1
                                    : m_iface->GetPNSLayerFromBoardLayer( aConnection.startLayer );

    if( startMembers.empty() )
    {
        const int layer = wantedLayer >= 0 ? wantedLayer : m_sizes.begin()->first;

        plan.start = *aConnection.start.position;
        plan.startItem = addAnchor( plan.start, layer );
        plan.startLayers = { layer };
        return plan;
    }

    // Pads of different shapes by layer are several items
    for( int member : startMembers )
    {
        PNS::ITEM* item = items[member];

        if( plan.startItem && item->Parent() != plan.startItem->Parent() )
            continue;

        for( const auto& [layer, sizes] : m_sizes )
        {
            if( !item->Layers().Overlaps( layer ) || ( wantedLayer >= 0 && layer != wantedLayer ) )
                continue;

            if( !plan.startItem )
                plan.startItem = item;

            plan.startLayers.push_back( layer );
        }
    }

    if( !plan.startItem )
        return tl::unexpected( _( "The start is not on any of the layers allowed." ) );

    const std::optional<VECTOR2I>& position = aConnection.start.position;

    if( position && !plan.startItem->Shape( plan.startLayers.front() )->Collide( *position ) )
        return tl::unexpected( offItem );

    if( plan.startItem->OfKind( PNS::ITEM::SEGMENT_T ) && position )
    {
        plan.start = static_cast<PNS::SEGMENT*>( plan.startItem )->Seg().NearestPoint( *position );
    }
    else if( plan.startItem->OfKind( PNS::ITEM::SOLID_T ) && position )
    {
        plan.start = *position;
    }
    else
    {
        // The end of the track that is nearer to where it goes
        double nearest = std::numeric_limits<double>::max();

        plan.start = plan.startItem->Anchor( 0 );

        for( int i = 0; i < plan.startItem->AnchorCount(); ++i )
        {
            const VECTOR2I anchor = plan.startItem->Anchor( i );
            const VECTOR2I ref = position.value_or( anchor );

            for( const ROUTE_SEARCH::TARGET& target : plan.goals.targets )
            {
                const double distance = position ? ( ref - anchor ).EuclideanNorm() : target.where.Distance( anchor );

                if( distance < nearest )
                {
                    nearest = distance;
                    plan.start = anchor;
                }
            }
        }
    }

    return plan;
}


ROUTE_SEARCH::RESULT API_ROUTER::findPath( const ROUTE_SEARCH& aSearch, const PLAN& aPlan,
                                           const std::vector<WAYPOINT>& aWaypoints, bool aShove ) const
{
    std::vector<ROUTE_SEARCH::POINT> path;
    VECTOR2I                         start = aPlan.start;
    std::vector<int>                 layers = aPlan.startLayers;

    auto append =
            [&]( const std::vector<ROUTE_SEARCH::POINT>& aPart )
            {
                // The point it starts from is there already
                path.insert( path.end(), aPart.begin() + ( path.empty() ? 0 : 1 ), aPart.end() );
            };

    for( const WAYPOINT& waypoint : aWaypoints )
    {
        ROUTE_SEARCH::GOALS goals;
        goals.targets.push_back( { SEG( waypoint.position, waypoint.position ), PNS_LAYER_RANGE::All() } );

        ROUTE_SEARCH::RESULT part = aSearch.Find( start, layers, goals, aShove );

        if( !part.found )
            return part;

        append( part.path );
        path.back().pinned = true;

        if( waypoint.layer != UNDEFINED_LAYER )
        {
            const int layer = m_iface->GetPNSLayerFromBoardLayer( waypoint.layer );

            if( layer != path.back().layer )
                path.push_back( { waypoint.position, layer, true } );
        }

        start = waypoint.position;
        layers = { path.back().layer };
    }

    ROUTE_SEARCH::RESULT result = aSearch.Find( start, layers, aPlan.goals, aShove );

    if( result.found )
    {
        append( result.path );
        result.path = std::move( path );
    }

    return result;
}


API_ROUTER::CHANGES API_ROUTER::changesOf( PNS::NODE* aNode ) const
{
    PNS::NODE::ITEM_VECTOR removed;
    PNS::NODE::ITEM_VECTOR added;
    CHANGES                changes;

    aNode->GetUpdatedItems( removed, added );

    auto count =
            [&]( const PNS::ITEM* aItem, int aSign )
            {
                if( aItem->IsVirtual() || aItem->Net() != m_net )
                    return;

                if( aItem->OfKind( PNS::ITEM::VIA_T ) )
                    changes.vias += aSign;
                else if( aItem->OfKind( PNS::ITEM::SEGMENT_T ) )
                    changes.length += aSign * static_cast<const PNS::SEGMENT*>( aItem )->Seg().Length();
                else if( aItem->OfKind( PNS::ITEM::ARC_T ) )
                    changes.length += aSign * static_cast<const PNS::ARC*>( aItem )->CArc().GetLength();
            };

    std::set<PNS::NET_HANDLE> nets;

    // The board may have had violations before; a track that was in one and is only cut up now may stay
    std::set<PNS::ITEM*> known;

    for( PNS::ITEM* item : removed )
    {
        count( item, -1 );
        nets.insert( item->Net() );

        PNS::NODE::OBSTACLES obstacles;
        m_router->GetWorld()->QueryColliding( item, obstacles );

        for( const PNS::OBSTACLE& obstacle : obstacles )
            known.insert( obstacle.m_item );
    }

    for( PNS::ITEM* item : added )
    {
        count( item, 1 );

        if( item->IsVirtual() )
            continue;

        PNS::NODE::OBSTACLES obstacles;
        aNode->QueryColliding( item, obstacles );

        for( const PNS::OBSTACLE& obstacle : obstacles )
        {
            if( !known.count( obstacle.m_item ) )
                changes.collisions.push_back( obstacle.m_item );
        }
    }

    for( PNS::NET_HANDLE net : nets )
    {
        if( net && pieces( aNode, net ) > pieces( m_router->GetWorld(), net ) )
            changes.parted.push_back( net );
    }

    return changes;
}


wxString API_ROUTER::partedMessage( const CHANGES& aChanges )
{
    wxString names;

    for( PNS::NET_HANDLE net : aChanges.parted )
        names += ( names.empty() ? "" : ", " ) + static_cast<NETINFO_ITEM*>( net )->GetNetname();

    return wxString::Format( _( "Tracks that touch off their ends and centers would come apart: %s." ), names );
}


void API_ROUTER::addObstacle( const PNS::ITEM* aItem, RESULT& aResult ) const
{
    const BOARD_ITEM* parent = aItem->BoardItem();

    // The stand-ins for bare points are not on the board
    if( !parent || std::any_of( m_anchors.begin(), m_anchors.end(),
                                [&]( const std::unique_ptr<PCB_SHAPE>& aAnchor ) { return aAnchor.get() == parent; } ) )
    {
        return;
    }

    if( std::find( aResult.obstacles.begin(), aResult.obstacles.end(), parent->m_Uuid ) == aResult.obstacles.end() )
        aResult.obstacles.push_back( parent->m_Uuid );
}


void API_ROUTER::blockersBetween( const VECTOR2I& aFrom, const VECTOR2I& aTo, int aLayer, RESULT& aResult ) const
{
    // What is right in front, not everything on the way
    const int reach = pcbIUScale.mmToIU( 1.0 );
    VECTOR2I  to = aTo;

    if( ( aTo - aFrom ).EuclideanNorm() > reach )
        to = aFrom + ( aTo - aFrom ).Resize( reach );

    PNS::SEGMENT head( SEG( aFrom, to ), m_net );
    head.SetLayer( aLayer );
    head.SetWidth( m_sizes.at( aLayer ).TrackWidth() );

    PNS::NODE::OBSTACLES obstacles;
    m_router->GetWorld()->QueryColliding( &head, obstacles );

    // Right over or under it, what lacked is room for a via
    const PNS::SIZES_SETTINGS& sizes = m_sizes.at( aLayer );
    PNS::VIA via( aFrom, m_iface->GetViaLayerRange( sizes ), sizes.ViaDiameter(), sizes.ViaDrill(), m_net );

    if( ( aTo - aFrom ).EuclideanNorm() < sizes.ViaDiameter() )
    {
        m_router->GetWorld()->QueryColliding( &via, obstacles );
        m_router->GetWorld()->QueryColliding( via.Hole(), obstacles );
    }

    for( const PNS::OBSTACLE& obstacle : obstacles )
        addObstacle( obstacle.m_item, aResult );
}


std::optional<API_ROUTER::CHANGES> API_ROUTER::follow( const std::vector<ROUTE_SEARCH::POINT>& aPath, const PLAN& aPlan,
                                                       LEAD aLead, RESULT& aResult )
{
    int layer = aPath.front().layer;

    m_router->UpdateSizes( m_sizes.at( layer ) );
    m_router->SetFailureReason( wxEmptyString );

    if( !m_router->StartRouting( aPath.front().pos, aPlan.startItem, layer ) )
    {
        aResult.status = RTS_START_BLOCKED;
        aResult.message = m_router->FailureReason();
        aResult.reached = aPath.front().pos;
        aResult.reachedLayer = boardLayer( layer );
        return std::nullopt;
    }

    PNS::PLACEMENT_ALGO* placer = m_router->Placer();
    const int            slack = m_sizes.at( layer ).ViaDiameter();   // how far a via may be pushed off its place

    auto fail =
            [&]( const VECTOR2I& aWanted )
            {
                aResult.status = RTS_BLOCKED;
                aResult.message = _( "The router could not follow the way that seemed to be there." );
                aResult.reached = placer->CurrentEnd();
                aResult.wanted = aWanted;
                aResult.reachedLayer = boardLayer( layer );
                aResult.obstacles.clear();
                blockersBetween( placer->CurrentEnd(), aWanted, layer, aResult );
                m_router->StopRouting();
                return std::nullopt;
            };

    for( size_t i = 1; i < aPath.size(); )
    {
        auto isVia = [&]( size_t aIndex ) { return aIndex < aPath.size() && aPath[aIndex].layer != layer; };

        // A leg goes to the next via, pinned point or the end, in one go
        size_t last = i;

        if( !isVia( i ) )
        {
            while( last + 1 < aPath.size() && !aPath[last].pinned && !isVia( last + 1 ) )
                last++;

            for( size_t k = i; k < last && aLead != LEAD::ENDS; ++k )
            {
                if( m_deadline.Expired() )
                    return fail( aPath[k].pos );

                m_router->Move( aPath[k].pos, nullptr );

                if( aLead == LEAD::PINNED )
                {
                    m_router->FixRoute( aPath[k].pos, nullptr, false, false );

                    if( placer->CurrentStart() != aPath[k].pos )
                        return fail( aPath[k].pos );
                }
            }
        }

        // i is the via's far side if the leg has no length
        const bool     via = isVia( i ) || isVia( last + 1 );
        const VECTOR2I target = aPath[last].pos;
        const size_t   next = isVia( i ) ? i + 1 : via ? last + 2 : last + 1;
        const bool     end = next == aPath.size();
        PNS::ITEM*     endItem = nullptr;

        if( end && !via )
        {
            // Tracks may have been shoved, so look now
            const PNS::ITEM_SET hit = m_router->QueryHoverItems( target );

            for( PNS::ITEM* item : hit.CItems() )
            {
                if( item->Net() == m_net && item->IsRoutable() && !item->IsVirtual() && item->Layers().Overlaps( layer )
                    && ( !endItem || item->OfKind( PNS::ITEM::SOLID_T | PNS::ITEM::VIA_T ) ) )
                {
                    endItem = item;
                }
            }
        }

        if( m_deadline.Expired() )
            return fail( target );

        if( via )
            m_router->ToggleViaPlacement();

        m_router->Move( target, endItem );

        const VECTOR2I reached = placer->CurrentEnd();

        if( reached != target
            && ( !via || aPath[last].pinned || ( reached - target ).EuclideanNorm() > slack ) )
        {
            return fail( target );
        }

        const bool done = m_router->FixRoute( target, endItem, end, false );

        if( end ? !done : placer->CurrentStart() != reached || placer->IsPlacingVia() )
            return fail( target );

        // Where a via doesn't fit, the router lays the track without it
        if( via )
        {
            const PNS::JOINT* joint = placer->CurrentNode( true )->FindJoint( reached, layer, m_net );

            if( !joint || !joint->LinkCount( PNS::ITEM::VIA_T ) )
                return fail( target );
        }

        if( via && !end )
        {
            layer = aPath[next - 1].layer;

            if( !m_router->SwitchLayer( layer ) )
                return fail( target );

            m_router->UpdateSizes( m_sizes.at( layer ) );
        }

        i = next;
    }

    PNS::NODE* node = placer->CurrentNode( true );

    if( !node )
        return fail( aPath.back().pos );

    splitUnderVias( node );

    CHANGES changes = changesOf( node );

    if( !changes.collisions.empty() && m_settings->Mode() != PNS::RM_MarkObstacles )
    {
        aResult.status = RTS_BLOCKED;
        aResult.message = _( "The router's result would violate the design rules." );
        aResult.reached = aPath.back().pos;
        aResult.wanted = aPath.back().pos;
        aResult.reachedLayer = boardLayer( layer );
        aResult.obstacles.clear();

        for( const PNS::ITEM* item : changes.collisions )
            addObstacle( item, aResult );

        m_router->StopRouting();
        return std::nullopt;
    }

    // Only a fill is not one of the router's items
    if( aPlan.goals.fills.empty() && pieces( node, m_net ) >= pieces( m_router->GetWorld(), m_net ) )
        return fail( aPath.back().pos );

    if( !changes.parted.empty() )
    {
        aResult.status = RTS_BLOCKED;
        aResult.message = partedMessage( changes );
        aResult.reached = aPath.back().pos;
        aResult.wanted = aPath.back().pos;
        aResult.reachedLayer = boardLayer( layer );
        m_router->StopRouting();
        return std::nullopt;
    }

    return changes;
}


tl::expected<API_ROUTER::RESULT, wxString> API_ROUTER::Route( const CONNECTION& aConnection )
{
    RESULT result;

    m_deadline.Restart();

    if( std::optional<wxString> error = syncWorld() )
        return tl::unexpected( *error );

    lockLooseContacts();

    if( std::optional<wxString> error = resolveNet( aConnection ) )
        return tl::unexpected( *error );

    const VECTOR2I where = aConnection.start.position ? *aConnection.start.position
                                                      : aConnection.start.item->GetPosition();

    if( std::optional<wxString> error = resolveSizes( aConnection, where ) )
        return tl::unexpected( *error );

    bool                         alreadyConnected = false;
    tl::expected<PLAN, wxString> plan = makePlan( aConnection, alreadyConnected );

    if( !plan )
        return tl::unexpected( plan.error() );

    if( alreadyConnected )
    {
        result.status = RTS_ALREADY_CONNECTED;
        result.message = aConnection.end ? _( "The two ends are connected already." )
                                         : _( "Nothing on this net is left to connect the start to." );
        return result;
    }

    ROUTE_SEARCH::SPEC spec;
    spec.net = m_net;
    spec.vias = aConnection.vias;
    spec.viaDiameter = m_sizes.begin()->second.ViaDiameter();
    spec.viaDrill = m_sizes.begin()->second.ViaDrill();
    spec.viaLayers = m_iface->GetViaLayerRange( m_sizes.begin()->second );
    spec.mode = m_settings->Mode();

    for( const auto& [layer, sizes] : m_sizes )
        spec.widths[layer] = sizes.TrackWidth();

    // Near the connection first, then the whole board, both on a coarse grid first
    BOX2I board = m_board->GetBoardEdgesBoundingBox();
    BOX2I nearby( plan->start, VECTOR2I( 0, 0 ) );

    if( board.GetWidth() <= 0 || board.GetHeight() <= 0 )
        board = m_board->GetBoundingBox();

    auto nearestGoal =
            [&]( const VECTOR2I& aPos )
            {
                VECTOR2I nearest = aPos;
                double   distance = std::numeric_limits<double>::max();

                for( const ROUTE_SEARCH::TARGET& target : plan->goals.targets )
                {
                    if( target.where.Distance( aPos ) < distance )
                    {
                        distance = target.where.Distance( aPos );
                        nearest = target.where.NearestPoint( aPos );
                    }
                }

                return nearest;
            };

    nearby.Merge( nearestGoal( plan->start ) );

    for( const WAYPOINT& waypoint : aConnection.waypoints )
        nearby.Merge( waypoint.position );

    board.Merge( nearby );
    nearby.Inflate( std::max<int64_t>( pcbIUScale.mmToIU( 5 ), ( nearby.GetWidth() + nearby.GetHeight() ) / 4 ) );

    const int  coarse = pcbIUScale.mmToIU( 0.1 );
    const int  fine = pcbIUScale.mmToIU( 0.05 );
    const auto tries = { std::make_pair( nearby.Intersect( board ), coarse ), std::make_pair( board, coarse ),
                         std::make_pair( nearby.Intersect( board ), fine ), std::make_pair( board, fine ) };

    constexpr int         NODES = 8'000'000;    // per layer, for boards of half a meter
    const PNS::TIME_LIMIT patience( 5000 );     // ms, after which no further way is tried
    const int             AVOIDED = pcbIUScale.mmToIU( 0.3 );   // around where the router got stuck
    constexpr double      LONGER = 1.1;         // than the path that was found, for a loosely led route to be kept

    std::optional<RESULT> blocked;

    int                              settled = 0;   // the grid for which a larger area won't help
    std::vector<ROUTE_SEARCH::POINT> stuck;         // where the router was

    for( auto [area, step] : tries )
    {
        if( settled == step || patience.Expired() )
            continue;

        const int wanted = step;
        area.Inflate( step );

        while( ( (int64_t) area.GetWidth() / step ) * ( area.GetHeight() / step ) > NODES )
            step *= 2;

        ROUTE_SEARCH search( *m_router, spec, area, step );

        for( const ROUTE_SEARCH::POINT& point : stuck )
            search.Avoid( point.pos, point.layer, AVOIDED );

        // The cheapest path; one where the router has nothing to shove; one that avoids where it was stuck
        for( bool shove : { true, false, true } )
        {
            if( patience.Expired() )
                break;

            ROUTE_SEARCH::RESULT found = findPath( search, *plan, aConnection.waypoints, shove );

            if( !found.found && !shove )
                continue;

            if( !found.found )
            {
                if( found.confined )
                    settled = wanted;

                // A way the router did not manage says more than that there is no second one
                if( !blocked )
                {
                    result.status = RTS_NO_PATH;
                    result.message = _( "There is no way on these layers with this width." );
                    result.reached = found.nearest.pos;
                    result.reachedLayer = boardLayer( found.nearest.layer );
                    result.obstacles.clear();

                    const VECTOR2I toward = nearestGoal( result.reached );
                    result.remaining = ( toward - result.reached ).EuclideanNorm();
                    blockersBetween( found.nearest.pos, toward, found.nearest.layer, result );
                }

                break;
            }

            double planned = 0;

            for( size_t i = 1; i < found.path.size(); ++i )
                planned += ( found.path[i].pos - found.path[i - 1].pos ).EuclideanNorm();

            std::optional<LEAD> best;
            double              bestLength = 0;
            bool                laid = false;
            CHANGES             changes;

            bool corners = false;   // or there is but one way to lead it

            for( size_t i = 1; i + 1 < found.path.size(); ++i )
            {
                corners |= found.path[i].layer == found.path[i - 1].layer
                           && found.path[i].layer == found.path[i + 1].layer;
            }

            for( LEAD lead : { LEAD::ENDS, LEAD::CORNERS, LEAD::PINNED } )
            {
                if( lead != LEAD::ENDS && !corners )
                    break;

                RESULT                 attempt;
                std::optional<CHANGES> outcome = follow( found.path, *plan, lead, attempt );

                if( !outcome )
                {
                    attempt.remaining = ( nearestGoal( attempt.reached ) - attempt.reached ).EuclideanNorm();
                    blocked = attempt;
                    continue;
                }

                if( !best || outcome->length < bestLength )
                {
                    best = lead;
                    bestLength = outcome->length;
                }

                if( outcome->length <= LONGER * planned + step )
                {
                    changes = *outcome;
                    laid = true;
                    break;
                }

                m_router->StopRouting();
            }

            if( !laid && best )
            {
                RESULT attempt;

                m_deadline.Restart();   // it worked before

                if( std::optional<CHANGES> outcome = follow( found.path, *plan, *best, attempt ) )
                {
                    changes = *outcome;
                    laid = true;
                }
                else
                {
                    blocked = attempt;
                }
            }

            if( laid )
            {
                RESULT success;

                success.status = RTS_OK;
                success.net = m_net;
                success.length = changes.length;
                success.vias = changes.vias;

                for( const PNS::ITEM* item : changes.collisions )
                    addObstacle( item, success );

                m_router->CommitRouting();
                m_iface->Stage( *m_commit, success );
                return success;
            }

            if( blocked->status == RTS_START_BLOCKED )
                return *blocked;

            settled = wanted;

            for( const VECTOR2I& pos : { blocked->reached, blocked->wanted } )
            {
                stuck.push_back( { pos, m_iface->GetPNSLayerFromBoardLayer( blocked->reachedLayer ) } );
                search.Avoid( pos, stuck.back().layer, AVOIDED );
            }
        }
    }

    return blocked ? *blocked : result;
}


tl::expected<API_ROUTER::RESULT, wxString> API_ROUTER::Drag( const std::vector<BOARD_ITEM*>& aItems,
                                                             const VECTOR2I& aOffset )
{
    if( std::optional<wxString> error = syncWorld() )
        return tl::unexpected( *error );

    PNS::NODE*              world = m_router->GetWorld();
    PNS::ITEM_SET           dragged;
    std::vector<FOOTPRINT*> carried;    // without pads, unknown to the router
    bool                    onlyFootprints = true;
    const bool              force = m_settings->Mode() == PNS::RM_MarkObstacles;
    RESULT                  result;

    auto addItemsOf =
            [&]( const BOARD_ITEM* aItem )
            {
                for( PNS::ITEM* item : world->FindItemsByParent( aItem ) )
                {
                    if( !item->OfKind( PNS::ITEM::HOLE_T ) )
                        dragged.Add( item );
                }
            };

    // As in ROUTER_TOOL::InlineDrag()
    for( BOARD_ITEM* item : aItems )
    {
        FOOTPRINT* footprint = dynamic_cast<FOOTPRINT*>( item );

        if( !footprint )
        {
            addItemsOf( item );
            onlyFootprints = false;
            continue;
        }

        const int before = dragged.Size();

        for( PAD* pad : footprint->Pads() )
            addItemsOf( pad );

        if( dragged.Size() == before )
        {
            carried.push_back( footprint );
            continue;
        }

        for( ZONE* zone : footprint->Zones() )
            addItemsOf( zone );

        for( BOARD_ITEM* shape : footprint->GraphicalItems() )
        {
            if( shape->GetLayer() == Edge_Cuts || shape->GetLayer() == Margin || IsCopperLayer( shape->GetLayer() ) )
                addItemsOf( shape );
        }
    }

    result.status = RTS_OK;

    if( !dragged.Empty() )
    {
        VECTOR2I start = dragged[0]->Anchor( 0 );
        int      mode = PNS::DM_ANY;

        if( !onlyFootprints )
        {
            // The dragger of a lone arc changes its radius, which is not what an offset means
            if( aItems.size() > 1 || dragged[0]->OfKind( PNS::ITEM::ARC_T ) )
                mode |= PNS::DM_BLOCK;
            else if( const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( dragged[0] ) )
                start = segment->Seg().Center();
        }

        if( !m_router->StartDragging( start, dragged, mode ) )
            return tl::unexpected( _( "Nothing in this selection can be dragged." ) );

        // The first move primes the collision detection
        m_router->Move( start, nullptr );

        const bool moved = m_router->Move( start + aOffset, nullptr );
        PNS::NODE* node = m_router->GetDragger()->CurrentNode();
        CHANGES    changes = changesOf( node );

        const PNS::ITEM_SET  traces = m_router->GetDragger()->Traces();
        PNS::NODE::OBSTACLES obstacles;

        for( const PNS::ITEM* item : traces.CItems() )
            node->QueryColliding( item, obstacles );

        for( const PNS::OBSTACLE& obstacle : obstacles )
            addObstacle( obstacle.m_item, result );

        for( const PNS::ITEM* item : changes.collisions )
            addObstacle( item, result );

        // A lone via or track that found no room stays at the last place that had some
        bool arrived = moved;

        if( !( mode & PNS::DM_BLOCK ) && dragged[0]->OfKind( PNS::ITEM::VIA_T ) )
        {
            const PNS_LAYER_RANGE layers = dragged[0]->Layers();
            const PNS::JOINT*     joint = node->FindJoint( start + aOffset, layers.Start(), dragged[0]->Net() );

            arrived &= joint && joint->LinkCount( PNS::ITEM::VIA_T ) > 0;
        }

        if( !changes.parted.empty() )
        {
            m_router->StopRouting();
            result.status = RTS_BLOCKED;
            result.message = partedMessage( changes );
            return result;
        }

        if( ( !force && ( !arrived || !changes.collisions.empty() ) )
            || !m_router->FixRoute( start + aOffset, nullptr, false, force ) )
        {
            m_router->StopRouting();
            result.status = RTS_COLLISION;
            result.message = _( "There is no room for this move." );
            return result;
        }

        m_router->StopRouting();
        m_iface->Stage( *m_commit, result );

        if( !force )
            result.obstacles.clear();
    }

    for( FOOTPRINT* footprint : carried )
    {
        m_commit->Modify( footprint );
        footprint->Move( aOffset );
        result.updated.push_back( footprint );
    }

    return result;
}
