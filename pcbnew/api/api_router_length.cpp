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
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <set>

#include <api/board/board_types.pb.h>

#include <base_units.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_rule.h>
#include <generators/pcb_tuning_pattern.h>
#include <length_delay_calculation/length_delay_calculation.h>
#include <pad.h>
#include <pcb_track.h>
#include <router/pns_line.h>
#include <router/pns_meander_placer.h>
#include <router/pns_router.h>
#include <router/pns_segment.h>
#include <router/pns_solid.h>
#include <router/pns_via.h>

using namespace kiapi::board::commands;


/// Less than this is no difference in length: meanders come out some nanometers off
static const int NOTHING = pcbIUScale.mmToIU( 0.01 );


static wxString inMm( int64_t aLength )
{
    return wxString::Format( wxT( "%.2f mm" ), pcbIUScale.IUTomm( aLength ) );
}


API_ROUTER::LENGTH API_ROUTER::lengthOf( NETINFO_ITEM* aNet ) const
{
    LENGTH_DELAY_CALCULATION* calculation = m_board->GetLengthCalculation();
    const DRC_ENGINE*         engine = m_board->GetDesignSettings().m_DRCEngine.get();
    const NET_COPPER          copper( m_router->GetWorld(), aNet, islandsOf( aNet ) );
    LENGTH                    length;

    std::vector<LENGTH_DELAY_CALCULATION_ITEM> items;
    std::set<const BOARD_ITEM*>                pads;
    std::set<int>                              padGroups;
    BOARD_CONNECTED_ITEM*                      ruled = nullptr;

    for( int i = 0; i < copper.Size(); ++i )
    {
        const PNS::ITEM* item = copper.Item( i );

        if( !item )
            continue;

        BOARD_ITEM* source = item->Parent() ? item->Parent() : item->GetSourceItem();

        if( item->OfKind( PNS::ITEM::SEGMENT_T | PNS::ITEM::ARC_T ) )
        {
            items.push_back( calculation->GetLengthCalculationItem( m_iface->StandInFor( *item ).get() ) );
        }
        else if( BOARD_CONNECTED_ITEM* connected = dynamic_cast<BOARD_CONNECTED_ITEM*>( source ) )
        {
            if( connected->Type() == PCB_PAD_T )
            {
                padGroups.insert( copper.Group( i ) );

                // A pad may be several items
                if( !pads.insert( connected ).second )
                    continue;
            }

            items.push_back( calculation->GetLengthCalculationItem( connected ) );
        }

        // The rules are asked about a track, if there is one
        if( source && source->IsConnected() && ( !ruled || ruled->Type() == PCB_PAD_T ) )
            ruled = static_cast<BOARD_CONNECTED_ITEM*>( source );
    }

    std::erase_if( items, []( const LENGTH_DELAY_CALCULATION_ITEM& aItem )
                   { return aItem.Type() == LENGTH_DELAY_CALCULATION_ITEM::TYPE::UNKNOWN; } );

    // As DRC_PROVIDER_MATCHED_LENGTH does
    constexpr PATH_OPTIMISATIONS optimisations = {
        .OptimiseVias = true, .MergeTracks = true, .OptimiseTracesInPads = true, .InferViaInPad = false
    };

    const LENGTH_DELAY_STATS stats = calculation->CalculateLengthDetails( items, optimisations );

    length.tracks = stats.TrackLength;
    length.vias = stats.ViaLength;
    length.padToDie = stats.PadToDieLength;
    length.viaCount = stats.NumVias;
    length.padCount = pads.size();
    length.isWhole = padGroups.size() <= 1;

    if( !engine || !ruled )
        return length;

    auto limits =
            [&]( DRC_CONSTRAINT_T aType ) -> MINOPTMAX<int>
            {
                const DRC_CONSTRAINT constraint =
                        const_cast<DRC_ENGINE*>( engine )->EvalRules( aType, ruled, nullptr, ruled->GetLayer() );

                if( constraint.IsNull() || constraint.GetSeverity() == RPT_SEVERITY_IGNORE
                    || constraint.GetOption( DRC_CONSTRAINT::OPTIONS::SKEW_WITHIN_DIFF_PAIRS ) )
                {
                    return {};
                }

                if( constraint.GetOption( DRC_CONSTRAINT::OPTIONS::TIME_DOMAIN ) )
                {
                    length.isTimed = true;
                    return {};
                }

                return constraint.GetValue();
            };

    length.allowed = limits( LENGTH_CONSTRAINT );

    if( const MINOPTMAX<int> skew = limits( SKEW_CONSTRAINT ); skew.HasMax() )
        length.maxSkew = skew.Max();

    return length;
}


