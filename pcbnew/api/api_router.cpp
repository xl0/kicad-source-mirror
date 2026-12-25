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

#include <api/api_router_iface.h>

#include <algorithm>
#include <limits>
#include <numeric>
#include <ranges>
#include <set>
#include <unordered_map>

#include <base_units.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <connectivity/connectivity_algo.h>
#include <connectivity/connectivity_data.h>
#include <connectivity/connectivity_items.h>
#include <connectivity/from_to_cache.h>
#include <drc/drc_engine.h>
#include <drc/drc_rule.h>
#include <footprint.h>
#include <geometry/shape_circle.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <router/pns_arc.h>
#include <router/pns_drag_algo.h>
#include <router/pns_joint.h>
#include <router/pns_line.h>
#include <router/pns_placement_algo.h>
#include <router/pns_router.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>
#include <zone.h>

using namespace kiapi::board::commands;


/// The router code finds the one router through a global, which belongs to the editor's tool, if there is one.
struct API_ROUTER::SINGLETON
{
    PNS::ROUTER* previous = PNS::ROUTER::GetInstance();

    ~SINGLETON() { PNS::ROUTER::SetInstance( previous ); }
};


/// The client's own commit first
static std::vector<const BOARD_COMMIT*> allOf( const BOARD_COMMIT* aCommit, std::vector<const BOARD_COMMIT*> aOthers )
{
    aOthers.insert( aOthers.begin(), aCommit );
    return aOthers;
}


