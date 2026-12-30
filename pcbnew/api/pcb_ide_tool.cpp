/*
 * This program source code file is part of KiCad, a free EDA CAD application.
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

#include <api/pcb_ide_tool.h>

#include <algorithm>
#include <map>
#include <set>

#include <wx/filename.h>

#include <api/common/types/base_types.pb.h>
#include <api/ide_text.h>
#include <board.h>
#include <connectivity/connectivity_data.h>
#include <drc/drc_item.h>
#include <footprint.h>
#include <gal/graphics_abstraction_layer.h>
#include <hash.h>
#include <lset.h>
#include <netclass.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_draw_panel_gal.h>
#include <pcb_edit_frame.h>
#include <pcb_group.h>
#include <pcb_marker.h>
#include <pcb_painter.h>
#include <pcb_track.h>
#include <pcb_view.h>
#include <ratsnest/ratsnest_data.h>
#include <string_utils.h>
#include <tool/conditional_menu.h>
#include <tool/tool_manager.h>
#include <tools/pcb_selection_tool.h>
#include <zone.h>

using namespace IDE_TEXT;


namespace
{

/// What there is to say about a net
struct NET_FACTS
{
    std::vector<const PAD*>  pads;
    std::vector<const ZONE*> zones; ///< Without teardrops, which belong to the tracks
    size_t                   tracks = 0;
    size_t                   vias = 0;
    double                   length = 0.0; ///< Of the tracks, in IU
    std::set<int>            widths;
    LSET                     layers; ///< With tracks
    std::vector<wxString>    missing; ///< Ratsnest lines

    size_t selectedTracks = 0;
    size_t selectedVias = 0;
    bool   highlighted = false;
};


wxString mm( double aIU )
{
    return Mm( pcbIUScale.IUTomm( aIU ) );
}


wxString position( const VECTOR2I& aPos )
{
    return Position( pcbIUScale.IUTomm( aPos.x ), pcbIUScale.IUTomm( aPos.y ) );
}


/// Describes one state of the board editor, then is thrown away
class DESCRIBER
{
public:
    DESCRIBER( BOARD* aBoard, UNITS_PROVIDER* aUnits, IDE_DETAIL aDetail ) :
            m_board( aBoard ),
            m_variant( aBoard->GetCurrentVariant() ),
            m_units( aUnits ),
            m_detail( aDetail ),
            m_full( aDetail == IDE_DETAIL::FULL )
    {
    }

    IDE_DESCRIPTION Describe( const PCB_SELECTION& aSelection, const std::set<int>& aHighlighted,
                              const wxString& aChain, const std::optional<BOX2I>& aArea )
    {
        for( int net : aHighlighted )
            m_nets[net].highlighted = true;

        sortSelection( aSelection );
        collectNets();

        IDE_DESCRIPTION result;

        if( aSelection.Empty() && aHighlighted.empty() )
            return result;

        result.itemCount = aSelection.Empty() ? aHighlighted.size() : aSelection.Size();

        wxString& text = result.text;

        text << wxS( "KiCad board editor, " ) << Data( wxFileName( m_board->GetFileName() ).GetFullName() );

        if( !m_variant.IsEmpty() )
            text << wxS( ", variant " ) << Data( m_variant );

        text << wxS( ". " );

        if( !aHighlighted.empty() )
        {
            std::vector<wxString> names;

            for( int net : aHighlighted )
                names.push_back( netName( net ) );

            SortNatural( names );
            text << wxS( "Highlighted: " );

            if( !aChain.IsEmpty() )
                text << wxS( "net chain " ) << Data( UnescapeString( aChain ) ) << wxS( " with " );

            text << ( names.size() == 1 ? wxS( "net " ) : wxS( "nets " ) ) << Join( names, m_full ? 200 : 8 )
                 << wxS( ". " );
        }

        text << wxS( "Selected: " ) << ( aSelection.Empty() ? wxString( wxS( "nothing" ) ) : summary() )
             << wxS( "." );

        if( m_detail == IDE_DETAIL::BRIEF )
            return result;

        if( aArea )
        {
            text << wxS( " Area: " ) << position( aArea->GetOrigin() ) << wxS( " to " ) << position( aArea->GetEnd() )
                 << ( m_full ? wxS( " mm." ) : wxS( " mm, y points down." ) );
        }

        text << wxS( "\n" ) << DATA_NOTE;

        if( m_full )
            text << wxS( " Positions and sizes are in mm, y points down." );

        describeParts( text );
        describeLines( text, m_pads, m_full ? 200 : 8,
                       [&]( const PAD* aPad )
                       {
                           return describePad( aPad );
                       } );
        describeLines( text, m_tracks, m_full ? 200 : 3,
                       [&]( const PCB_TRACK* aTrack )
                       {
                           return describeTrack( aTrack );
                       } );

        // Too many for a line each
        if( !m_full && m_tracks.size() > 3 && m_tracks.size() <= MAX_PLACES )
            describePlaces( text );

        describeLines( text, m_zones, m_full ? 200 : 8,
                       [&]( const ZONE* aZone )
                       {
                           return describeZone( aZone );
                       } );
        describeLines( text, m_others, m_full ? 200 : 8,
                       [&]( const BOARD_ITEM* aItem )
                       {
                           return describeOther( aItem );
                       } );
        describeNets( text );

        return result;
    }

private:
    void sortSelection( const PCB_SELECTION& aSelection )
    {
        for( EDA_ITEM* edaItem : aSelection )
        {
            if( !edaItem->IsBOARD_ITEM() )
                continue;

            const BOARD_ITEM* item = static_cast<const BOARD_ITEM*>( edaItem );

            switch( item->Type() )
            {
            case PCB_FOOTPRINT_T:
                m_parts.push_back( static_cast<const FOOTPRINT*>( item ) );
                continue; // Its pins tell its nets

            case PCB_PAD_T: m_pads.push_back( static_cast<const PAD*>( item ) ); break;

            case PCB_TRACE_T:
            case PCB_ARC_T:
            case PCB_VIA_T: m_tracks.push_back( static_cast<const PCB_TRACK*>( item ) ); break;

            case PCB_ZONE_T: m_zones.push_back( static_cast<const ZONE*>( item ) ); break;

            default: m_others.push_back( item ); break;
            }

            if( !item->IsConnected() )
                continue;

            const int net = static_cast<const BOARD_CONNECTED_ITEM*>( item )->GetNetCode();

            if( net <= 0 )
                continue;

            NET_FACTS& facts = m_nets[net];

            if( item->Type() == PCB_VIA_T )
                facts.selectedVias++;
            else if( item->Type() == PCB_TRACE_T || item->Type() == PCB_ARC_T )
                facts.selectedTracks++;
        }

        std::sort( m_parts.begin(), m_parts.end(),
                   []( const FOOTPRINT* a, const FOOTPRINT* b )
                   {
                       return StrNumCmp( a->GetReference(), b->GetReference() ) < 0;
                   } );
    }

    /// One pass over the board, whatever the number of nets
    void collectNets()
    {
        if( m_nets.empty() || ( m_detail == IDE_DETAIL::BRIEF && m_tracks.empty() ) )
            return;

        auto find = [&]( const BOARD_CONNECTED_ITEM* aItem ) -> NET_FACTS*
        {
            auto it = m_nets.find( aItem->GetNetCode() );
            return it == m_nets.end() ? nullptr : &it->second;
        };

        for( const PCB_TRACK* track : m_board->Tracks() )
        {
            NET_FACTS* facts = find( track );

            if( !facts )
                continue;

            if( track->Type() == PCB_VIA_T )
            {
                facts->vias++;
            }
            else
            {
                facts->tracks++;
                facts->length += track->GetLength();
                facts->widths.insert( track->GetWidth() );
                facts->layers.set( track->GetLayer() );
            }
        }

        for( const FOOTPRINT* footprint : m_board->Footprints() )
        {
            for( const PAD* pad : footprint->Pads() )
            {
                if( NET_FACTS* facts = find( pad ) )
                    facts->pads.push_back( pad );
            }
        }

        for( const ZONE* zone : m_board->Zones() )
        {
            if( zone->IsTeardropArea() )
                continue;

            if( NET_FACTS* facts = find( zone ) )
                facts->zones.push_back( zone );
        }

        const std::shared_ptr<CONNECTIVITY_DATA> connectivity = m_board->GetConnectivity();

        for( auto& [net, facts] : m_nets )
        {
            if( net >= connectivity->GetNetCount() )
                continue;

            if( const RN_NET* ratsnest = connectivity->GetRatsnestForNet( net ) )
            {
                for( const CN_EDGE& edge : ratsnest->GetUnsortedEdges() )
                {
                    if( edge.GetSourceNode() && edge.GetTargetNode() )
                        facts.missing.push_back( anchor( *edge.GetSourceNode() ) + wxS( " to " )
                                                 + anchor( *edge.GetTargetNode() ) );
                }
            }
        }
    }

    wxString anchor( const CN_ANCHOR& aAnchor )
    {
        if( aAnchor.Valid() && aAnchor.Parent()->Type() == PCB_PAD_T )
            return pinName( static_cast<const PAD*>( aAnchor.Parent() ) );

        return position( aAnchor.Pos() );
    }

    /// The name of a pin, as the design has it, without the number that the netlist may add to make it unique
    static wxString pinFunction( const PAD* aPad )
    {
        wxString name = aPad->GetPinFunction();

        name.EndsWith( wxS( "_" ) + aPad->GetNumber(), &name );
        return name == aPad->GetNumber() ? wxString() : name;
    }

    static wxString pinName( const PAD* aPad )
    {
        const FOOTPRINT* footprint = aPad->GetParentFootprint();

        return Data( ( footprint ? footprint->GetReference() : wxString( wxS( "?" ) ) ) + wxS( "." )
                     + aPad->GetNumber() );
    }

    wxString valueOf( const FOOTPRINT* aPart ) const
    {
        return Data( aPart->Value().GetShownText( m_variant, FOR_GUI ) );
    }

    wxString layerName( PCB_LAYER_ID aLayer ) const { return Data( m_board->GetLayerName( aLayer ) ); }

    wxString netName( int aNet ) const
    {
        const NETINFO_ITEM* net = m_board->FindNet( aNet );
        return net ? Data( UnescapeString( net->GetNetname() ) ) : wxString( wxS( "?" ) );
    }

    /// The net of a pin, as the design has it, empty when the schematic leaves it open
    static wxString pinNet( const PAD* aPad )
    {
        return aPad->IsNoConnectPad() ? wxString() : UnescapeString( aPad->GetNetname() );
    }

    wxString id( const BOARD_ITEM* aItem ) const { return wxS( ", id " ) + aItem->m_Uuid.AsString(); }

    /// The selection in one sentence, without the final stop
    wxString summary()
    {
        std::vector<wxString> pieces;
        std::vector<wxString> names;

        for( const FOOTPRINT* part : m_parts )
            names.push_back( Data( part->GetReference() ) );

        if( names.size() == 1 )
            pieces.push_back( wxS( "part " ) + names[0] );
        else if( !names.empty() )
            pieces.push_back( Count( names.size(), wxS( "part" ) ) + wxS( " (" ) + Join( names, 12 ) + wxS( ")" ) );

        names.clear();

        for( const PAD* pad : m_pads )
            names.push_back( pinName( pad ) );

        SortNatural( names );

        if( names.size() == 1 )
            pieces.push_back( wxS( "pad " ) + names[0] );
        else if( !names.empty() )
            pieces.push_back( Count( names.size(), wxS( "pad" ) ) + wxS( " (" ) + Join( names, 12 ) + wxS( ")" ) );

        std::vector<int> routedNets;

        for( const auto& [net, facts] : m_nets )
        {
            if( facts.selectedTracks || facts.selectedVias )
                routedNets.push_back( net );
        }

        if( routedNets.size() > 3 )
        {
            size_t vias = std::count_if( m_tracks.begin(), m_tracks.end(),
                                         []( const PCB_TRACK* aTrack )
                                         {
                                             return aTrack->Type() == PCB_VIA_T;
                                         } );

            std::vector<wxString> kinds;

            if( vias < m_tracks.size() )
                kinds.push_back( Count( m_tracks.size() - vias, wxS( "track" ) ) );

            if( vias > 0 )
                kinds.push_back( Count( vias, wxS( "via" ) ) );

            pieces.push_back( Join( kinds, 2, wxS( " and " ) )
                              + wxString::Format( wxS( " of %zu nets" ), routedNets.size() ) );
        }
        else
        {
            for( int net : routedNets )
            {
                const NET_FACTS& facts = m_nets[net];

                if( facts.tracks + facts.vias > 1 && facts.selectedTracks == facts.tracks
                    && facts.selectedVias == facts.vias )
                {
                    pieces.push_back( wxS( "net " ) + netName( net ) + wxS( " (all its tracks and vias)" ) );
                    continue;
                }

                std::vector<wxString> parts;

                if( facts.selectedTracks )
                {
                    parts.push_back( CountOf( facts.selectedTracks, facts.tracks, wxS( "track" ) ) );
                }

                if( facts.selectedVias )
                {
                    parts.push_back( CountOf( facts.selectedVias, facts.vias, wxS( "via" ) ) );
                }

                pieces.push_back( Join( parts, 2, wxS( " and " ) ) + wxS( " of net " ) + netName( net ) );
            }
        }

        const size_t unconnected = std::count_if( m_tracks.begin(), m_tracks.end(),
                                                  []( const PCB_TRACK* aTrack )
                                                  {
                                                      return aTrack->GetNetCode() <= 0;
                                                  } );

        if( unconnected )
            pieces.push_back( Count( unconnected, wxS( "routing item" ) ) + wxS( " without a net" ) );

        const size_t teardrops = std::count_if( m_zones.begin(), m_zones.end(),
                                                []( const ZONE* aZone )
                                                {
                                                    return aZone->IsTeardropArea();
                                                } );

        if( teardrops < m_zones.size() )
            pieces.push_back( Count( m_zones.size() - teardrops, wxS( "zone" ) ) );

        if( teardrops )
            pieces.push_back( Count( teardrops, wxS( "teardrop" ) ) );

        std::map<wxString, size_t> kinds;

        for( const BOARD_ITEM* item : m_others )
            kinds[item->GetFriendlyName()]++;

        for( const auto& [kind, count] : kinds )
            pieces.push_back( Count( count, kind.Lower() ) );

        return Join( pieces, 12, wxS( "; " ) );
    }

    template <typename T, typename F>
    void describeLines( wxString& aText, const std::vector<T>& aItems, size_t aLimit, F aDescribe )
    {
        // A short text either tells about every item or leaves it at the summary
        if( !m_full && aItems.size() > aLimit )
            return;

        for( size_t i = 0; i < std::min( aItems.size(), aLimit ); ++i )
            aText << wxS( "\n" ) << aDescribe( aItems[i] );

        if( aItems.size() > aLimit )
            aText << wxString::Format( wxS( "\n... %zu more" ), aItems.size() - aLimit );
    }

    void describeParts( wxString& aText )
    {
        const size_t blocks = m_full ? 40 : 3;
        const size_t lines = m_full ? 1000 : 20;

        for( size_t i = 0; i < std::min( m_parts.size(), lines ); ++i )
        {
            const FOOTPRINT* part = m_parts[i];

            aText << wxS( "\npart " ) << Data( part->GetReference() ) << ' ' << valueOf( part ) << wxS( ", " )
                  << Data( part->GetFPID().GetLibItemName().wx_str() ) << wxS( ", " ) << layerName( part->GetLayer() )
                  << wxS( " at " ) << position( part->GetPosition() );

            if( !part->GetOrientation().IsZero() )
                aText << wxS( ", " ) << Mm( part->GetOrientation().AsDegrees() ) << wxS( " deg" );

            if( part->GetDNPForVariant( m_variant ) )
                aText << wxS( ", do not populate" );

            if( part->IsLocked() )
                aText << wxS( ", locked" );

            // With many parts, one line for each
            if( m_parts.size() > blocks )
                continue;

            if( !part->GetSheetname().IsEmpty() )
                aText << wxS( ", sheet " ) << Data( part->GetSheetname() );

            aText << id( part );

            std::vector<PIN> pins;

            for( const PAD* pad : part->Pads() )
            {
                if( !pad->GetNumber().IsEmpty() )
                    pins.push_back( { pad->GetNumber(), pinFunction( pad ), pinNet( pad ) } );
            }

            std::stable_sort( pins.begin(), pins.end(),
                              []( const PIN& a, const PIN& b )
                              {
                                  return StrNumCmp( a.number, b.number ) < 0;
                              } );

            if( !pins.empty() )
                aText << wxS( "\n  pins by net: " ) << PinsByNet( pins, m_full ? 500 : 16, wxS( "; " ) );
        }

        if( m_parts.size() > lines )
            aText << wxString::Format( wxS( "\n... %zu more parts" ), m_parts.size() - lines );
    }

    wxString describePad( const PAD* aPad )
    {
        const FOOTPRINT* footprint = aPad->GetParentFootprint();
        wxString         text = wxS( "pad " ) + pinName( aPad );

        if( !pinFunction( aPad ).IsEmpty() )
            text << ' ' << Data( pinFunction( aPad ) );

        if( footprint )
            text << wxS( " of " ) << valueOf( footprint );

        const wxString net = pinNet( aPad );

        text << ( net.IsEmpty() ? wxString( wxS( ", not connected" ) ) : wxS( ", net " ) + Data( net ) );

        if( aPad->HasHole() )
        {
            const VECTOR2I drill = aPad->GetDrillSize();

            text << wxS( ", drill " ) << mm( drill.x );

            if( drill.x != drill.y )
                text << 'x' << mm( drill.y );
        }
        else
        {
            text << wxS( ", " ) << layerName( aPad->GetPrincipalLayer() );
        }

        const VECTOR2I size = aPad->GetBoundingBox().GetSize();

        text << wxS( ", " ) << mm( size.x ) << 'x' << mm( size.y ) << wxS( " at " ) << position( aPad->GetPosition() );
        return text + id( aPad );
    }

    wxString describeTrack( const PCB_TRACK* aTrack )
    {
        wxString text;

        if( aTrack->Type() == PCB_VIA_T )
        {
            const PCB_VIA* via = static_cast<const PCB_VIA*>( aTrack );

            text << wxS( "via " ) << mm( via->GetWidth( via->TopLayer() ) ) << wxS( " drill " )
                 << mm( via->GetDrillValue() ) << wxS( ", " ) << layerName( via->TopLayer() )
                 << wxS( " to " ) << layerName( via->BottomLayer() ) << wxS( ", at " )
                 << position( via->GetPosition() );
        }
        else
        {
            text << ( aTrack->Type() == PCB_ARC_T ? wxS( "arc track " ) : wxS( "track " ) )
                 << layerName( aTrack->GetLayer() ) << wxS( ", " ) << mm( aTrack->GetWidth() )
                 << wxS( " wide, " ) << mm( aTrack->GetLength() ) << wxS( " long, " )
                 << position( aTrack->GetStart() ) << wxS( " to " ) << position( aTrack->GetEnd() );
        }

        text << wxS( ", " )
             << ( aTrack->GetNetCode() > 0 ? wxS( "net " ) + netName( aTrack->GetNetCode() )
                                           : wxString( wxS( "no net" ) ) );

        if( aTrack->IsLocked() )
            text << wxS( ", locked" );

        return text + id( aTrack );
    }

    /// Where the selected tracks and vias are, and nothing else but the net if they are of several
    void describePlaces( wxString& aText )
    {
        std::vector<wxString>                         vias;
        std::map<PCB_LAYER_ID, std::vector<wxString>> tracks;

        const bool oneNet = std::ranges::all_of( m_tracks,
                                                 [&]( const PCB_TRACK* aTrack )
                                                 {
                                                     return aTrack->GetNetCode() == m_tracks[0]->GetNetCode();
                                                 } );

        for( const PCB_TRACK* track : m_tracks )
        {
            wxString place = position( track->GetStart() );

            if( track->Type() != PCB_VIA_T )
                place << wxS( " to " ) << position( track->GetEnd() );

            if( !oneNet )
            {
                place << ' ' << ( track->GetNetCode() > 0 ? netName( track->GetNetCode() )
                                                          : wxString( wxS( "without a net" ) ) );
            }

            ( track->Type() == PCB_VIA_T ? vias : tracks[track->GetLayer()] ).push_back( place );
        }

        if( !vias.empty() )
            aText << wxS( "\nvias at " ) << Join( vias, MAX_PLACES );

        for( const auto& [layer, places] : tracks )
        {
            if( !places.empty() )
                aText << wxS( "\ntracks on " ) << layerName( layer ) << wxS( ": " ) << Join( places, MAX_PLACES );
        }
    }

    wxString layers( const LSET& aLayers )
    {
        std::vector<wxString> names;

        for( PCB_LAYER_ID layer : aLayers.UIOrder() )
            names.push_back( layerName( layer ) );

        return Join( names, m_full ? 60 : 8, wxS( " " ) );
    }

    wxString describeZone( const ZONE* aZone )
    {
        wxString text = aZone->GetIsRuleArea()    ? wxS( "rule area" )
                        : aZone->IsTeardropArea() ? wxS( "teardrop" )
                                                  : wxS( "zone" );

        if( !aZone->GetZoneName().IsEmpty() )
            text << ' ' << Data( aZone->GetZoneName() );

        if( !aZone->GetIsRuleArea() )
        {
            text << wxS( ", " )
                 << ( aZone->GetNetCode() > 0 ? wxS( "net " ) + netName( aZone->GetNetCode() )
                                              : wxString( wxS( "no net" ) ) )
                 << wxString::Format( wxS( ", priority %u" ), aZone->GetAssignedPriority() )
                 << ( aZone->IsFilled() ? wxS( ", filled" ) : wxS( ", not filled" ) );
        }

        const BOX2I box = aZone->GetBoundingBox();

        text << wxS( ", " ) << layers( aZone->GetLayerSet() ) << wxS( ", from " ) << position( box.GetOrigin() )
             << wxS( " to " ) << position( box.GetEnd() );
        return text + id( aZone );
    }

    wxString describeOther( const BOARD_ITEM* aItem )
    {
        wxString text = Data( aItem->GetItemDescription( m_units, true ), 400 );

        if( aItem->Type() == PCB_GROUP_T )
        {
            std::vector<wxString> refs;
            size_t                others = 0;

            for( const EDA_ITEM* member : static_cast<const PCB_GROUP*>( aItem )->GetItems() )
            {
                if( member->Type() == PCB_FOOTPRINT_T )
                    refs.push_back( Data( static_cast<const FOOTPRINT*>( member )->GetReference() ) );
                else
                    others++;
            }

            SortNatural( refs );
            text << wxS( ": " );

            if( !refs.empty() )
                text << wxS( "parts " ) << Join( refs, m_full ? 500 : 20 ) << wxS( " and " );

            text << Count( others, wxS( "other item" ) );
        }

        text << wxS( " at " ) << position( aItem->GetPosition() );
        return text + id( aItem );
    }

    void describeNets( wxString& aText )
    {
        std::vector<std::pair<wxString, int>> nets;

        for( const auto& [net, facts] : m_nets )
            nets.emplace_back( netName( net ), net );

        std::sort( nets.begin(), nets.end(),
                   [&]( const auto& a, const auto& b )
                   {
                       const bool highlightedA = m_nets[a.second].highlighted;
                       const bool highlightedB = m_nets[b.second].highlighted;

                       if( highlightedA != highlightedB )
                           return highlightedA;

                       return StrNumCmp( a.first, b.first ) < 0;
                   } );

        const size_t blocks = m_full ? 40 : 2;
        const size_t lines = m_full ? 1000 : 16;

        for( size_t i = 0; i < std::min( nets.size(), lines ); ++i )
        {
            if( nets.size() <= blocks )
                describeNet( aText, nets[i].second );
            else
                describeNetInLine( aText, nets[i].second );
        }

        if( nets.size() > lines )
            aText << wxString::Format( wxS( "\n... %zu more nets" ), nets.size() - lines );
    }

    wxString netHeading( int aNet )
    {
        const NETINFO_ITEM* net = m_board->FindNet( aNet );
        wxString            text = wxS( "\nnet " ) + netName( aNet );

        if( net && net->GetNetClass() )
            text << wxS( " (class " ) << Data( net->GetNetClass()->GetHumanReadableName() ) << wxS( ")" );

        return text;
    }

    /// The pins of a net as REF.PAD NAME (VALUE), the value with the first pin of its part
    std::vector<wxString> netPins( const NET_FACTS& aFacts, bool aWithNames )
    {
        std::vector<const PAD*> pads = aFacts.pads;

        std::sort( pads.begin(), pads.end(),
                   []( const PAD* a, const PAD* b )
                   {
                       return StrNumCmp( pinName( a ), pinName( b ) ) < 0;
                   } );

        std::vector<wxString> pins;
        const FOOTPRINT*      last = nullptr;
        wxString              lastName;

        for( const PAD* pad : pads )
        {
            const FOOTPRINT* footprint = pad->GetParentFootprint();
            wxString         text = pinName( pad );

            if( text == lastName )
                continue;

            lastName = text;

            if( aWithNames && !pinFunction( pad ).IsEmpty() )
                text << ' ' << Data( pinFunction( pad ) );

            if( aWithNames && footprint && footprint != last )
                text << wxS( " (" ) << valueOf( footprint ) << wxS( ")" );

            last = footprint;
            pins.push_back( text );
        }

        return pins;
    }

    wxString routing( const NET_FACTS& aFacts )
    {
        wxString text;

        if( aFacts.pads.size() < 2 && aFacts.missing.empty() )
            text = wxS( "nothing to connect" );
        else if( aFacts.missing.empty() )
            text = wxS( "fully routed" );
        else if( aFacts.tracks + aFacts.vias == 0 && aFacts.zones.empty() )
            text = wxS( "not routed" );
        else
            text = wxS( "partly routed" );

        if( !aFacts.missing.empty() )
            text << wxS( ", " ) << Count( aFacts.missing.size(), wxS( "connection" ) ) << wxS( " missing" );

        return text;
    }

    void describeNet( wxString& aText, int aNet )
    {
        const NET_FACTS&            facts = m_nets[aNet];
        const std::vector<wxString> pins = netPins( facts, true );

        aText << netHeading( aNet );

        if( const NETINFO_ITEM* pair = m_board->DpCoupledNet( m_board->FindNet( aNet ) ) )
            aText << wxS( ", differential pair with " ) << Data( UnescapeString( pair->GetNetname() ) );

        aText << wxS( "\n  " ) << Count( pins.size(), wxS( "pin" ) );

        if( !pins.empty() )
            aText << wxS( ": " ) << Join( pins, m_full ? 500 : 16 );

        aText << wxS( "\n  " ) << routing( facts );

        if( !facts.missing.empty() )
            aText << wxS( ": " ) << Join( facts.missing, m_full ? 100 : 4 );

        if( facts.tracks || facts.vias )
        {
            aText << wxS( "\n  " ) << Count( facts.tracks, wxS( "track" ) ) << wxS( ", " )
                  << Count( facts.vias, wxS( "via" ) );

            if( facts.tracks )
            {
                std::vector<wxString> widths;

                for( int width : facts.widths )
                    widths.push_back( mm( width ) );

                aText << wxS( ", " ) << mm( facts.length ) << wxS( " mm long, " ) << Join( widths, 6, wxS( "/" ) )
                      << wxS( " mm wide, on " ) << layers( facts.layers );
            }
        }

        describeNetZones( aText, facts.zones );
    }

    /// A line for each layer, or set of layers: a net may have many zones on one
    void describeNetZones( wxString& aText, const std::vector<const ZONE*>& aZones )
    {
        struct GROUP
        {
            wxString              layers;
            size_t                count = 0;
            size_t                unfilled = 0;
            std::vector<wxString> names;
        };

        std::vector<GROUP> groups;

        for( const ZONE* zone : aZones )
        {
            const wxString on = layers( zone->GetLayerSet() );
            auto           group = std::find_if( groups.begin(), groups.end(),
                                                 [&]( const GROUP& aGroup )
                                                 {
                                                     return aGroup.layers == on;
                                                 } );

            if( group == groups.end() )
                group = groups.insert( group, { on, 0, 0, {} } );

            group->count++;

            if( !zone->IsFilled() )
                group->unfilled++;

            if( !zone->GetZoneName().IsEmpty() )
                group->names.push_back( Data( zone->GetZoneName() ) );
        }

        const size_t limit = m_full ? 60 : 6;

        for( size_t i = 0; i < std::min( groups.size(), limit ); ++i )
        {
            GROUP& group = groups[i];

            aText << wxS( "\n  " ) << Count( group.count, wxS( "zone" ) ) << wxS( " on " ) << group.layers;

            if( group.unfilled )
                aText << wxString::Format( wxS( ", %zu not filled" ), group.unfilled );

            SortNatural( group.names );

            if( !group.names.empty() )
                aText << wxS( ": " ) << Join( group.names, m_full ? 40 : 4 );
        }

        if( groups.size() > limit )
            aText << wxString::Format( wxS( "\n  zones on %zu more layers" ), groups.size() - limit );
    }

    void describeNetInLine( wxString& aText, int aNet )
    {
        const NET_FACTS& facts = m_nets[aNet];

        aText << netHeading( aNet ) << wxS( ": " ) << Join( netPins( facts, false ), 6 ) << wxS( "; " )
              << routing( facts );

        if( facts.tracks )
            aText << wxS( ", " ) << mm( facts.length ) << wxS( " mm" );
    }

    BOARD*          m_board;
    const wxString  m_variant; ///< The one shown, empty for the default
    UNITS_PROVIDER* m_units;
    IDE_DETAIL      m_detail;
    bool            m_full;

    std::vector<const FOOTPRINT*>  m_parts;
    std::vector<const PAD*>        m_pads;
    std::vector<const PCB_TRACK*>  m_tracks; ///< And vias
    std::vector<const ZONE*>       m_zones;
    std::vector<const BOARD_ITEM*> m_others;

    std::map<int, NET_FACTS> m_nets; ///< Highlighted, or of a selected item other than a part
};

} // namespace


PCB_IDE_TOOL::PCB_IDE_TOOL() :
        IDE_TOOL( "pcbnew.Agent" )
{
}


bool PCB_IDE_TOOL::Init()
{
    CONDITIONAL_MENU& menu = m_toolMgr->GetTool<PCB_SELECTION_TOOL>()->GetToolMenu().GetMenu();

    menu.AddItem( sendSelection, SELECTION_CONDITIONS::NotEmpty, 1000 );

    return IDE_TOOL::Init();
}


PCB_EDIT_FRAME* PCB_IDE_TOOL::frame() const
{
    return getEditFrame<PCB_EDIT_FRAME>();
}


wxString PCB_IDE_TOOL::IdeDocumentPath()
{
    return frame()->GetBoard()->GetFileName();
}


bool PCB_IDE_TOOL::IsDocument( const kiapi::common::types::DocumentSpecifier& aDocument )
{
    return !frame()->IsClosing() && aDocument.type() == kiapi::common::types::DocumentType::DOCTYPE_PCB
           && wxString::FromUTF8( aDocument.board_filename() ) == wxFileName( IdeDocumentPath() ).GetFullName();
}


IDE_DESCRIPTION PCB_IDE_TOOL::IdeDescribe( IDE_DETAIL aDetail )
{
    const KIGFX::RENDER_SETTINGS* settings = getView()->GetPainter()->GetSettings();
    DESCRIBER                     describer( frame()->GetBoard(), frame(), aDetail );

    return describer.Describe( m_toolMgr->GetTool<PCB_SELECTION_TOOL>()->GetSelection(),
                               settings->IsHighlightEnabled() ? settings->GetHighlightNetCodes() : std::set<int>(),
                               HighlightedNetChain(),
                               aDetail == IDE_DETAIL::BRIEF ? std::nullopt : subjectArea( false ) );
}


std::vector<wxString> PCB_IDE_TOOL::HighlightedNets()
{
    const KIGFX::RENDER_SETTINGS* settings = getView()->GetPainter()->GetSettings();
    std::vector<wxString>         names;

    if( settings->IsHighlightEnabled() )
    {
        for( int code : settings->GetHighlightNetCodes() )
        {
            if( const NETINFO_ITEM* net = frame()->GetBoard()->FindNet( code ) )
                names.push_back( net->GetNetname() );
        }
    }

    return names;
}


wxString PCB_IDE_TOOL::HighlightedNetChain()
{
    return static_cast<KIGFX::PCB_RENDER_SETTINGS*>( getView()->GetPainter()->GetSettings() )
            ->GetHighlightedNetChain();
}


size_t PCB_IDE_TOOL::fingerprint()
{
    const KIGFX::RENDER_SETTINGS* settings = getView()->GetPainter()->GetSettings();
    size_t                        hash = hash_val( frame()->GetBoard()->GetTimeStamp(), HighlightedNetChain(),
                                                   frame()->GetBoard()->GetCurrentVariant() );

    for( const EDA_ITEM* item : m_toolMgr->GetTool<PCB_SELECTION_TOOL>()->GetSelection() )
        hash_combine( hash, item );

    if( settings->IsHighlightEnabled() )
    {
        for( int net : settings->GetHighlightNetCodes() )
            hash_combine( hash, net );
    }

    return hash;
}


bool PCB_IDE_TOOL::isMoving()
{
    const PCB_SELECTION& selection = m_toolMgr->GetTool<PCB_SELECTION_TOOL>()->GetSelection();

    return !selection.Empty() && selection.Front()->IsMoving();
}


/// Without the texts of a footprint, which may be far away
static BOX2I areaOf( const BOARD_ITEM* aItem )
{
    if( aItem->Type() == PCB_FOOTPRINT_T )
        return static_cast<const FOOTPRINT*>( aItem )->GetBoundingBox( false );

    return aItem->GetBoundingBox();
}


std::optional<BOX2I> PCB_IDE_TOOL::subjectArea( bool aWithHighlights )
{
    const PCB_SELECTION&          selection = m_toolMgr->GetTool<PCB_SELECTION_TOOL>()->GetSelection();
    const KIGFX::RENDER_SETTINGS* settings = getView()->GetPainter()->GetSettings();
    BOX2I                         area;

    for( const EDA_ITEM* item : selection )
    {
        if( item->IsBOARD_ITEM() )
            area.Merge( areaOf( static_cast<const BOARD_ITEM*>( item ) ) );
    }

    if( settings->IsHighlightEnabled() && ( aWithHighlights || selection.Empty() ) )
    {
        // A zone would add most of the board to any net with one
        for( const BOARD_CONNECTED_ITEM* item : frame()->GetBoard()->AllConnectedItems() )
        {
            if( item->Type() != PCB_ZONE_T && settings->GetHighlightNetCodes().contains( item->GetNetCode() ) )
                area.Merge( areaOf( item ) );
        }
    }

    return area.IsValid() ? std::optional( area ) : std::nullopt;
}


std::optional<BOX2I> PCB_IDE_TOOL::ItemsArea( const std::vector<KIID>& aItems )
{
    BOX2I area;

    for( const KIID& id : aItems )
    {
        const BOARD_ITEM* item = frame()->GetBoard()->ResolveItem( id, true );

        if( !item )
            return std::nullopt;

        area.Merge( areaOf( item ) );
    }

    return area;
}


BOX2I PCB_IDE_TOOL::DocumentArea()
{
    const BOX2I edges = frame()->GetBoard()->GetBoardEdgesBoundingBox();

    return edges.GetWidth() > 0 && edges.GetHeight() > 0 ? edges : frame()->GetBoard()->GetBoundingBox();
}


double PCB_IDE_TOOL::drawingWork( const KIGFX::VIEW_ITEM* aItem, int aLayer ) const
{
    if( !IsZoneFillLayer( aLayer ) )
        return 1.0;

    // Drawn whole, however little of it is seen
    const ZONE* zone = dynamic_cast<const ZONE*>( aItem );
    const auto  layer = static_cast<PCB_LAYER_ID>( aLayer - LAYER_ZONE_START );

    if( !zone || !zone->HasFilledPolysForLayer( layer ) )
        return 1.0;

    return 1.0 + 0.004 * zone->GetFilledPolysList( layer )->TotalVertices();
}


std::unique_ptr<KIGFX::PAINTER> PCB_IDE_TOOL::createPainter( KIGFX::GAL* aGal )
{
    auto painter = std::make_unique<KIGFX::PCB_PAINTER>( aGal, FRAME_PCB_EDITOR );

    *painter->GetSettings() = *static_cast<KIGFX::PCB_RENDER_SETTINGS*>( getView()->GetPainter()->GetSettings() );
    return painter;
}


std::vector<IDE_DIAGNOSTICS> PCB_IDE_TOOL::IdeDiagnostics( const std::function<bool( const wxString& )>& aWanted,
                                                           size_t aLimit )
{
    BOARD* board = frame()->GetBoard();

    if( !aWanted( board->GetFileName() ) )
        return {};

    std::vector<const MARKER_BASE*> markers( board->Markers().begin(), board->Markers().end() );
    const size_t                    omitted = keepMostSevere( markers, aLimit );
    const BOARD_RC_ITEM_RESOLVER    resolver( *board );

    IDE_DIAGNOSTICS result{ board->GetFileName(), wxS( "DRC" ), board->GetDrcState(), {}, omitted };

    for( const MARKER_BASE* marker : markers )
    {
        result.entries.push_back( describeViolation(
                *marker->GetRCItem(), marker->GetSeverity(),
                wxS( " at " ) + position( marker->GetPos() ) + wxS( " mm" ), resolver ) );
    }

    return { result };
}
