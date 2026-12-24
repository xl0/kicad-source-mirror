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
                                                        bool aCommit )
{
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

    if( result.gain < aEnough || result.gain > aNeed )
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

    if( !changes.collisions.empty() || !changes.parted.empty() || !changes.violation.IsEmpty() || changes.offLimits
        || !suspects( node ).IsNone() )
    {
        return std::nullopt;
    }

    if( aCommit )
        m_router->CommitRouting( node );

    return result;
}


std::optional<API_ROUTER::MEANDER> API_ROUTER::bestMeander( PNS::SEGMENT* aBase, int64_t aNeed, bool aAll,
                                                            const MATCH& aMatch, const std::vector<MEANDER>& aPlanned )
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

    const int64_t enough = aAll ? aNeed - std::clamp<int64_t>( aMatch.tolerance, 2 * NOTHING,
                                                               PNS::MEANDER_SETTINGS::DEFAULT_LENGTH_TOLERANCE )
                                : 1;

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
                                                                enough, aMatch, aPlanned, false );

                        if( found && ( !best || found->gain > best->gain ) )
                            best = std::move( found );
                    }
                }

                return best;
            };

    // No part gains what the whole does not, unless the whole does harm: then take what a part gains
    std::optional<MEANDER> whole = bestOf( length );

    if( aAll && whole )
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
    else if( !aAll )
    {
        for( int size = length / 2; !whole && size >= shortest; size /= 2 )
            whole = bestOf( size );
    }

    return whole;
}


std::vector<API_ROUTER::MEANDER> API_ROUTER::planMeanders( const std::vector<NETINFO_ITEM*>& aNets, int64_t aNeed,
                                                           const MATCH& aMatch, bool& aOffLimits )
{
    std::vector<PNS::SEGMENT*> bases;
    std::vector<MEANDER>       plan;

    for( NETINFO_ITEM* net : aNets )
        std::ranges::copy( meanderBases( net, aMatch, aOffLimits ), std::back_inserter( bases ) );

    // In one piece, the smallest that will do
    for( PNS::SEGMENT* base : bases )
    {
        if( std::optional<MEANDER> all = bestMeander( base, aNeed, true, aMatch, {} ) )
            return { *all };
    }

    for( PNS::SEGMENT* base : bases )
    {
        if( std::optional<MEANDER> some = bestMeander( base, aNeed, false, aMatch, plan ) )
        {
            plan.push_back( *some );
            aNeed -= some->gain;
        }

        if( aNeed <= std::min<int64_t>( aMatch.tolerance, PNS::MEANDER_SETTINGS::DEFAULT_LENGTH_TOLERANCE ) )
            break;
    }

    return plan;
}


std::vector<API_ROUTER::MATCHED> API_ROUTER::matchInOrder( const MATCH& aMatch, const std::vector<int>& aOrder,
                                                           int64_t& aTarget, std::vector<MEANDER>& aMeanders )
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
    }

    aTarget = aMatch.target.value_or( longest );

    for( int i : aOrder )
    {
        MATCHED&      path = paths[i];
        const int64_t need = aTarget - path.before;

        if( path.status == LMS_NOT_CONNECTED )
            continue;

        if( std::abs( need ) <= aMatch.tolerance )
        {
            path.status = LMS_WITHIN;
            continue;
        }

        if( need < 0 )
        {
            path.status = LMS_TOO_LONG;
            continue;
        }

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

        bool                       offLimits = false;
        const std::vector<MEANDER> plan = planMeanders( aMatch.paths[i], need, aMatch, offLimits );
        int64_t                    gain = 0;

        for( const MEANDER& piece : plan )
            gain += piece.gain;

        if( need - gain > aMatch.tolerance )
        {
            path.status = m_wasLate ? LMS_NO_TIME : LMS_NO_ROOM;

            if( need < 2 * aMatch.settings.m_minAmplitude )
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

        for( const MEANDER& piece : plan )
        {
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
                                                           piece.need, 1, aMatch, {}, true ) )
                {
                    aMeanders.push_back( *laid );
                }

                break;
            }
        }

        const std::vector<LENGTH> lengths = measure( i );

        path.after = totalOf( lengths );
        path.status = std::abs( aTarget - path.after ) <= std::max( aMatch.tolerance, 2 * NOTHING ) ? LMS_TUNED : LMS_NO_ROOM;

        if( path.status == LMS_NO_ROOM )
            path.message = _( "The meanders came out shorter than planned." );
    }

    for( size_t i = 0; i < paths.size(); ++i )
    {
        if( aMatch.paths[i].size() != 1 || paths[i].status == LMS_NOT_CONNECTED )
            continue;

        const LENGTH length = lengthOf( aMatch.paths[i].front() );

        if( ( length.allowed.HasMin() && length.Total() < length.allowed.Min() )
            || ( length.allowed.HasMax() && length.Total() > length.allowed.Max() ) )
        {
            paths[i].message += ( paths[i].message.IsEmpty() ? wxS( "" ) : wxS( "  " ) )
                                + _( "It is out of the range that the design rules ask for." );
        }
    }

    return paths;
}


tl::expected<API_ROUTER::MATCH_RESULT, wxString> API_ROUTER::Match( MATCH aMatch )
{
    typedef std::chrono::steady_clock CLOCK;

    const CLOCK::time_point start = CLOCK::now();
    std::vector<int>        order( aMatch.paths.size() );
    std::vector<int>        best;
    std::vector<MEANDER>    meanders;
    MATCH_RESULT            result;
    size_t                  fewest = std::numeric_limits<size_t>::max();

    std::iota( order.begin(), order.end(), 0 );
    startClock( aMatch.maxSeconds );

    // Tracks side by side take each other's room: who found none goes first in the next round
    for( int round = 0; ; ++round )
    {
        const CLOCK::time_point roundStart = CLOCK::now();

        m_iface->Forget();
        meanders.clear();

        if( std::optional<wxString> error = syncWorld() )
            return tl::unexpected( *error );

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

        result.paths = matchInOrder( aMatch, order, result.target, meanders );

        std::vector<int> failed;
        std::vector<int> others;

        for( int i : order )
            ( result.paths[i].status == LMS_NO_ROOM ? failed : others ).push_back( i );

        if( best == order )
            break;

        if( failed.size() < fewest )
        {
            fewest = failed.size();
            best = order;
        }

        const double took = std::chrono::duration<double>( CLOCK::now() - roundStart ).count();
        const double left = aMatch.maxSeconds - std::chrono::duration<double>( CLOCK::now() - start ).count();

        std::vector<int> next = failed;
        next.insert( next.end(), others.begin(), others.end() );

        // Time for another round, and for repeating the best one
        if( failed.empty() || meanders.empty() || m_wasLate || next == order || round == 2 || left < 3 * took )
        {
            if( best == order )
                break;

            m_wasLate = false;
            startClock( aMatch.maxSeconds );
            next = best;
        }

        order = std::move( next );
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

    if( result.isTimed )
        result.message = _( "A design rule here is about the delay; lengths were matched, not delays." );

    if( m_wasLate )
        addRemark( _( "The time was up; what was matched by then is kept." ), result );

    addRemark( fillsRemark(), result );
    return result;
}