API_ROUTER::API_ROUTER( BOARD* aBoard, BOARD_COMMIT* aCommit, const std::vector<const BOARD_COMMIT*>& aOthers,
                        PNS::PNS_MODE aMode ) :
        m_board( aBoard ),
        m_commit( aCommit ),
        m_iface( std::make_unique<API_ROUTER_IFACE>( allOf( aCommit, aOthers ) ) ),
        m_settings( std::make_unique<PNS::ROUTING_SETTINGS>( nullptr, "" ) ),
        m_singleton( std::make_unique<SINGLETON>() ),
        m_router( std::make_unique<PNS::ROUTER>() ),
        m_planes( std::make_shared<PLANE_CHECK>( aBoard, aCommit, m_iface.get() ) ),
        m_others( aOthers )
{
    m_iface->SetBoard( aBoard );

    for( const BOARD_COMMIT* commit : aOthers )
    {
        for( const auto& [item, change] : commit->StagedItems() )
            m_held.insert( item );
    }

    // Led along a path, the router need not find a long way around by itself, which takes it seconds among many pads, and
    // shoves that work take some 40 steps at most.  The limits are steps, as with time the result would depend on the
    // machine's load; but where pads are very dense one step may take a second, hence the time limit, in ms, that others
    // don't come near.  The other settings are after Load(), which resets them.
    m_settings->Set<int>( "walkaround_iteration_limit", 10 );
    m_settings->Set<int>( "shove_iteration_limit", 50 );
    m_settings->Set<int>( "shove_time_limit", 2'000 );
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

    std::vector<ZONE*>      zones( m_board->Zones().begin(), m_board->Zones().end() );
    std::vector<FOOTPRINT*> footprints( m_board->Footprints().begin(), m_board->Footprints().end() );

    // As are those that are not on the board yet
    auto add =
            [&]( EDA_ITEM* aItem )
            {
                if( aItem->Type() == PCB_ZONE_T )
                    zones.push_back( static_cast<ZONE*>( aItem ) );
                else if( aItem->Type() == PCB_FOOTPRINT_T )
                    footprints.push_back( static_cast<FOOTPRINT*>( aItem ) );
            };

    for( const auto& [item, change] : m_commit->StagedItems() )
    {
        if( change == CHT_ADD )
            add( item );
    }

    // Including zones of commits that hold them for a change or a removal
    for( const EDA_ITEM* item : m_held )
        add( const_cast<EDA_ITEM*>( item ) );

    for( FOOTPRINT* footprint : footprints )
        zones.insert( zones.end(), footprint->Zones().begin(), footprint->Zones().end() );

    const bool ok = std::none_of( zones.begin(), zones.end(), malformed );

    if( !ok )
        return _( "The outline of a rule area crosses itself; the router can't work with it." );

    // Else only the DRC does, and rules with fromTo() apply to nothing, or go by what has been deleted since
    m_board->GetConnectivity()->GetFromToCache()->Rebuild( m_board );

    m_router->SyncWorld();
    lockHandsOff();
    return std::nullopt;
}


bool API_ROUTER::isHeld( const BOARD_ITEM* aItem ) const
{
    return aItem && ( m_held.count( aItem ) || m_held.count( aItem->GetParentFootprint() ) );
}


API_ROUTER::HANDS_OFF API_ROUTER::handsOff( const PNS::ITEM* aItem )
{
    // One that the router has cut up or put back has lost its parent
    const BOARD_ITEM* item = aItem->Parent() ? aItem->Parent() : aItem->GetSourceItem();

    if( isHeld( item ) )
        return HANDS_OFF::HELD;

    if( item && item->IsLocked() )
        return HANDS_OFF::LOCKED;

    if( item && item->GetParentGroup() )
        return HANDS_OFF::GROUPED;

    if( aItem->OfKind( PNS::ITEM::VIA_T ) && static_cast<const PNS::VIA*>( aItem )->ViaType() != VIATYPE::THROUGH )
        return HANDS_OFF::BLIND;

    if( !aItem->Net() )
        return HANDS_OFF::NO;

    auto [it, isNew] = m_netsHandsOff.try_emplace( aItem->Net(), HANDS_OFF::NO );

    if( isNew )
    {
        PNS::RULE_RESOLVER* rules = m_iface->GetRuleResolver();
        PNS::CONSTRAINT     length;

        if( rules->DpCoupledNet( aItem->Net() ) )
            it->second = HANDS_OFF::PAIR;
        else if( rules->QueryConstraint( PNS::CONSTRAINT_TYPE::CT_LENGTH, aItem, nullptr, aItem->Layers().Start(), &length ) )
            it->second = HANDS_OFF::TUNED;
    }

    return it->second;
}


void API_ROUTER::lockHandsOff()
{
    for( const PNS::ITEM* item : m_router->GetWorld()->AllItems() )
    {
        // The world forgets this when something is committed into it
        if( handsOff( item ) <= HANDS_OFF::LOCKED )
            item->Mark( item->Marker() | PNS::MK_LOCKED );
    }
}


std::optional<wxString> API_ROUTER::violationOf( const PNS::ITEM& aItem ) const
{
    DRC_ENGINE*                      engine = m_board->GetDesignSettings().m_DRCEngine.get();
    const std::unique_ptr<PCB_TRACK> item = m_iface->StandInFor( aItem );

    if( !engine || !item )
        return std::nullopt;

    const PCB_LAYER_ID layer = boardLayer( aItem.Layers().Start() );

    auto check =
            [&]( DRC_CONSTRAINT_T aType, int aValue ) -> std::optional<wxString>
            {
                const DRC_CONSTRAINT constraint = engine->EvalRules( aType, item.get(), nullptr, layer );
                const MINOPTMAX<int> limits = constraint.GetValue();

                if( constraint.IsNull() || constraint.GetSeverity() == RPT_SEVERITY_IGNORE
                    || ( ( !limits.HasMin() || aValue >= limits.Min() )
                         && ( !limits.HasMax() || aValue <= limits.Max() ) ) )
                {
                    return std::nullopt;
                }

                return constraint.GetName();
            };

    auto disallowed =
            [&]() -> std::optional<wxString>
            {
                const DRC_CONSTRAINT constraint = engine->EvalRules( DISALLOW_CONSTRAINT, item.get(), nullptr, UNDEFINED_LAYER );

                if( !constraint.m_DisallowFlags || constraint.GetSeverity() == RPT_SEVERITY_IGNORE )
                    return std::nullopt;

                return constraint.GetName();
            };

    std::optional<wxString> broken;

    if( aItem.OfKind( PNS::ITEM::VIA_T ) )
    {
        const PNS::VIA& via = static_cast<const PNS::VIA&>( aItem );

        broken = check( VIA_DIAMETER_CONSTRAINT, via.Diameter( 0 ) );

        if( !broken )
            broken = check( HOLE_SIZE_CONSTRAINT, via.Drill() );

        if( !broken )
            broken = check( ANNULAR_WIDTH_CONSTRAINT, ( via.Diameter( 0 ) - via.Drill() ) / 2 );
    }
    else
    {
        broken = check( TRACK_WIDTH_CONSTRAINT, item->GetWidth() );
    }

    if( !broken )
        broken = disallowed();

    if( !broken && aItem.OfKind( PNS::ITEM::VIA_T ) )
    {
        // As DRC_PROVIDER_DISALLOW does: asked again, it is about the hole
        item->SetFlags( HOLE_PROXY );
        broken = disallowed();
    }

    return broken;
}


void API_ROUTER::addForbidden( ROUTE_SEARCH::SPEC& aSpec, CLOSED* aToPair ) const
{
    const DRC_ENGINE* engine = m_board->GetDesignSettings().m_DRCEngine.get();

    if( !engine || aSpec.mode == PNS::RM_MarkObstacles )
        return;

    // A probe on each named area tells what the rules say there; where they don't ask for a place, one probe is enough
    std::vector<std::pair<const ZONE*, SHAPE_POLY_SET>> areas;

    auto add =
            [&]( const ZONE* aZone )
            {
                if( !aZone->GetZoneName().IsEmpty() && aZone->IsOnCopperLayer() )
                    areas.emplace_back( aZone, aZone->GetBoardOutline() );
            };

    if( std::ranges::any_of( std::initializer_list<DRC_CONSTRAINT_T>{ DISALLOW_CONSTRAINT, TRACK_WIDTH_CONSTRAINT,
                                                                      VIA_DIAMETER_CONSTRAINT, HOLE_SIZE_CONSTRAINT,
                                                                      ANNULAR_WIDTH_CONSTRAINT },
                             [&]( DRC_CONSTRAINT_T aType ) { return engine->HasGeometryDependentRules( aType ); } )
        || ( aToPair && engine->HasGeometryDependentRules( DIFF_PAIR_GAP_CONSTRAINT ) ) )
    {
        for( const ZONE* zone : m_board->Zones() )
            add( zone );

        for( const FOOTPRINT* footprint : m_board->Footprints() )
        {
            for( const ZONE* zone : footprint->Zones() )
                add( zone );
        }
    }

    const VECTOR2I off = m_board->GetBoundingBox().GetOrigin() - VECTOR2I( 1, 1 ) * pcbIUScale.mmToIU( 10 );

    // aProbe tells the rule that such an item breaks at a place.  Areas where it is not allowed; the whole layer if it is
    // allowed nowhere.
    auto forbid =
            [&]( int aLayer, const auto& aProbe, CLOSED* aClosed ) -> std::pair<std::vector<SHAPE_POLY_SET>, bool>
            {
                std::vector<SHAPE_POLY_SET>   forbidden;
                const std::optional<wxString> atLarge = aProbe( off );
                const bool                    elsewhere = !atLarge;
                bool                          somewhere = elsewhere;

                if( atLarge && aClosed )
                    aClosed->emplace( *atLarge, wxEmptyString );

                for( auto& [zone, outline] : areas )
                {
                    if( aLayer >= 0 && !zone->IsOnLayer( boardLayer( aLayer ) ) )
                        continue;

                    outline.CacheTriangulation();

                    if( !outline.IsTriangulationUpToDate() || !outline.TriangulatedPolyCount()
                        || !outline.TriangulatedPolygon( 0 )->GetTriangleCount() )
                    {
                        continue;
                    }

                    VECTOR2I a, b, c;
                    outline.TriangulatedPolygon( 0 )->GetTriangle( 0, a, b, c );

                    if( const std::optional<wxString> rule = aProbe( a / 3 + b / 3 + c / 3 ) )
                    {
                        forbidden.push_back( outline );

                        if( aClosed && elsewhere )
                            aClosed->emplace( *rule, zone->GetZoneName() );
                    }
                    else
                    {
                        somewhere = true;
                    }
                }

                // Allowed in some areas only: the router will tell
                return { elsewhere ? forbidden : std::vector<SHAPE_POLY_SET>(), !somewhere };
            };

    for( auto it = aSpec.widths.begin(); it != aSpec.widths.end(); )
    {
        const auto [layer, width] = *it;
        auto [forbidden, everywhere] = forbid( layer,
                [&, layer = layer, width = width]( const VECTOR2I& aPos )
                {
                    const SEG    seg( aPos, aPos + VECTOR2I( 1000, 0 ) );
                    PNS::SEGMENT track( seg, m_net );
                    track.SetLayer( layer );
                    track.SetWidth( width );

                    std::optional<wxString> rule = violationOf( track );

                    if( !rule && aToPair )
                        rule = gapViolation( seg, seg, layer, m_sizes.at( layer ).DiffPairGap() );

                    return rule;
                },
                aToPair );

        aSpec.noTracks[layer] = std::move( forbidden );
        it = everywhere ? aSpec.widths.erase( it ) : std::next( it );
    }

    if( !aSpec.vias )
        return;

    auto [forbidden, everywhere] = forbid( -1,
            [&]( const VECTOR2I& aPos )
            { return violationOf( PNS::VIA( aPos, aSpec.viaLayers, aSpec.viaDiameter, aSpec.viaDrill, m_net ) ); },
            nullptr );

    aSpec.noVias = std::move( forbidden );
    aSpec.vias = !everywhere;
}


bool API_ROUTER::keepLocks( PNS::NODE* aNode ) const
{
    constexpr int TRACK = PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T;

    PNS::NODE::ITEM_VECTOR removed;
    PNS::NODE::ITEM_VECTOR added;
    bool                   any = false;

    aNode->GetUpdatedItems( removed, added );

    for( PNS::ITEM* old : removed )
    {
        // One that was only moved keeps its parent, and the lock with it
        if( !old->OfKind( TRACK ) || !old->Parent() || !old->Parent()->IsLocked()
            || std::ranges::any_of( added, [&]( PNS::ITEM* aItem ) { return aItem->Parent() == old->Parent(); } ) )
        {
            continue;
        }

        const PNS::LINE line = m_router->GetWorld()->AssembleLine( static_cast<PNS::LINKED_ITEM*>( old ) );

        for( PNS::ITEM* item : added )
        {
            if( !item->OfKind( TRACK ) || item->Net() != old->Net() || !item->Layers().Overlaps( old->Layers() ) )
                continue;

            const PNS::LINE now = aNode->AssembleLine( static_cast<PNS::LINKED_ITEM*>( item ) );
            const auto      ends = { line.CPoint( 0 ), line.CLastPoint() };

            // The far end stays where it is
            if( std::ranges::find( ends, now.CPoint( 0 ) ) != ends.end()
                || std::ranges::find( ends, now.CLastPoint() ) != ends.end() )
            {
                item->Mark( item->Marker() | PNS::MK_LOCKED );
                any = true;
            }
        }
    }

    return any;
}


void API_ROUTER::addRemark( const wxString& aRemark, RESULT& aResult )
{
    if( !aRemark.IsEmpty() )
        aResult.message += ( aResult.message.IsEmpty() ? wxS( "" ) : wxS( "  " ) ) + aRemark;
}


void API_ROUTER::startClock( double aSeconds )
{
    m_maxSeconds = aSeconds;
    m_end = std::chrono::steady_clock::now() + std::chrono::milliseconds( static_cast<int64_t>( aSeconds * 1000 ) );
    m_router->SetDeadline( m_end );
}


double API_ROUTER::secondsLeft() const
{
    return std::chrono::duration<double>( m_end - std::chrono::steady_clock::now() ).count();
}


std::optional<wxString> API_ROUTER::tooSlowToJudge( int aFills ) const
{
    const double least = aFills * m_planes->SecondsPerFill();

    if( least == 0 || least <= secondsLeft() )
        return std::nullopt;

    return _( "What this does to the filled zones is judged by filling them on trial." ) + wxS( "  " ) + timeAdvice();
}


int API_ROUTER::secondsNeeded() const
{
    // Never less than twice what was not enough: a busy machine takes longer than the last time
    const double enough = std::max( 2 * m_maxSeconds, m_mostFills * m_planes->SecondsLastFill() + 5 );

    return (int) std::ceil( std::min( enough, 3600.0 ) );
}


wxString API_ROUTER::timeAdvice() const
{
    return wxString::Format( _( "On this board that takes about %d seconds, and up to %d times that if it shows "
                                "harm: allow max_seconds of %d or more.  KiCad stands still meanwhile, so better do it "
                                "on a copy without a window." ),
                             (int) std::ceil( m_planes->SecondsLastFill() ), m_mostFills, secondsNeeded() );
}


bool API_ROUTER::isLate()
{
    m_wasLate |= m_router->IsPastDeadline();
    return m_wasLate;
}


wxString API_ROUTER::timeRemark() const
{
    if( !m_wasLate && !m_router->TimedOut() )
        return wxString();

    return _( "A time limit was reached on the way; with less load on the machine the result may differ." );
}


wxString API_ROUTER::remarksOn( const std::vector<BOARD_ITEM*>& aMoved ) const
{
    SHAPE_POLY_SET board;
    const bool     hasOutline = m_board->GetBoardPolygonOutlines( board, false );
    wxString       remarks;

    auto add = [&]( const wxString& aRemark ) { remarks += ( remarks.IsEmpty() ? wxS( "" ) : wxS( "  " ) ) + aRemark; };

    for( BOARD_ITEM* item : aMoved )
    {
        if( item->Type() != PCB_FOOTPRINT_T )
            continue;

        FOOTPRINT* footprint = static_cast<FOOTPRINT*>( item );

        if( hasOutline
            && ( !board.Contains( footprint->GetPosition() )
                 || std::ranges::any_of( footprint->Pads(),
                                         [&]( PAD* aPad ) { return !board.Contains( aPad->GetPosition() ); } ) ) )
        {
            add( wxString::Format( _( "%s is off the board." ), footprint->GetReference() ) );
        }

        for( FOOTPRINT* other : m_board->Footprints() )
        {
            if( other == footprint )
                continue;

            for( PCB_LAYER_ID layer : { F_CrtYd, B_CrtYd } )
            {
                const SHAPE_POLY_SET& own = footprint->GetCourtyard( layer );
                const SHAPE_POLY_SET& others = other->GetCourtyard( layer );

                if( own.OutlineCount() && others.OutlineCount() && own.BBox().Intersects( others.BBox() )
                    && own.Collide( &others, 0 ) )
                {
                    add( wxString::Format( _( "The courtyards of %s and %s overlap." ), footprint->GetReference(),
                                           other->GetReference() ) );
                }
            }
        }
    }

    return remarks;
}


void API_ROUTER::lockLooseContacts()
{
    PNS::NODE* world = m_router->GetWorld();

    lockHandsOff();

    std::map<PNS::NET_HANDLE, std::vector<PNS::ITEM*>> nets;

    for( PNS::ITEM* item : world->AllItems() )
    {
        if( item->Net() && item->IsRoutable() && !item->IsVirtual()
            && item->OfKind( PNS::ITEM::SOLID_T | PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T ) )
        {
            nets[item->Net()].push_back( item );
        }
    }

    for( const std::vector<PNS::ITEM*>& items : nets | std::views::values )
    {
        // What hangs together by joints does so whatever else it touches
        std::unordered_map<const PNS::ITEM*, const PNS::ITEM*> parent;
        std::vector<BOX2I>                                     boxes;

        auto root =
                [&]( const PNS::ITEM* aItem )
                {
                    while( parent.try_emplace( aItem, aItem ).first->second != aItem )
                        aItem = parent[aItem] = parent[parent[aItem]];

                    return aItem;
                };

        for( const PNS::ITEM* item : items )
        {
            boxes.push_back( NET_COPPER::BBox( item ) );

            for( int i = 0; i < item->AnchorCount(); ++i )
            {
                if( const PNS::JOINT* joint = world->FindJoint( item->Anchor( i ), item ) )
                {
                    for( const PNS::ITEM* linked : joint->LinkList() )
                        parent[root( linked )] = root( item );
                }
            }
        }

        constexpr int MOVABLE = PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T | PNS::ITEM::VIA_T;

        for( size_t i = 0; i < items.size(); ++i )
        {
            for( size_t j = i + 1; j < items.size(); ++j )
            {
                if( !boxes[i].Intersects( boxes[j] ) || root( items[i] ) == root( items[j] )
                    || !NET_COPPER::Touch( items[i], items[j] ) )
                {
                    continue;
                }

                // The router leaves the ends of a track where they are, unless they are at a via
                auto stays =
                        [&]( const PNS::ITEM* aItem, const PNS::ITEM* aOn )
                        {
                            if( !aItem->OfKind( PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T ) )
                                return !aItem->OfKind( MOVABLE );

                            const SHAPE* shape = aOn->Shape( aItem->Layer() );
                            return shape->Collide( aItem->Anchor( 0 ) ) || shape->Collide( aItem->Anchor( 1 ) );
                        };

                for( const auto& [item, on] : { std::pair( items[i], items[j] ), std::pair( items[j], items[i] ) } )
                {
                    if( !stays( item, on ) )
                        item->Mark( item->Marker() | PNS::MK_LOCKED );
                }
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

        int ring = bds.m_ViasMinAnnularWidth;

        if( bds.m_DRCEngine )
        {
            PCB_VIA probe( m_board );
            probe.SetFlags( ROUTER_TRANSIENT );
            probe.SetNet( m_net );
            probe.SetPosition( aPos );

            const DRC_CONSTRAINT rule = bds.m_DRCEngine->EvalRules( ANNULAR_WIDTH_CONSTRAINT, &probe, nullptr, boardId );

            if( !rule.IsNull() && rule.GetSeverity() != RPT_SEVERITY_IGNORE && rule.GetValue().HasMin() )
                ring = std::max( ring, rule.GetValue().Min() );
        }

        if( sizes.ViaDiameter() - sizes.ViaDrill() < 2 * ring )
        {
            if( aConnection.viaDiameter )
                return _( "The via's copper ring is narrower than the design rules allow." );

            sizes.SetViaDiameter( sizes.ViaDrill() + 2 * ring );
        }

        m_sizes[layer] = sizes;
    }

    return std::nullopt;
}


std::vector<NET_COPPER::ISLAND> API_ROUTER::islandsOf( const NETINFO_ITEM* aNet ) const
{
    std::shared_ptr<CN_CONNECTIVITY_ALGO> connectivity = m_board->GetConnectivity()->GetConnectivityAlgo();
    std::vector<NET_COPPER::ISLAND>       islands;

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetNet() != aNet || zone->IsTeardropArea() || !connectivity->ItemExists( zone )
            || ( m_commit->GetStatus( zone ) & CHT_TYPE ) == CHT_REMOVE )
        {
            continue;
        }

        for( CN_ITEM* item : connectivity->ItemEntry( zone ).GetItems() )
        {
            if( CN_ZONE_LAYER* fill = dynamic_cast<CN_ZONE_LAYER*>( item ); fill && fill->HasValidOutline() )
                islands.push_back( { fill, m_iface->GetPNSLayerFromBoardLayer( fill->GetLayer() ) } );
        }
    }

    return islands;
}


bool API_ROUTER::addGoal( PLAN& aPlan, const NET_COPPER& aCopper, int aMember, const std::optional<VECTOR2I>& aPosition )
{
    const PNS::ITEM* item = aCopper.Item( aMember );

    if( !item )
    {
        const NET_COPPER::ISLAND& island = aCopper.Island( aMember );
        aPlan.goals.fills.push_back( { &island.fill->GetOutline(), island.layer } );
        return true;
    }

    if( aPosition && item->OfKind( PNS::ITEM::SOLID_T | PNS::ITEM::SEGMENT_T )
        && !item->Shape( item->Layer() )->Collide( *aPosition ) )
    {
        return false;
    }

    // One that is to stay as it is, is joined at its ends: elsewhere it would be cut up, and what hangs over then taken off
    const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( item );

    if( segment && ( aPosition || handsOff( item ) > HANDS_OFF::GROUPED ) )
    {
        SEG where = segment->Seg();

        if( aPosition )
            where.A = where.B = where.NearestPoint( *aPosition );

        aPlan.goals.targets.push_back( { where, item->Layers() } );
    }
    else if( aPosition && item->OfKind( PNS::ITEM::SOLID_T ) )
    {
        aPlan.goals.targets.push_back( { SEG( *aPosition, *aPosition ), item->Layers() } );
    }
    else
    {
        for( int i = 0; i < item->AnchorCount(); ++i )
            aPlan.goals.targets.push_back( { SEG( item->Anchor( i ), item->Anchor( i ) ), item->Layers() } );
    }

    return true;
}


tl::expected<API_ROUTER::PLAN, wxString> API_ROUTER::makePlan( const CONNECTION& aConnection, bool& aAlreadyConnected )
{
    const NET_COPPER copper( m_router->GetWorld(), m_net, islandsOf( m_net ) );
    PLAN             plan;

    // An end's own items and islands, by index
    auto membersOf =
            [&]( const END& aEnd ) -> std::vector<int>
            {
                std::vector<int> members;

                if( !aEnd.item )
                {
                    const std::vector<PNS::ITEM*> hit = itemsAt( *aEnd.position );

                    for( int i = 0; i < copper.Size(); ++i )
                    {
                        if( std::find( hit.begin(), hit.end(), copper.Item( i ) ) != hit.end() )
                            members.push_back( i );
                    }

                    return members;
                }

                double nearest = std::numeric_limits<double>::max();

                for( int i = 0; i < copper.Size(); ++i )
                {
                    if( const PNS::ITEM* item = copper.Item( i ) )
                    {
                        if( item->Parent() == aEnd.item )
                            members.push_back( i );

                        continue;
                    }

                    if( copper.Island( i ).fill->Parent() != aEnd.item )
                        continue;

                    if( !aEnd.position )
                    {
                        members.push_back( i );
                        continue;
                    }

                    // The ratsnest names a point on the outline of the island it means
                    const SHAPE_LINE_CHAIN& outline = copper.Island( i ).fill->GetOutline();
                    const double distance = outline.PointInside( *aEnd.position )
                                                    ? 0.0
                                                    : outline.Distance( *aEnd.position, true );

                    if( distance < nearest )
                    {
                        nearest = distance;
                        members = { i };
                    }
                }

                return members;
            };

    const wxString offItem = _( "The position given for an end is not on its item." );

    // Where to
    std::vector<int> startMembers = membersOf( aConnection.start );
    std::set<int>    startGroups;

    for( int member : startMembers )
        startGroups.insert( copper.Group( member ) );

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
        endMembers.resize( copper.Size() );
        std::iota( endMembers.begin(), endMembers.end(), 0 );

        // A plane may wait for its first connection, but scraps of fill nothing is connected to lead nowhere
        std::set<int>                                    alive;
        std::map<std::pair<const BOARD_ITEM*, int>, int> largest;

        for( int i = 0; i < copper.Size(); ++i )
        {
            if( copper.Item( i ) )
            {
                alive.insert( copper.Group( i ) );
                continue;
            }

            const NET_COPPER::ISLAND& island = copper.Island( i );
            auto [it, first] = largest.try_emplace( { island.fill->Parent(), island.layer }, i );

            if( !first && copper.Island( it->second ).fill->GetOutline().Area() < island.fill->GetOutline().Area() )
                it->second = i;
        }

        for( const auto& [zone, i] : largest )
            alive.insert( copper.Group( i ) );

        std::erase_if( endMembers, [&]( int aMember ) { return !alive.count( copper.Group( aMember ) ); } );
    }

    const bool anyEnd = !endMembers.empty();
    std::erase_if( endMembers, [&]( int aMember ) { return startGroups.count( copper.Group( aMember ) ) > 0; } );

    if( ( anyEnd || !aConnection.end ) && endMembers.empty() )
    {
        aAlreadyConnected = true;
        return plan;
    }

    for( int member : endMembers )
    {
        if( !addGoal( plan, copper, member, aConnection.end ? aConnection.end->position : std::nullopt ) )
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

        plan.starts = { { addAnchor( *aConnection.start.position, layer ), { *aConnection.start.position, layer } } };
        return plan;
    }

    // Pads of different shapes by layer are several items
    PNS::ITEM*       startItem = nullptr;
    std::vector<int> startLayers;

    for( int member : startMembers )
    {
        PNS::ITEM* item = copper.Item( member );

        if( startItem && item->Parent() != startItem->Parent() )
            continue;

        for( const auto& [layer, sizes] : m_sizes )
        {
            if( !item->Layers().Overlaps( layer ) || ( wantedLayer >= 0 && layer != wantedLayer ) )
                continue;

            if( !startItem )
                startItem = item;

            startLayers.push_back( layer );
        }
    }

    if( !startItem )
        return tl::unexpected( _( "The start is not on any of the layers allowed." ) );

    const std::optional<VECTOR2I>& position = aConnection.start.position;

    if( position && !startItem->Shape( startLayers.front() )->Collide( *position ) )
        return tl::unexpected( offItem );

    VECTOR2I start;

    if( startItem->OfKind( PNS::ITEM::SEGMENT_T ) && position )
    {
        start = static_cast<PNS::SEGMENT*>( startItem )->Seg().NearestPoint( *position );
    }
    else if( startItem->OfKind( PNS::ITEM::SOLID_T ) && position )
    {
        start = *position;
    }
    else
    {
        // The end of the track that is nearer to where it goes
        double nearest = std::numeric_limits<double>::max();

        start = startItem->Anchor( 0 );

        for( int i = 0; i < startItem->AnchorCount(); ++i )
        {
            const VECTOR2I anchor = startItem->Anchor( i );
            const VECTOR2I ref = position.value_or( anchor );

            for( const ROUTE_SEARCH::TARGET& target : plan.goals.targets )
            {
                const double distance = position ? ( ref - anchor ).EuclideanNorm() : target.where.Distance( anchor );

                if( distance < nearest )
                {
                    nearest = distance;
                    start = anchor;
                }
            }
        }
    }

    for( int layer : startLayers )
        plan.starts.push_back( { startItem, { start, layer } } );

    return plan;
}