tl::expected<std::vector<API_ROUTER::LENGTH>, wxString> API_ROUTER::Lengths( const std::vector<NETINFO_ITEM*>& aNets )
{
    if( std::optional<wxString> error = syncWorld() )
        return tl::unexpected( *error );

    std::vector<LENGTH> lengths;

    for( NETINFO_ITEM* net : aNets )
        lengths.push_back( lengthOf( net ) );

    return lengths;
}


std::vector<PNS::SEGMENT*> API_ROUTER::meanderBases( NETINFO_ITEM* aNet, const MATCH& aMatch, bool& aOffLimits )
{
    const NET_COPPER           copper( m_router->GetWorld(), aNet );
    std::vector<PNS::SEGMENT*> bases;

    for( int i = 0; i < copper.Size(); ++i )
    {
        PNS::SEGMENT* segment = dyn_cast<PNS::SEGMENT*>( copper.Item( i ) );

        if( !segment || ( aMatch.layers.any() && !aMatch.layers.test( boardLayer( segment->Layer() ) ) ) )
            continue;

        // The meander replaces all tracks from one joint to the next
        if( std::ranges::any_of( m_router->GetWorld()->AssembleLine( segment ).Links(),
                                 [&]( PNS::LINKED_ITEM* aLink ) { return handsOff( aLink ) <= HANDS_OFF::GROUPED; } ) )
        {
            aOffLimits = true;
            continue;
        }

        bases.push_back( segment );
    }

    std::ranges::stable_sort( bases, std::greater(), []( PNS::SEGMENT* aBase ) { return aBase->Seg().Length(); } );
    return bases;
}