ROUTE_SEARCH::RESULT API_ROUTER::findPath( const ROUTE_SEARCH& aSearch, const PLAN& aPlan,
                                           const std::vector<WAYPOINT>& aWaypoints, bool aShove ) const
{
    std::vector<ROUTE_SEARCH::POINT> path;
    std::vector<ROUTE_SEARCH::POINT> starts;

    for( const PLAN::START& start : aPlan.starts )
        starts.push_back( start.point );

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

        ROUTE_SEARCH::RESULT part = aSearch.Find( starts, goals, aShove );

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

        starts = { { waypoint.position, path.back().layer } };
    }

    ROUTE_SEARCH::RESULT result = aSearch.Find( starts, aPlan.goals, aShove );

    if( result.found )
    {
        append( result.path );
        result.path = std::move( path );
    }

    return result;
}


API_ROUTER::CHANGES API_ROUTER::changesOf( PNS::NODE* aNode )
{
    PNS::NODE::ITEM_VECTOR removed;
    PNS::NODE::ITEM_VECTOR added;
    CHANGES                changes;

    aNode->GetUpdatedItems( removed, added );

    auto count =
            [&]( const PNS::ITEM* aItem, int aSign )
            {
                double length = 0;

                if( aItem->IsVirtual() )
                    return;

                if( aItem->OfKind( PNS::ITEM::VIA_T ) )
                    changes.cost += aSign * VIA_WORTH;
                else if( aItem->OfKind( PNS::ITEM::SEGMENT_T ) )
                    length = static_cast<const PNS::SEGMENT*>( aItem )->Seg().Length();
                else if( aItem->OfKind( PNS::ITEM::ARC_T ) )
                    length = static_cast<const PNS::ARC*>( aItem )->CArc().GetLength();

                changes.cost += aSign * length;

                if( aItem->Net() == m_net )
                    changes.length += aSign * length;
            };

    std::set<PNS::NET_HANDLE> nets;

    // The board may have had violations before; a track that was in one and is only cut up now may stay
    std::set<PNS::ITEM*>                          known;
    std::set<std::pair<PNS::NET_HANDLE, wxString>> knownViolations;

    for( PNS::ITEM* item : removed )
    {
        count( item, -1 );
        nets.insert( item->Net() );

        if( const std::optional<wxString> violation = violationOf( *item ) )
            knownViolations.emplace( item->Net(), *violation );

        const HANDS_OFF hands = handsOff( item );

        // The client may join a route to a locked or grouped track and so cut it up; to lay another anew is no reason to
        if( hands == HANDS_OFF::HELD || ( m_relaying && item->Net() == m_net && hands <= HANDS_OFF::GROUPED ) )
            changes.offLimits = true;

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

        if( const std::optional<wxString> violation = violationOf( *item );
            violation && !knownViolations.count( { item->Net(), *violation } ) && changes.violation.IsEmpty() )
        {
            changes.violation = *violation;
            changes.violationAt = ( item->Anchor( 0 ) + item->Anchor( item->AnchorCount() - 1 ) ) / 2;
        }
    }

    for( PNS::NET_HANDLE net : nets )
    {
        // Copper without a net has nothing to stay connected to
        if( !net || static_cast<NETINFO_ITEM*>( net )->GetNetCode() <= 0 )
            continue;

        const std::vector<NET_COPPER::ISLAND> islands = islandsOf( static_cast<NETINFO_ITEM*>( net ) );

        const NET_COPPER before( m_router->GetWorld(), net, islands );
        const NET_COPPER after( aNode, net, islands );

        // A plane that loses a via nothing else hangs on is no worse off
        if( after.ItemGroupCount() > before.ItemGroupCount() || broken( promiseOf( before ), after ) )
            changes.parted.push_back( net );
    }

    return changes;
}