std::optional<API_ROUTER::MEANDER> API_ROUTER::meander( PNS::SEGMENT* aBase, const VECTOR2I& aStart, const VECTOR2I& aEnd,
                                                        PNS::MEANDER_SIDE aSide, int64_t aNeed, int64_t aEnough,
                                                        const MATCH& aMatch, const std::vector<MEANDER>& aPlanned,
                                                        const std::function<bool( PNS::NODE* )>& aAccept )
{
    // On the same track, and out to the same side
    auto isHarmful =
            [&]( PNS::MEANDER_SIDE aTo )
            {
                return std::ranges::any_of( m_harmful,
                                            [&]( const MEANDER& aOther )
                                            {
                                                return aOther.net == aBase->Net() && aOther.layer == aBase->Layer()
                                                       && aOther.settings.m_initialSide == aTo
                                                       && aBase->Seg().Distance( aOther.start ) <= 5
                                                       && aBase->Seg().Distance( aOther.end ) <= 5;
                                            } );
            };

    if( isHarmful( aSide ) )
        return std::nullopt;

    struct CLEANUP
    {
        ~CLEANUP() { world->KillChildren(); }
        PNS::NODE* world;
    };

    PNS::NODE*    world = m_router->GetWorld();
    const CLEANUP cleanup{ world };
    MEANDER       result;

    m_net = static_cast<NETINFO_ITEM*>( aBase->Net() );

    result.net = m_net;
    result.start = aStart;
    result.end = aEnd;
    result.layer = aBase->Layer();
    result.width = aBase->Width();
    result.need = aNeed;

    BOARD_ITEM*         source = aBase->GetSourceItem();
    PNS::MEANDER_PLACER placer( m_router.get() );

    if( !source || !placer.Start( aStart, aBase ) )
        return std::nullopt;

    const long long before = placer.TuningLengthResult();

    result.settings = aMatch.settings;
    result.settings.m_initialSide = aSide;
    result.settings.m_keepEndpoints = true;     // to tell the pattern's tracks from the rest
    result.settings.m_isTimeDomain = false;
    result.settings.m_overrideCustomRules = true;
    result.settings.m_netClass = static_cast<const BOARD_CONNECTED_ITEM*>( source )->GetEffectiveNetClass();
    result.settings.SetTargetLength( before + aNeed - NOTHING );    // not above it, or this were the longest
    placer.UpdateSettings( result.settings );

    if( !placer.Move( aEnd, nullptr ) || !placer.HasMeanders() )
        return std::nullopt;

    result.settings = placer.MeanderSettings();
    result.pathLength = placer.TuningLengthResult();
    result.gain = result.pathLength - before;

    // The placer takes the other side if there is no room on this one
    if( result.gain < aEnough || result.gain > aNeed || isHarmful( result.settings.m_initialSide ) )
        return std::nullopt;

    PNS::LINE               line( *static_cast<PNS::LINE*>( placer.Traces()[0] ) );
    const SHAPE_LINE_CHAIN& chain = line.CLine();
    int                     from = chain.Find( aStart, 5 );
    int                     to = chain.Find( aEnd, 5 );

    if( from < 0 || to < 0 || from == to )
        return std::nullopt;

    if( from > to )
        std::swap( from, to );

    result.chain = chain.Slice( from, to );

    // The placer looks at other nets only.  A leg that comes close to the net's own copper would shorten the way.
    const NET_COPPER own( world, m_net );
    const SEG&       base = aBase->Seg();

    for( int i = 0; i < result.chain.SegmentCount(); ++i )
    {
        const SEG leg = result.chain.CSegment( i );

        if( base.LineDistance( leg.A ) < 5 && base.LineDistance( leg.B ) < 5 )
            continue;

        for( int k = 0; k < own.Size(); ++k )
        {
            const PNS::ITEM* item = own.Item( k );

            if( item != aBase && item->Layers().Overlaps( result.layer )
                && item->Shape( result.layer )->Collide( leg, result.width * 3 / 2 ) )
            {
                return std::nullopt;
            }
        }

        for( const MEANDER& other : aPlanned )
        {
            if( other.net == m_net && other.layer == result.layer && other.chain.Collide( leg, result.width * 2 ) )
                return std::nullopt;
        }
    }

    PNS::NODE* node = placer.CurrentNode();
    node->Add( line );

    // The router makes them without, but the board's tracks are made like it
    for( PNS::LINKED_ITEM* link : line.Links() )
    {
        if( !link->GetSourceItem() )
            link->SetSourceItem( source );
    }

    const CHANGES changes = changesOf( node );

    if( !changes.collisions.empty() || !changes.parted.empty() || !changes.violation.IsEmpty() || changes.offLimits )
        return std::nullopt;

    if( aAccept )
    {
        if( !aAccept( node ) )
            return std::nullopt;

        m_router->CommitRouting( node );
    }

    return result;
}