wxString API_ROUTER::partedMessage( const CHANGES& aChanges )
{
    wxString names;

    for( PNS::NET_HANDLE net : aChanges.parted )
        names += ( names.empty() ? "" : ", " ) + static_cast<NETINFO_ITEM*>( net )->GetNetname();

    return wxString::Format( _( "Tracks that are locked or touch off their ends and centers would come apart: %s." ), names );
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
    m_followed++;

    const auto start = std::find_if( aPlan.starts.begin(), aPlan.starts.end(),
                                     [&]( const PLAN::START& aStart )
                                     { return aStart.point.pos == aPath.front().pos && aStart.point.layer == layer; } );

    wxCHECK( start != aPlan.starts.end(), std::nullopt );

    m_router->UpdateSizes( m_sizes.at( layer ) );
    m_router->SetFailureReason( wxEmptyString );

    if( !m_router->StartRouting( aPath.front().pos, start->item, layer ) )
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
                if( isLate() )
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

        if( via )
            m_router->ToggleViaPlacement();

        if( isLate() )
            return fail( target );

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

    if( changes.offLimits )
    {
        aResult.status = RTS_BLOCKED;
        aResult.message = _( "This would change what another client is editing." );
        aResult.reached = aPath.back().pos;
        aResult.wanted = aPath.back().pos;
        aResult.reachedLayer = boardLayer( layer );
        m_router->StopRouting();
        return std::nullopt;
    }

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

    if( !changes.violation.IsEmpty() && m_settings->Mode() != PNS::RM_MarkObstacles )
    {
        aResult.status = RTS_BLOCKED;
        aResult.message = wxString::Format( _( "The router's result would violate %s." ), changes.violation );
        aResult.reached = changes.violationAt;
        aResult.wanted = changes.violationAt;
        aResult.reachedLayer = boardLayer( layer );
        m_router->StopRouting();
        return std::nullopt;
    }

    const std::vector<NET_COPPER::ISLAND> islands = islandsOf( m_net );

    if( NET_COPPER( node, m_net, islands ).GroupCount()
        >= NET_COPPER( m_router->GetWorld(), m_net, islands ).GroupCount() )
    {
        return fail( aPath.back().pos );
    }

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


wxString API_ROUTER::harmMessage( const PLANE_CHECK::HARM& aHarm ) const
{
    wxString message;

    auto list =
            []( const std::set<wxString>& aNames )
            {
                wxString all;

                for( const wxString& name : aNames )
                    all += ( all.IsEmpty() ? wxS( "" ) : wxS( ", " ) ) + name;

                return all;
            };

    if( !aHarm.parted.empty() )
    {
        std::set<wxString> names;

        for( const NETINFO_ITEM* net : aHarm.parted )
            names.insert( net->GetNetname() );

        message = wxString::Format( _( "This would cut the filled zones of %s apart: pads would lose their "
                                       "connection." ),
                                    list( names ) );
    }

    if( !aHarm.starved.empty() )
    {
        std::set<wxString> names;

        for( const auto& [padId, zone, layer] : aHarm.starved )
        {
            if( const PAD* pad = dynamic_cast<PAD*>( m_board->ResolveItem( padId, true ) ) )
                names.insert( pad->GetParentFootprint()->GetReference() + wxS( "." ) + pad->GetNumber() );
        }

        message += ( message.IsEmpty() ? wxS( "" ) : wxS( "  " ) )
                   + wxString::Format( _( "This would leave too few thermal spokes to %s." ), list( names ) );
    }

    // What was suspected so far may have been so before
    if( aHarm.unknown )
    {
        message = _( "There was no time left to judge what this does to the filled zones, by filling them on trial." )
                  + wxS( "  " ) + timeAdvice();
    }

    return message;
}


bool API_ROUTER::isForbidden( const PLANE_CHECK::HARM& aHarm ) const
{
    return m_settings->Mode() != PNS::RM_MarkObstacles && !aHarm.IsNone();
}


API_ROUTER::RESULT API_ROUTER::refusal( const PLANE_CHECK::HARM& aHarm ) const
{
    RESULT result;

    result.status = RTS_BLOCKED;
    result.message = harmMessage( aHarm );
    return result;
}


ROUTE_SEARCH::SPEC API_ROUTER::searchSpec( bool aVias, CLOSED* aToPair ) const
{
    const PNS::SIZES_SETTINGS& sizes = m_sizes.begin()->second;
    ROUTE_SEARCH::SPEC         spec;

    spec.net = m_net;
    spec.vias = aVias;
    spec.viaDiameter = sizes.ViaDiameter();
    spec.viaDrill = sizes.ViaDrill();
    spec.viaLayers = m_iface->GetViaLayerRange( sizes );
    spec.mode = m_settings->Mode();

    for( const auto& [layer, layerSizes] : m_sizes )
        spec.widths[layer] = aToPair ? layerSizes.DiffPairWidth() : layerSizes.TrackWidth();

    addForbidden( spec, aToPair );
    return spec;
}


VECTOR2I API_ROUTER::nearestGoal( const PLAN& aPlan, const VECTOR2I& aPos )
{
    VECTOR2I nearest = aPos;
    double   distance = std::numeric_limits<double>::max();

    for( const ROUTE_SEARCH::TARGET& target : aPlan.goals.targets )
    {
        if( target.where.Distance( aPos ) < distance )
        {
            distance = target.where.Distance( aPos );
            nearest = target.where.NearestPoint( aPos );
        }
    }

    return nearest;
}


API_ROUTER::AREAS API_ROUTER::searchAreas( const PLAN& aPlan, const std::vector<WAYPOINT>& aWaypoints ) const
{
    BOX2I    board = m_board->GetBoardEdgesBoundingBox();
    VECTOR2I start;
    VECTOR2I goal;
    double   distance = std::numeric_limits<double>::max();

    if( board.GetWidth() <= 0 || board.GetHeight() <= 0 )
        board = m_board->GetBoundingBox();

    for( const PLAN::START& candidate : aPlan.starts )
    {
        const VECTOR2I pos = candidate.point.pos;
        const VECTOR2I nearest = nearestGoal( aPlan, pos );

        if( ( nearest - pos ).EuclideanNorm() < distance )
        {
            distance = ( nearest - pos ).EuclideanNorm();
            start = pos;
            goal = nearest;
        }
    }

    BOX2I nearby( start, VECTOR2I( 0, 0 ) );
    nearby.Merge( goal );

    for( const WAYPOINT& waypoint : aWaypoints )
        nearby.Merge( waypoint.position );

    board.Merge( nearby );
    nearby.Inflate( std::max<int64_t>( pcbIUScale.mmToIU( 5 ), ( nearby.GetWidth() + nearby.GetHeight() ) / 4 ) );

    return { nearby.Intersect( board ), board };
}


API_ROUTER::RESULT API_ROUTER::lay( const PLAN& aPlan, const std::vector<WAYPOINT>& aWaypoints, bool aVias,
                                    double aLimit )
{
    const ROUTE_SEARCH::SPEC spec = searchSpec( aVias );
    const AREAS              areas = searchAreas( aPlan, aWaypoints );

    // Near the connection first, then the whole board, both on a coarse grid first
    const int  coarse = pcbIUScale.mmToIU( 0.1 );
    const int  fine = pcbIUScale.mmToIU( 0.05 );
    const auto tries = { std::make_pair( areas.nearby, coarse ), std::make_pair( areas.board, coarse ),
                         std::make_pair( areas.nearby, fine ), std::make_pair( areas.board, fine ) };

    constexpr int    NODES = 8'000'000;    // per layer, for boards of half a meter
    const int        AVOIDED = pcbIUScale.mmToIU( 0.3 );    // around where the router got stuck
    constexpr double LONGER = 1.1;         // than the path that was found, for a loosely led route to be kept

    RESULT                result;
    std::optional<RESULT> blocked;
    std::optional<RESULT> harmful;      // the last way that would have done harm

    int                              settled = 0;   // the grid for which a larger area won't help

    // Where the router was, and what to keep away from it
    std::vector<std::pair<ROUTE_SEARCH::POINT, int>> stuck;

    int  trials = 3;        // of filling the zones, as each may take a second
    bool aside = false;     // whether the path goes around something for the zones' sake

    // No route on the boards tried needed more, and each may take a second where pads are dense
    const int giveUp = m_followed + 12;

    for( auto [area, step] : tries )
    {
        if( settled == step )
            continue;

        const int wanted = step;
        area.Inflate( step );

        while( ( (int64_t) area.GetWidth() / step ) * ( area.GetHeight() / step ) > NODES )
            step *= 2;

        ROUTE_SEARCH search( *m_router, spec, area, step );

        for( const auto& [point, radius] : stuck )
            search.Avoid( point.pos, point.layer, radius );

        auto avoid =
                [&]( const VECTOR2I& aPos, int aLayer, int aRadius )
                {
                    stuck.push_back( { { aPos, aLayer }, aRadius } );
                    search.Avoid( aPos, aLayer, aRadius );
                };

        // The cheapest path; one where the router has nothing to shove; one that avoids where it was stuck
        for( bool shove : { true, false, true } )
        {
            ROUTE_SEARCH::RESULT found = findPath( search, aPlan, aWaypoints, shove );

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

                    const VECTOR2I toward = nearestGoal( aPlan, result.reached );
                    result.remaining = ( toward - result.reached ).EuclideanNorm();
                    blockersBetween( found.nearest.pos, toward, found.nearest.layer, result );
                }

                if( isLate() )
                    return blocked ? *blocked : result;

                break;
            }

            double planned = 0;

            for( size_t i = 1; i < found.path.size(); ++i )
                planned += ( found.path[i].pos - found.path[i - 1].pos ).EuclideanNorm();

            if( planned > aLimit )
                return result;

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

                // The router doesn't know what the path keeps away from, and would cut the corner
                if( lead != LEAD::PINNED && corners && aside )
                    continue;

                RESULT                 attempt;
                std::optional<CHANGES> outcome = follow( found.path, aPlan, lead, attempt );

                if( !outcome )
                {
                    attempt.remaining = ( nearestGoal( aPlan, attempt.reached ) - attempt.reached ).EuclideanNorm();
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

                if( std::optional<CHANGES> outcome = follow( found.path, aPlan, *best, attempt ) )
                {
                    changes = *outcome;
                    laid = true;
                }
                else
                {
                    blocked = attempt;
                }
            }

            // The rest may take its time, too much for a mere improvement
            if( laid && ( changes.cost > aLimit || ( aLimit != std::numeric_limits<double>::max() && isLate() ) ) )
            {
                m_router->StopRouting();
                return result;
            }

            PLANE_CHECK::HARM harm;

            if( laid )
            {
                if( !m_judgeLater )
                {
                    harm = harmDone( m_router->Placer()->CurrentNode( true ) );
                    trials--;
                    m_wasLate |= harm.unknown;      // other ways would have to be judged, too
                }

                // Not worth another try for a mere improvement
                if( !harm.IsNone() && aLimit != std::numeric_limits<double>::max() )
                {
                    m_router->StopRouting();
                    return result;
                }

                if( isForbidden( harm ) )
                {
                    const ROUTE_SEARCH::POINT& goal = found.path.back();

                    m_router->StopRouting();

                    if( harm.unknown && harmful )
                        return *harmful;

                    blocked = refusal( harm );
                    blocked->reached = blocked->wanted = goal.pos;
                    blocked->reachedLayer = boardLayer( goal.layer );

                    if( trials == 0 || isLate() )
                        return *blocked;

                    harmful = blocked;

                    // Some other way, then
                    for( const PLANE_CHECK::THERMAL& thermal : harm.starved )
                    {
                        const int         layer = m_iface->GetPNSLayerFromBoardLayer( std::get<PCB_LAYER_ID>( thermal ) );
                        const BOARD_ITEM* pad = m_board->ResolveItem( std::get<0>( thermal ), true );

                        // One the client has not pushed yet, or its zone
                        if( !pad || !m_board->ResolveItem( std::get<1>( thermal ), true ) )
                            continue;

                        // One on a layer the route doesn't use is starved by a via
                        for( const auto& [routed, sizes] : m_sizes )
                        {
                            if( routed == layer || !m_sizes.count( layer ) )
                            {
                                avoid( pad->GetPosition(), routed, m_planes->ReachOf( thermal, sizes.TrackWidth() ) );
                            }
                        }
                    }

                    for( size_t i = 1; i < found.path.size() && !harm.parted.empty(); ++i )
                        avoid( ( found.path[i - 1].pos + found.path[i].pos ) / 2, found.path[i].layer, AVOIDED );

                    settled = wanted;
                    aside = true;
                    continue;
                }
            }

            if( laid )
            {
                RESULT success;

                success.status = RTS_OK;

                for( const PNS::ITEM* item : changes.collisions )
                    addObstacle( item, success );

                if( !changes.violation.IsEmpty() )
                    success.message = wxString::Format( _( "This violates %s." ), changes.violation );
                else if( !harm.IsNone() )
                    success.message = harmMessage( harm );

                m_router->CommitRouting();
                lockLooseContacts();
                return success;
            }

            if( blocked->status == RTS_START_BLOCKED || m_followed >= giveUp || isLate() )
                return *blocked;

            settled = wanted;

            for( const VECTOR2I& pos : { blocked->reached, blocked->wanted } )
                avoid( pos, m_iface->GetPNSLayerFromBoardLayer( blocked->reachedLayer ), AVOIDED );
        }
    }

    return blocked ? *blocked : result;
}