std::optional<API_ROUTER::MEANDER> API_ROUTER::bestMeander( PNS::SEGMENT* aBase, int64_t aNeed,
                                                            std::optional<int64_t> aSlack, const MATCH& aMatch,
                                                            const std::vector<MEANDER>& aPlanned )
{
    const PNS::MEANDER_SETTINGS& settings = aMatch.settings;

    // The base in the direction of the line it is part of
    const SHAPE_LINE_CHAIN line = m_router->GetWorld()->AssembleLine( aBase ).CLine();
    const NET_COPPER       own( m_router->GetWorld(), static_cast<NETINFO_ITEM*>( aBase->Net() ) );
    SEG                    base = aBase->Seg();

    if( line.Find( base.A ) > line.Find( base.B ) )
        base = SEG( base.B, base.A );

    // Less what is close to the pads, vias and tracks at its ends: meander() would turn that down
    auto marginAt =
            [&]( const VECTOR2I& aFrom, const VECTOR2I& aTo )
            {
                auto isClose =
                        [&]( const VECTOR2I& aPos )
                        {
                            for( int k = 0; k < own.Size(); ++k )
                            {
                                const PNS::ITEM* item = own.Item( k );

                                if( item != aBase && item->Layers().Overlaps( aBase->Layer() )
                                    && item->Shape( aBase->Layer() )->Collide( aPos, 2 * aBase->Width() ) )
                                {
                                    return true;
                                }
                            }

                            return false;
                        };

                int margin = settings.m_spacing / 2;

                while( margin < base.Length() && isClose( aFrom + ( aTo - aFrom ).Resize( margin ) ) )
                    margin += aBase->Width() / 2 + 1;

                return margin;
            };

    const int margin = marginAt( base.A, base.B );
    const int length = base.Length() - margin - marginAt( base.B, base.A );

    auto placeAt = [&]( int aAlong ) { return base.A + ( base.B - base.A ).Resize( margin + aAlong ); };

    const int shortest = 2 * settings.m_spacing;

    if( length < shortest )
        return std::nullopt;

    const int64_t enough = aSlack ? aNeed - *aSlack : 1;

    // The best of this size
    auto bestOf =
            [&]( int aSize )
            {
                const int places = aSize == length ? 1 : std::min( 8, 2 * ( length - aSize ) / aSize + 2 );

                std::optional<MEANDER> best;

                for( int i = 0; i < places; ++i )
                {
                    const int at = places > 1 ? KiROUND( double( length - aSize ) * i / ( places - 1 ) ) : 0;

                    for( PNS::MEANDER_SIDE side : { PNS::MEANDER_SIDE_LEFT, PNS::MEANDER_SIDE_RIGHT } )
                    {
                        if( isLate() || ( best && best->gain >= aNeed - 2 * NOTHING ) )
                            return best;

                        std::optional<MEANDER> found = meander( aBase, placeAt( at ), placeAt( at + aSize ), side, aNeed,
                                                                enough, aMatch, aPlanned, nullptr );

                        if( found && ( !best || found->gain > best->gain ) )
                            best = std::move( found );
                    }
                }

                return best;
            };

    // No part gains what the whole does not, unless the whole does harm: then take what a part gains
    std::optional<MEANDER> whole = bestOf( length );

    if( aSlack && whole )
    {
        for( int size = 2 * shortest; size < length; size *= 2 )
        {
            // Two legs per spacing at most
            if( 2.0 * settings.m_maxAmplitude * size / settings.m_spacing < aNeed )
                continue;

            if( std::optional<MEANDER> part = bestOf( size ) )
                return part;
        }
    }
    else if( !aSlack )
    {
        for( int size = length / 2; !whole && size >= shortest; size /= 2 )
            whole = bestOf( size );
    }

    return whole;
}


std::vector<API_ROUTER::MEANDER> API_ROUTER::planMeanders( const std::vector<NETINFO_ITEM*>& aNets, int64_t aNeed,
                                                           int64_t aSlack, const MATCH& aMatch, bool& aOffLimits )
{
    std::vector<PNS::SEGMENT*> bases;
    std::vector<MEANDER>       plan;

    for( NETINFO_ITEM* net : aNets )
        std::ranges::copy( meanderBases( net, aMatch, aOffLimits ), std::back_inserter( bases ) );

    // In one piece, the smallest that will do
    for( PNS::SEGMENT* base : bases )
    {
        if( std::optional<MEANDER> all = bestMeander( base, aNeed, aSlack, aMatch, {} ) )
            return { *all };
    }

    for( PNS::SEGMENT* base : bases )
    {
        if( std::optional<MEANDER> some = bestMeander( base, aNeed, std::nullopt, aMatch, plan ) )
        {
            plan.push_back( *some );
            aNeed -= some->gain;
        }

        if( aNeed <= aSlack )
            break;
    }

    return plan;
}