PLANE_CHECK::HARM API_ROUTER::harmDone( PNS::NODE* aNode, const PLANE_CHECK::MOVE& aMove )
{
    const std::unique_ptr<PNS::NODE> since( m_start ? sinceStart( aNode ) : nullptr );
    PLANE_CHECK::HARM                harm = m_planes->Judge( m_start ? m_start.get() : m_router->GetWorld(),
                                                            since ? since.get() : aNode, aMove, m_end );

    std::erase_if( harm.parted, [&]( NETINFO_ITEM* aNet ) { return m_debts.count( aNet ); } );
    return harm;
}


tl::expected<API_ROUTER::RESULT, wxString> API_ROUTER::Route( const CONNECTION& aConnection )
{
    startClock( aConnection.maxSeconds );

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
        RESULT result;
        result.status = RTS_ALREADY_CONNECTED;
        result.message = aConnection.end ? _( "The two ends are connected already." )
                                         : _( "Nothing on this net is left to connect the start to." );

        if( std::ranges::any_of( m_board->Zones(),
                                 [&]( const ZONE* aZone )
                                 {
                                     return aZone->GetNet() == m_net && !aZone->GetIsRuleArea() && !aZone->IsTeardropArea()
                                            && !aZone->IsFilled();
                                 } ) )
        {
            result.message += _( "  It has zones that are not filled: refill them to connect to those." );
        }

        return result;
    }

    NETINFO_ITEM*    net = m_net;
    const NET_COPPER before( m_router->GetWorld(), net );
    const double     length = before.Length();
    const int        vias = before.ViaCount();

    if( std::optional<wxString> error = m_settings->Mode() == PNS::RM_MarkObstacles ? std::nullopt : tooSlowToJudge() )
        return tl::unexpected( *error );

    RESULT result = lay( *plan, aConnection.waypoints, aConnection.vias );

    auto refuse =
            [&]( RESULT aResult )
            {
                if( m_wasLate )
                {
                    addRemark( wxString::Format( _( "Given up as max_seconds was %g." ), aConnection.maxSeconds ),
                               aResult );
                }

                addRemark( timeRemark(), aResult );
                return aResult;
            };

    if( result.status != RTS_OK && aConnection.ripUp )
    {
        RESULT refused = result;

        m_layers = aConnection.layers;

        while( result.status != RTS_OK && makeRoom( *plan, aConnection.waypoints, aConnection.vias ) )
            result = lay( *plan, aConnection.waypoints, aConnection.vias );

        if( result.status != RTS_OK || !layRipped() )
            return refuse( refused );

        if( const PLANE_CHECK::HARM harm = harmDone( m_router->GetWorld() ); isForbidden( harm ) )
        {
            if( harm.unknown )
                addRemark( harmMessage( harm ), refused );
            else
                refused.message = harmMessage( harm );

            return refuse( refused );
        }
    }

    if( result.status != RTS_OK )
        return refuse( result );

    const NET_COPPER after( m_router->GetWorld(), net );

    result.net = net;
    result.length = after.Length() - length;
    result.vias = after.ViaCount() - vias;
    result.ripped = std::move( m_ripped );

    if( const PNS::NET_HANDLE other = m_iface->GetRuleResolver()->DpCoupledNet( net ) )
    {
        addRemark( wxString::Format( _( "%s and %s are a differential pair; this laid one of them, not coupled." ),
                                     net->GetNetname(), static_cast<NETINFO_ITEM*>( other )->GetNetname() ), result );
    }

    addRemark( timeRemark(), result );

    m_iface->Stage( *m_commit, result );
    return result;
}