std::vector<API_ROUTER::MATCHED> API_ROUTER::matchInOrder( const MATCH& aMatch, const std::vector<int>& aOrder,
                                                           bool aCareful, int64_t& aTarget,
                                                           std::vector<MEANDER>& aMeanders )
{
    std::vector<MATCHED> paths( aMatch.paths.size() );

    auto measure =
            [&]( int aPath )
            {
                std::vector<LENGTH> lengths;

                for( NETINFO_ITEM* net : aMatch.paths[aPath] )
                    lengths.push_back( lengthOf( net ) );

                return lengths;
            };

    auto totalOf =
            []( const std::vector<LENGTH>& aLengths )
            {
                int64_t total = 0;

                for( const LENGTH& length : aLengths )
                    total += length.Total();

                return total;
            };

    int64_t longest = 0;
    int64_t allowed = std::numeric_limits<int64_t>::max();

    for( size_t i = 0; i < paths.size(); ++i )
    {
        const std::vector<LENGTH> lengths = measure( i );

        paths[i].before = paths[i].after = totalOf( lengths );

        if( !std::ranges::all_of( lengths, &LENGTH::isWhole ) || std::ranges::any_of( lengths, []( const LENGTH& aLength )
                                                                                      { return !aLength.tracks; } ) )
        {
            paths[i].status = LMS_NOT_CONNECTED;
            continue;
        }

        longest = std::max( longest, paths[i].before );

        // A rule about a net says nothing about several in a row
        if( lengths.size() == 1 && lengths[0].allowed.HasMin() )
            longest = std::max<int64_t>( longest, lengths[0].allowed.Min() );

        if( lengths.size() == 1 && lengths[0].allowed.HasMax() )
            allowed = std::min<int64_t>( allowed, lengths[0].allowed.Max() );
    }

    aTarget = aMatch.target.value_or( std::min( longest, allowed ) );

    // What a path may be; the tolerance doesn't soften the rules
    auto rangeOf =
            [&]( int aPath, int64_t aTolerance ) -> std::pair<int64_t, int64_t>
            {
                int64_t from = aTarget - aTolerance;
                int64_t to = aTarget + aTolerance;

                if( aMatch.paths[aPath].size() == 1 )
                {
                    const MINOPTMAX<int> rule = lengthOf( aMatch.paths[aPath].front() ).allowed;

                    if( rule.HasMin() )
                        from = std::max<int64_t>( from, rule.Min() );

                    if( rule.HasMax() )
                        to = std::min<int64_t>( to, rule.Max() );
                }

                return { from, to };
            };

    for( int i : aOrder )
    {
        MATCHED& path = paths[i];

        if( path.status == LMS_NOT_CONNECTED )
            continue;

        if( const auto [from, to] = rangeOf( i, aMatch.tolerance ); path.before >= from && path.before <= to )
        {
            path.status = LMS_WITHIN;
            continue;
        }

        const auto [from, to] = rangeOf( i, std::max( aMatch.tolerance, 2 * NOTHING ) );

        if( from > to )
        {
            path.status = LMS_OFF_LIMITS;
            path.message = wxString::Format( _( "The design rules don't allow it a length of %s." ), inMm( aTarget ) );
            continue;
        }

        if( path.before > std::max( from, aTarget ) )
        {
            path.status = LMS_TOO_LONG;
            continue;
        }

        const int64_t need = std::max( aTarget, from ) - path.before;

        if( std::ranges::any_of( aMatch.paths[i], [&]( NETINFO_ITEM* aNet )
                                 { return m_iface->GetRuleResolver()->DpCoupledNet( aNet ) != nullptr; } ) )
        {
            path.status = LMS_OFF_LIMITS;
            path.message = _( "It is of a differential pair, whose tracks can only be drawn out together." );
            continue;
        }

        if( isLate() )
        {
            path.status = LMS_NO_TIME;
            continue;
        }

        bool                 offLimits = false;
        PLANE_CHECK::HARM    harm;
        std::vector<MEANDER> plan;
        int64_t              done = path.before;
        int64_t              gain = 0;

        // Meanders never add more than is asked for, and mostly just that, else a little less.  So where the target is the
        // least that is allowed, more is asked for: just enough first.
        auto planRest =
                [&]()
                {
                    const int64_t most = std::clamp<int64_t>( aMatch.tolerance, 2 * NOTHING,
                                                              PNS::MEANDER_SETTINGS::DEFAULT_LENGTH_TOLERANCE );
                    int64_t       aimBefore = 0;

                    for( const int64_t slack : { (int64_t) 2 * NOTHING, most } )
                    {
                        const int64_t aim = std::min( std::max( aTarget, from + slack ), to );

                        if( aim == aimBefore )
                            break;

                        aimBefore = aim;
                        plan = planMeanders( aMatch.paths[i], aim - done, std::min( most, aim - from ), aMatch, offLimits );
                        gain = 0;

                        for( const MEANDER& piece : plan )
                            gain += piece.gain;

                        if( done + gain >= from )
                            return true;
                    }

                    return false;
                };

        const std::function<bool( PNS::NODE* )> isHarmless =
                [&]( PNS::NODE* aNode )
                {
                    harm = aCareful ? harmDone( aNode ) : PLANE_CHECK::HARM();
                    return harm.IsNone();
                };

        bool fits = planRest();

        // What turns out to do harm is left out, and the rest planned again
        for( size_t next = 0; fits && next < plan.size(); )
        {
            const MEANDER    piece = plan[next++];
            const NET_COPPER copper( m_router->GetWorld(), piece.net );

            // Its track may have been replaced by one like it, by the piece before
            for( int k = 0; k < copper.Size(); ++k )
            {
                PNS::SEGMENT* base = dyn_cast<PNS::SEGMENT*>( copper.Item( k ) );

                if( !base || base->Layer() != piece.layer || base->Seg().Distance( piece.start ) > 5
                    || base->Seg().Distance( piece.end ) > 5 )
                {
                    continue;
                }

                if( std::optional<MEANDER> laid = meander( base, piece.start, piece.end, piece.settings.m_initialSide,
                                                           piece.need, 1, aMatch, {}, isHarmless ) )
                {
                    done += laid->gain;
                    aMeanders.push_back( std::move( *laid ) );
                }

                break;
            }

            if( harm.unknown )
            {
                m_wasLate = true;
                break;
            }

            if( !harm.IsNone() )
            {
                m_harmful.push_back( piece );
                path.message = harmMessage( harm );
                harm = {};
                fits = planRest();
                next = 0;
            }
        }

        path.after = totalOf( measure( i ) );

        if( harm.unknown )
        {
            path.status = LMS_NO_TIME;
            path.message = _( "There was no time left to judge what its meanders do to the filled zones." );
            continue;
        }

        if( !fits )
        {
            path.status = m_wasLate ? LMS_NO_TIME : LMS_NO_ROOM;

            if( !path.message.IsEmpty() && !m_wasLate )
            {
                path.message = _( "There is no room for its meanders where they do no harm." ) + wxS( "  " ) + path.message;
            }
            else if( need < 2 * aMatch.settings.m_minAmplitude )
            {
                path.message = wxString::Format( _( "The %s that it lacks is less than the smallest meander adds." ),
                                                 inMm( need ) );
            }
            else
            {
                path.message = wxString::Format( _( "It lacks %s, and there is room for %s." ), inMm( need ), inMm( gain ) );
            }

            if( offLimits )
                path.message += _( "  Tracks of it that are locked, grouped or held by another client were left out." );

            // Beside its longest track
            bool                             ignored = false;
            const std::vector<PNS::SEGMENT*> bases = meanderBases( aMatch.paths[i].front(), aMatch, ignored );

            if( !bases.empty() )
            {
                PNS::SEGMENT         probe( *bases.front() );
                PNS::NODE::OBSTACLES obstacles;
                RESULT               found;

                probe.SetWidth( probe.Width() + 2 * aMatch.settings.m_maxAmplitude );
                m_router->GetWorld()->QueryColliding( &probe, obstacles );

                for( const PNS::OBSTACLE& obstacle : obstacles )
                    addObstacle( obstacle.m_item, found );

                path.obstacles = std::move( found.obstacles );
            }

            continue;
        }

        path.message.clear();
        path.status = path.after >= from && path.after <= to ? LMS_TUNED : LMS_NO_ROOM;

        if( path.status == LMS_NO_ROOM )
            path.message = _( "The meanders came out shorter than planned." );
    }

    for( size_t i = 0; i < paths.size(); ++i )
    {
        for( NETINFO_ITEM* net : aMatch.paths[i] )
        {
            const LENGTH length = lengthOf( net );

            if( paths[i].status == LMS_NOT_CONNECTED
                || ( ( !length.allowed.HasMin() || length.Total() >= length.allowed.Min() )
                     && ( !length.allowed.HasMax() || length.Total() <= length.allowed.Max() ) ) )
            {
                continue;
            }

            paths[i].message += ( paths[i].message.IsEmpty() ? wxS( "" ) : wxS( "  " ) )
                                + wxString::Format( _( "%s is out of the range that the design rules ask for." ),
                                                    net->GetNetname() );

            // One of several in a row
            if( paths[i].status == LMS_WITHIN || paths[i].status == LMS_TUNED )
                paths[i].status = LMS_OFF_LIMITS;
        }
    }

    return paths;
}