tl::expected<API_ROUTER::RESULT, wxString> API_ROUTER::Drag( const std::vector<BOARD_ITEM*>& aItems,
                                                             const VECTOR2I& aOffset, double aMaxSeconds )
{
    startClock( aMaxSeconds );

    if( std::optional<wxString> error = syncWorld() )
        return tl::unexpected( *error );

    PNS::NODE*              world = m_router->GetWorld();
    PNS::ITEM_SET           dragged;
    std::vector<FOOTPRINT*> carried;    // without pads, unknown to the router
    PLANE_CHECK::MOVE       move = { {}, aOffset };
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
        if( isHeld( item ) )
            return tl::unexpected( _( "Another client is editing one of these items." ) );

        FOOTPRINT* footprint = dynamic_cast<FOOTPRINT*>( item );

        if( !footprint )
        {
            addItemsOf( item );
            onlyFootprints = false;
            continue;
        }

        const int before = dragged.Size();

        move.footprints.push_back( footprint );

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

    if( std::optional<wxString> error = force ? std::nullopt : tooSlowToJudge() )
        return tl::unexpected( *error );

    result.status = RTS_OK;

    // The router moves footprints by their pads.  It knows the copper, edges and areas of those without, but as obstacles.
    auto collidesCarried =
            [&]( PNS::NODE* aNode )
            {
                std::vector<PNS::ITEM*> own;

                for( const FOOTPRINT* footprint : carried )
                {
                    for( const ZONE* zone : footprint->Zones() )
                        std::ranges::copy( world->FindItemsByParent( zone ), std::back_inserter( own ) );

                    for( const BOARD_ITEM* shape : footprint->GraphicalItems() )
                        std::ranges::copy( world->FindItemsByParent( shape ), std::back_inserter( own ) );
                }

                for( const PNS::ITEM* item : own )
                {
                    if( !item->OfKind( PNS::ITEM::SOLID_T ) )
                        continue;

                    std::unique_ptr<PNS::SOLID> moved( static_cast<PNS::SOLID*>( item->Clone() ) );
                    PNS::NODE::OBSTACLES        before;
                    PNS::NODE::OBSTACLES        after;

                    world->QueryColliding( item, before );
                    moved->SetPos( moved->Pos() + aOffset );
                    aNode->QueryColliding( moved.get(), after );

                    for( const PNS::OBSTACLE& obstacle : after )
                    {
                        const bool known = std::ranges::any_of( before, [&]( const PNS::OBSTACLE& aOther )
                                                                        { return aOther.m_item == obstacle.m_item; } );

                        if( !known && std::ranges::find( own, obstacle.m_item ) == own.end() )
                            addObstacle( obstacle.m_item, result );
                    }
                }

                return !result.obstacles.empty();
            };

    if( dragged.Empty() )
    {
        if( collidesCarried( world ) && !force )
        {
            result.status = RTS_COLLISION;
            result.message = _( "There is no room for this move." );
            return result;
        }

        if( !force )
        {
            const PLANE_CHECK::HARM harm = harmDone( world, move );

            if( isForbidden( harm ) )
                return refusal( harm );

            addRemark( harmMessage( harm ), result );
        }
    }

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
        else if( const PNS::SEGMENT* segment = dyn_cast<const PNS::SEGMENT*>( dragged[0] );
                 segment && !( mode & PNS::DM_BLOCK ) )
        {
            // It is to lie on the line it was sent to
            const SEG wanted( segment->Seg().A + aOffset, segment->Seg().B + aOffset );
            bool      there = false;

            for( const PNS::ITEM* item : traces.CItems() )
            {
                if( const PNS::LINE* line = dyn_cast<const PNS::LINE*>( item ) )
                {
                    for( int i = 0; i < line->SegmentCount(); ++i )
                    {
                        const SEG now = line->CSegment( i );
                        there |= now.Length() > 0 && now.ApproxCollinear( wanted, pcbIUScale.mmToIU( 0.001 ) );
                    }
                }
            }

            arrived &= there;
        }

        if( changes.offLimits )
        {
            m_router->StopRouting();
            result.status = RTS_BLOCKED;
            result.message = _( "This would change what another client is editing." );
            return result;
        }

        if( !changes.parted.empty() )
        {
            m_router->StopRouting();
            result.status = RTS_BLOCKED;
            result.message = partedMessage( changes );
            return result;
        }

        if( !changes.violation.IsEmpty() && !force )
        {
            m_router->StopRouting();
            result.status = RTS_COLLISION;
            result.message = wxString::Format( _( "The tracks that follow would violate %s." ), changes.violation );
            return result;
        }

        if( !carried.empty() && collidesCarried( node ) )
            arrived = false;

        if( keepLocks( node ) )
            result.message = _( "Locked tracks followed; they are locked in their new shape too." );

        m_iface->KeepLocks( true );

        if( !force && arrived && changes.collisions.empty() )
        {
            const PLANE_CHECK::HARM harm = harmDone( node, move );

            if( isForbidden( harm ) )
            {
                m_router->StopRouting();
                return refusal( harm );
            }

            addRemark( harmMessage( harm ), result );
        }

        if( ( !force && ( !arrived || !changes.collisions.empty() ) )
            || !m_router->FixRoute( start + aOffset, nullptr, false, force ) )
        {
            m_router->StopRouting();
            result.status = RTS_COLLISION;
            result.message = _( "There is no room for this move." );
            addRemark( timeRemark(), result );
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

    addRemark( remarksOn( result.updated ), result );
    addRemark( timeRemark(), result );

    return result;
}