tl::expected<API_ROUTER::MATCH_RESULT, wxString> API_ROUTER::Match( MATCH aMatch )
{
    typedef std::chrono::steady_clock CLOCK;

    std::vector<int>     order( aMatch.paths.size() );
    std::vector<int>     best;
    std::vector<MEANDER> meanders;
    MATCH_RESULT         result;
    size_t               fewest = std::numeric_limits<size_t>::max();
    double               bestTook = 0;

    auto secondsTo =
            []( CLOCK::time_point aThen ) { return std::chrono::duration<double>( aThen - CLOCK::now() ).count(); };

    auto before =
            []( CLOCK::time_point aThen, double aSeconds )
            { return aThen - std::chrono::milliseconds( KiROUND( 1000 * aSeconds ) ); };

    std::iota( order.begin(), order.end(), 0 );
    startClock( aMatch.maxSeconds );

    // All meanders are judged at once, and only if they do harm one by one
    m_mostFills = 3 + aMatch.paths.size();

    // Time for judging them as laid, and as it was before if there is as much: how long that takes is a cautious guess
    const std::optional<wxString> tooSlow = tooSlowToJudge();
    const double                  perFill = m_planes->SecondsPerFill();
    const CLOCK::time_point       searchEnd = before( m_end, std::max( perFill, std::min( 2 * perFill, secondsLeft() / 2 ) ) );

    auto startOver =
            [&]( CLOCK::time_point aEnd ) -> std::optional<wxString>
            {
                m_iface->Forget();
                meanders.clear();
                m_start.reset();        // it needs the world's rules, which go with it
                m_wasLate = false;
                m_router->SetDeadline( aEnd );

                std::optional<wxString> error = syncWorld();

                if( !error )
                    rememberStart();

                return error;
            };

    // Tracks side by side take each other's room: who found none goes first in the next round
    for( int round = 0; ; ++round )
    {
        const CLOCK::time_point roundStart = CLOCK::now();

        // Whatever comes of another round, there has to be time left to repeat the best one
        if( std::optional<wxString> error = startOver( best.empty() || best == order ? searchEnd
                                                                                     : before( searchEnd, 1.5 * bestTook ) ) )
        {
            return tl::unexpected( *error );
        }

        if( round == 0 )
        {
            std::map<int, int64_t> lengths;
            std::optional<int>     tolerance;

            for( int i : order )
            {
                for( NETINFO_ITEM* net : aMatch.paths[i] )
                {
                    const LENGTH length = lengthOf( net );

                    lengths[i] += length.Total();
                    result.isTimed |= length.isTimed;

                    if( length.maxSkew && aMatch.paths[i].size() == 1 )
                        tolerance = std::min( *length.maxSkew, tolerance.value_or( *length.maxSkew ) );
                }
            }

            std::ranges::stable_sort( order, {}, [&]( int aPath ) { return lengths[aPath]; } );

            if( !aMatch.hasTolerance )
                aMatch.tolerance = tolerance.value_or( PNS::MEANDER_SETTINGS::DEFAULT_LENGTH_TOLERANCE );
        }

        result.paths = matchInOrder( aMatch, order, false, result.target, meanders );

        std::vector<int> failed;
        std::vector<int> others;

        for( int i : order )
            ( result.paths[i].status == LMS_NO_ROOM ? failed : others ).push_back( i );

        if( best == order )
            break;

        const double took = -secondsTo( roundStart );

        // A round that was cut short has not failed where it didn't get to
        if( best.empty() || ( !m_wasLate && failed.size() < fewest ) )
        {
            fewest = failed.size();
            best = order;
            bestTook = took;
        }

        std::vector<int> next = failed;
        next.insert( next.end(), others.begin(), others.end() );

        // Time for another round, and for repeating the best one
        if( failed.empty() || meanders.empty() || m_wasLate || next == order || round == 2
            || secondsTo( searchEnd ) < 3 * took )
        {
            if( best == order )
                break;

            next = best;
        }

        order = std::move( next );
    }

    if( tooSlow && std::ranges::any_of( result.paths, []( const MATCHED& aPath ) { return aPath.status == LMS_NO_TIME; } ) )
        return tl::unexpected( *tooSlow );

    if( !meanders.empty() )
    {
        const PLANE_CHECK::HARM harm = harmDone( m_router->GetWorld() );

        if( harm.unknown )
        {
            m_iface->Forget();
            meanders.clear();
            result.message = harmMessage( harm );

            for( MATCHED& path : result.paths )
            {
                if( path.after == path.before )
                    continue;

                path.after = path.before;
                path.status = LMS_NO_TIME;
                path.message.clear();
            }
        }
        else if( !harm.IsNone() )
        {
            if( std::optional<wxString> error = startOver( before( m_end, perFill ) ) )
                return tl::unexpected( *error );

            result.paths = matchInOrder( aMatch, order, true, result.target, meanders );
        }
    }

    result.tolerance = aMatch.tolerance;
    result.status = RTS_OK;
    m_iface->Stage( *m_commit, result );

    // What the net is to be with all of its pieces: then each can be edited without the others
    std::map<NETINFO_ITEM*, long long> pathLengths;

    for( const MEANDER& meander : meanders )
        pathLengths[meander.net] = std::max( pathLengths[meander.net], meander.pathLength );

    const std::vector<BOARD_ITEM*> tracks = result.created;

    for( MEANDER& meander : meanders )
    {
        const long long length = pathLengths.at( meander.net );
        auto            pattern = std::make_unique<PCB_TUNING_PATTERN>( m_board, boardLayer( meander.layer ), SINGLE );

        meander.settings.SetTargetLength( length );
        pattern->SetPosition( meander.start );
        pattern->SetEnd( meander.end );
        pattern->SetWidth( meander.width );
        pattern->SetLastNetName( meander.net->GetNetname() );
        pattern->SetBaseLine( SHAPE_LINE_CHAIN( std::vector<VECTOR2I>{ meander.start, meander.end } ) );
        pattern->GetSettings() = meander.settings;

        // The result can only be set this way
        google::protobuf::Any              packed;
        kiapi::board::types::TuningPattern proto;
        pattern->Serialize( packed );
        packed.UnpackTo( &proto );
        proto.mutable_state()->set_status( kiapi::board::types::TPS_TUNED );
        proto.mutable_state()->set_tuning_value( length );
        packed.PackFrom( proto );
        pattern->Deserialize( packed );

        PCB_TUNING_PATTERN* added = pattern.release();
        m_commit->Add( added );

        for( BOARD_ITEM* item : tracks )
        {
            const PCB_TRACK* track = static_cast<PCB_TRACK*>( item );

            if( track->GetNet() == meander.net && track->Type() != PCB_VIA_T
                && track->GetLayer() == boardLayer( meander.layer ) && meander.chain.Find( track->GetStart(), 5 ) >= 0
                && meander.chain.Find( track->GetEnd(), 5 ) >= 0 )
            {
                added->AddItem( item );
            }
        }

        result.created.push_back( added );
    }

    // Unless there was no time to judge it, which the message tells already
    if( m_wasLate && result.message.IsEmpty() )
    {
        result.message = wxString::Format( _( "The time was up; what was matched by then is kept.  Allow max_seconds of "
                                              "%d or more." ),
                                           secondsNeeded() );
    }

    if( result.isTimed )
        addRemark( _( "A design rule here is about the delay; lengths were matched, not delays." ), result );

    return result;
}
