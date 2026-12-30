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

#include <api/sch_ide_tool.h>

#include <algorithm>
#include <map>
#include <set>

#include <wx/filename.h>

#include <advanced_config.h>
#include <api/common/types/base_types.pb.h>
#include <api/ide_text.h>
#include <connectivity/conn_engine.h>
#include <connectivity/conn_facade.h>
#include <connectivity/conn_navigation.h>
#include <connectivity/conn_netchain_manager.h>
#include <erc/erc_item.h>
#include <hash.h>
#include <netclass.h>
#include <project.h>
#include <sch_edit_frame.h>
#include <sch_group.h>
#include <sch_label.h>
#include <sch_line.h>
#include <sch_marker.h>
#include <sch_netchain.h>
#include <sch_painter.h>
#include <sch_pin.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_pin.h>
#include <sch_symbol.h>
#include <schematic.h>
#include <string_utils.h>
#include <tool/conditional_menu.h>
#include <tool/tool_manager.h>
#include <tools/sch_selection.h>
#include <tools/sch_selection_tool.h>

using namespace IDE_TEXT;


namespace
{

wxString position( const VECTOR2I& aPos )
{
    return Position( schIUScale.IUTomm( aPos.x ), schIUScale.IUTomm( aPos.y ) );
}


wxString labelKind( const SCH_ITEM* aLabel )
{
    switch( aLabel->Type() )
    {
    case SCH_LABEL_T:           return wxS( "local label" );
    case SCH_GLOBAL_LABEL_T:    return wxS( "global label" );
    case SCH_HIER_LABEL_T:      return wxS( "hierarchical label" );
    case SCH_DIRECTIVE_LABEL_T: return wxS( "directive label" );
    case SCH_SHEET_PIN_T:       return wxS( "sheet pin" );
    default:                    return wxS( "label" );
    }
}


/// The direction a label gives its signal, with a space in front; empty for local ones
wxString labelShape( const SCH_LABEL_BASE* aLabel )
{
    if( aLabel->Type() == SCH_LABEL_T || aLabel->Type() == SCH_DIRECTIVE_LABEL_T )
        return wxEmptyString;

    switch( aLabel->GetShape() )
    {
    case L_INPUT:    return wxS( " input" );
    case L_OUTPUT:   return wxS( " output" );
    case L_BIDI:     return wxS( " bidirectional" );
    case L_TRISTATE: return wxS( " tri-state" );
    default:         return wxS( " passive" );
    }
}


/// Describes one state of the schematic editor, then is thrown away
class DESCRIBER
{
public:
    /// @param aNetsKnown is false when the published connectivity may not hold for what is drawn
    DESCRIBER( SCH_EDIT_FRAME* aFrame, IDE_DETAIL aDetail, bool aNetsKnown ) :
            m_frame( aFrame ),
            m_schematic( aFrame->Schematic() ),
            m_sheet( aFrame->GetCurrentSheet() ),
            m_variant( m_schematic.GetCurrentVariant() ),
            m_query( m_schematic ),
            m_netsKnown( aNetsKnown ),
            m_detail( aDetail ),
            m_full( aDetail == IDE_DETAIL::FULL )
    {
    }

    IDE_DESCRIPTION Describe( const SCH_SELECTION& aSelection, const std::vector<wxString>& aHighlighted,
                              const wxString& aChain, const std::optional<BOX2I>& aArea )
    {
        IDE_DESCRIPTION result;

        m_highlighted.insert( aHighlighted.begin(), aHighlighted.end() );
        sortSelection( aSelection );

        result.itemCount = aSelection.Empty() ? aHighlighted.size() : aSelection.Size();

        wxString& text = result.text;

        text << wxS( "KiCad schematic editor, " ) << Data( wxFileName( m_schematic.GetFileName() ).GetFullName() )
             << wxS( ", sheet " ) << sheetName( m_sheet ) << wxS( " (page " ) << Data( m_sheet.GetPageNumber() )
             << wxS( ")" );

        if( !m_variant.IsEmpty() )
            text << wxS( ", variant " ) << Data( m_variant );

        text << wxS( ". " );

        if( !aHighlighted.empty() )
        {
            std::vector<wxString> names;

            for( const wxString& net : aHighlighted )
                names.push_back( netName( net ) );

            SortNatural( names );
            text << wxS( "Highlighted: " );

            if( !aChain.IsEmpty() )
                text << wxS( "net chain " ) << netName( aChain ) << wxS( " with " );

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
            text << wxS( " Positions are in mm, y points down." );

        if( !m_netsKnown )
            text << wxS( " What is connected is not known now: KiCad has yet to work it out after an edit." );

        describeParts( text );
        describeLines( text, m_pins,
                       [&]( const SCH_PIN* aPin )
                       {
                           return describePin( aPin );
                       } );

        if( m_wires.size() <= ( m_full ? 200 : MAX_PLACES ) )
            describeWires( text );

        describeLines( text, m_labels,
                       [&]( const SCH_LABEL_BASE* aLabel )
                       {
                           return describeLabel( aLabel );
                       } );
        describeLines( text, m_sheets,
                       [&]( const SCH_SHEET* aSheet )
                       {
                           return describeSheet( aSheet );
                       } );
        describeLines( text, m_others,
                       [&]( const SCH_ITEM* aItem )
                       {
                           return describeOther( aItem );
                       } );
        describeNets( text );

        return result;
    }

private:
    static wxString sheetName( const SCH_SHEET_PATH& aPath ) { return Data( aPath.PathHumanReadable( true ) ); }

    static wxString netName( const wxString& aNet ) { return Data( UnescapeString( aNet ) ); }

    static wxString labelText( const SCH_LABEL_BASE* aLabel, const SCH_SHEET_PATH& aSheet )
    {
        return Data( UnescapeString( aLabel->GetShownText( &aSheet, FOR_CANVAS ) ) );
    }

    /// The full name of the net an item is on, as the design has it, empty when it is on none
    static wxString netOf( const SCH_ITEM* aItem, const SCH_SHEET_PATH& aSheet )
    {
        const wxString name = aItem->GetConnectionName( &aSheet ).value_or( wxString() );

        // KiCad makes up a net for every pin that is left open
        return name.StartsWith( wxS( "unconnected-(" ) ) ? wxString() : name;
    }

    void sortSelection( const SCH_SELECTION& aSelection )
    {
        for( EDA_ITEM* edaItem : aSelection )
        {
            if( !edaItem->IsSCH_ITEM() )
                continue;

            const SCH_ITEM* item = static_cast<const SCH_ITEM*>( edaItem );

            switch( item->Type() )
            {
            case SCH_SYMBOL_T:
            {
                const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( item );

                if( !symbol->IsPower() )
                {
                    m_parts.push_back( symbol );
                    continue;
                }

                // A power symbol is a way to write a net name
                m_power++;

                for( const SCH_PIN* pin : symbol->GetPins( &m_sheet ) )
                    addNet( pin );

                continue;
            }

            case SCH_PIN_T: m_pins.push_back( static_cast<const SCH_PIN*>( item ) ); break;

            case SCH_LABEL_T:
            case SCH_GLOBAL_LABEL_T:
            case SCH_HIER_LABEL_T:
            case SCH_DIRECTIVE_LABEL_T:
            case SCH_SHEET_PIN_T: m_labels.push_back( static_cast<const SCH_LABEL_BASE*>( item ) ); break;

            case SCH_SHEET_T: m_sheets.push_back( static_cast<const SCH_SHEET*>( item ) ); continue;

            case SCH_LINE_T:
                if( static_cast<const SCH_LINE*>( item )->IsGraphicLine() )
                {
                    m_others.push_back( item );
                    continue;
                }

                m_wires.push_back( item );
                break;

            case SCH_JUNCTION_T:
            case SCH_BUS_WIRE_ENTRY_T:
            case SCH_BUS_BUS_ENTRY_T: m_wires.push_back( item ); break;

            default: m_others.push_back( item ); continue;
            }

            addNet( item );
        }

        std::sort( m_parts.begin(), m_parts.end(),
                   [&]( const SCH_SYMBOL* a, const SCH_SYMBOL* b )
                   {
                       return StrNumCmp( a->GetRef( &m_sheet ), b->GetRef( &m_sheet ) ) < 0;
                   } );
    }

    void addNet( const SCH_ITEM* aItem )
    {
        if( !m_netsKnown )
            return;

        const wxString net = netOf( aItem, m_sheet );

        if( !net.IsEmpty() )
            m_selectedNets[net] += aItem->Type() == SCH_LINE_T ? 1 : 0;
    }

    static wxString reference( const SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aSheet )
    {
        // Without the unit, which pins do not need
        return aSymbol->GetRef( &aSheet, false );
    }

    static wxString pinName( const SCH_PIN* aPin, const SCH_SHEET_PATH& aSheet )
    {
        const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( aPin->GetParentSymbol() );

        return Data( ( symbol ? reference( symbol, aSheet ) : wxString( wxS( "?" ) ) ) + wxS( "." )
                     + aPin->GetShownNumber() );
    }

    wxString valueOf( const SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aSheet ) const
    {
        return Data( aSymbol->GetValue( &aSheet, FOR_GUI, m_variant ) );
    }

    static wxString id( const SCH_ITEM* aItem ) { return wxS( ", id " ) + aItem->m_Uuid.AsString(); }

    /// The selection in one sentence, without the final stop
    wxString summary()
    {
        std::vector<wxString> pieces;
        std::vector<wxString> names;

        auto add = [&]( const wxString& aSingular )
        {
            if( names.size() == 1 )
                pieces.push_back( aSingular + wxS( " " ) + names[0] );
            else if( !names.empty() )
                pieces.push_back( Count( names.size(), aSingular ) + wxS( " (" ) + Join( names, 12 ) + wxS( ")" ) );

            names.clear();
        };

        for( const SCH_SYMBOL* part : m_parts )
            names.push_back( Data( part->GetRef( &m_sheet, true ) ) );

        add( wxS( "part" ) );

        for( const SCH_PIN* pin : m_pins )
            names.push_back( pinName( pin, m_sheet ) );

        add( wxS( "pin" ) );

        if( m_selectedNets.size() == 1 && m_wires.size() > 0 )
        {
            const auto& [net, wires] = *m_selectedNets.begin();
            size_t total = 0;

            // This sheet only, as is the selection
            for( const auto& [path, items] : m_query.NetItems( net, false ) )
            {
                if( path == m_sheet )
                {
                    total = std::count_if( items.begin(), items.end(),
                                           []( const SCH_ITEM* aItem )
                                           {
                                               return aItem->Type() == SCH_LINE_T;
                                           } );
                }
            }

            if( wires == total && total > 1 )
            {
                pieces.push_back( wxS( "net " ) + netName( net ) + wxS( " (all its wires on this sheet)" ) );
            }
            else
            {
                pieces.push_back( ( wires > 0 ? CountOf( wires, total, wxS( "wire" ) )
                                              : Count( m_wires.size(), wxS( "junction" ) ) )
                                  + wxS( " of net " ) + netName( net ) );
            }
        }
        else if( !m_wires.empty() )
        {
            pieces.push_back( Count( m_wires.size(), wxS( "wire" ) )
                              + ( !m_netsKnown             ? wxString()
                                  : m_selectedNets.empty() ? wxString( wxS( " without a net" ) )
                                                         : wxS( " and junctions of " )
                                                                   + Count( m_selectedNets.size(), wxS( "net" ) ) ) );
        }

        for( const SCH_LABEL_BASE* label : m_labels )
            names.push_back( labelText( label, m_sheet ) );

        add( wxS( "label" ) );

        if( m_power )
            pieces.push_back( Count( m_power, wxS( "power symbol" ) ) );

        for( const SCH_SHEET* sheet : m_sheets )
            names.push_back( Data( sheet->GetName() ) );

        add( wxS( "sheet" ) );

        std::map<wxString, size_t> kinds;

        for( const SCH_ITEM* item : m_others )
            kinds[item->GetFriendlyName()]++;

        for( const auto& [kind, count] : kinds )
            pieces.push_back( Count( count, kind.Lower() ) );

        return Join( pieces, 12, wxS( "; " ) );
    }

    template <typename T, typename F>
    void describeLines( wxString& aText, const std::vector<T>& aItems, F aDescribe )
    {
        const size_t limit = m_full ? 200 : 8;

        // A short text either tells about every item or leaves it at the summary
        if( !m_full && aItems.size() > limit )
            return;

        for( size_t i = 0; i < std::min( aItems.size(), limit ); ++i )
            aText << wxS( "\n" ) << aDescribe( aItems[i] );

        if( aItems.size() > limit )
            aText << wxString::Format( wxS( "\n... %zu more" ), aItems.size() - limit );
    }

    void describeParts( wxString& aText )
    {
        const size_t blocks = m_full ? 40 : 3;
        const size_t lines = m_full ? 1000 : 20;

        for( size_t i = 0; i < std::min( m_parts.size(), lines ); ++i )
        {
            const SCH_SYMBOL* part = m_parts[i];
            const wxString    footprint = part->GetFootprintFieldText( &m_sheet, FOR_GUI, m_variant );

            aText << wxS( "\npart " ) << Data( part->GetRef( &m_sheet, true ) ) << ' ' << valueOf( part, m_sheet )
                  << wxS( ", symbol " ) << Data( part->GetLibId().GetUniStringLibId() )
                  << ( footprint.IsEmpty() ? wxString( wxS( ", no footprint" ) )
                                           : wxS( ", footprint " ) + Data( footprint ) );

            if( part->GetUnitCount() > 1 )
            {
                aText << wxString::Format( wxS( ", unit %d of %d" ), part->GetUnitSelection( &m_sheet ),
                                           part->GetUnitCount() );
            }

            if( part->GetDNP( &m_sheet, m_variant ) )
                aText << wxS( ", do not populate" );

            aText << wxS( ", at " ) << position( part->GetPosition() );

            // With many parts, one line for each
            if( m_parts.size() > blocks )
                continue;

            aText << id( part );

            if( !m_netsKnown )
                continue;

            std::vector<PIN> pins;

            for( const SCH_PIN* pin : part->GetPins( &m_sheet ) )
            {
                pins.push_back( { pin->GetShownNumber(), UnescapeString( pin->GetShownName() ),
                                  UnescapeString( netOf( pin, m_sheet ) ) } );
            }

            std::stable_sort( pins.begin(), pins.end(),
                              []( const PIN& a, const PIN& b )
                              {
                                  return StrNumCmp( a.number, b.number ) < 0;
                              } );

            if( !pins.empty() )
            {
                aText << ( part->GetUnitCount() > 1 ? wxS( "\n  pins of this unit by net: " )
                                                    : wxS( "\n  pins by net: " ) )
                      << PinsByNet( pins, m_full ? 500 : 16, wxS( "; " ) );
            }
        }

        if( m_parts.size() > lines )
            aText << wxString::Format( wxS( "\n... %zu more parts" ), m_parts.size() - lines );
    }

    wxString netPhrase( const SCH_ITEM* aItem )
    {
        if( !m_netsKnown )
            return wxS( ", net not known" );

        const wxString net = netOf( aItem, m_sheet );
        return net.IsEmpty() ? wxString( wxS( ", not connected" ) ) : wxS( ", net " ) + netName( net );
    }

    wxString describePin( const SCH_PIN* aPin )
    {
        const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( aPin->GetParentSymbol() );
        wxString          text = wxS( "pin " ) + pinName( aPin, m_sheet );

        if( aPin->GetShownName() != wxS( "~" ) && !aPin->GetShownName().IsEmpty() )
            text << ' ' << Data( UnescapeString( aPin->GetShownName() ) );

        if( symbol )
            text << wxS( " of " ) << valueOf( symbol, m_sheet );

        text << wxS( ", " ) << aPin->GetCanonicalElectricalTypeName() << netPhrase( aPin ) << wxS( ", at " )
             << position( aPin->GetPosition() );
        return text + id( aPin );
    }

    /// Where the selected wires and what joins them are
    void describeWires( wxString& aText )
    {
        std::vector<wxString> wires;
        std::vector<wxString> buses;
        std::vector<wxString> junctions;
        std::vector<wxString> entries;

        for( const SCH_ITEM* item : m_wires )
        {
            if( item->Type() == SCH_LINE_T )
            {
                const SCH_LINE* line = static_cast<const SCH_LINE*>( item );

                ( line->IsBus() ? buses : wires )
                        .push_back( position( line->GetStartPoint() ) + wxS( " to " )
                                    + position( line->GetEndPoint() ) );
            }
            else
            {
                ( item->Type() == SCH_JUNCTION_T ? junctions : entries ).push_back( position( item->GetPosition() ) );
            }
        }

        auto add = [&]( const wxString& aWhat, const std::vector<wxString>& aPlaces )
        {
            if( !aPlaces.empty() )
                aText << wxS( "\n" ) << aWhat << ' ' << Join( aPlaces, aPlaces.size() );
        };

        add( wxS( "wires from" ), wires );
        add( wxS( "buses from" ), buses );
        add( wxS( "junctions at" ), junctions );
        add( wxS( "bus entries at" ), entries );
    }

    wxString describeLabel( const SCH_LABEL_BASE* aLabel )
    {
        return labelKind( aLabel ) + wxS( " " ) + labelText( aLabel, m_sheet ) + labelShape( aLabel )
               + netPhrase( aLabel ) + wxS( ", at " ) + position( aLabel->GetPosition() ) + id( aLabel );
    }

    wxString describeSheet( const SCH_SHEET* aSheet )
    {
        std::vector<wxString> pins;

        for( const SCH_SHEET_PIN* pin : aSheet->GetPins() )
        {
            const wxString net = netOf( pin, m_sheet );

            pins.push_back( Data( UnescapeString( pin->GetText() ) ) + labelShape( pin ) + wxS( ": " )
                            + ( !m_netsKnown    ? wxString( wxS( "not known" ) )
                                : net.IsEmpty() ? wxString( wxS( "not connected" ) )
                                                : netName( net ) ) );
        }

        SortNatural( pins );

        wxString text = wxS( "sheet " ) + Data( aSheet->GetName() ) + wxS( ", file " ) + Data( aSheet->GetFileName() )
                        + wxS( ", at " ) + position( aSheet->GetPosition() ) + id( aSheet );

        if( !pins.empty() )
            text << wxS( "\n  pins with their nets: " ) << Join( pins, m_full ? 500 : 16, wxS( "; " ) );

        return text;
    }

    wxString describeOther( const SCH_ITEM* aItem )
    {
        wxString text = Data( aItem->GetItemDescription( m_frame, true ), 400 );

        if( aItem->Type() == SCH_GROUP_T )
        {
            std::vector<wxString> refs;
            size_t                others = 0;

            for( const EDA_ITEM* member : static_cast<const SCH_GROUP*>( aItem )->GetItems() )
            {
                if( member->Type() == SCH_SYMBOL_T )
                    refs.push_back( Data( static_cast<const SCH_SYMBOL*>( member )->GetRef( &m_sheet, true ) ) );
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
        if( !m_netsKnown )
            return;

        std::vector<wxString> nets( m_highlighted.begin(), m_highlighted.end() );
        std::vector<wxString> selected;

        for( const auto& [net, wires] : m_selectedNets )
        {
            if( !m_highlighted.contains( net ) )
                selected.push_back( net );
        }

        SortNatural( nets );
        SortNatural( selected );
        nets.insert( nets.end(), selected.begin(), selected.end() );

        const size_t blocks = m_full ? 40 : 2;
        const size_t lines = m_full ? 1000 : 16;

        for( size_t i = 0; i < std::min( nets.size(), lines ); ++i )
            describeNet( aText, nets[i], nets.size() <= blocks );

        if( nets.size() > lines )
            aText << wxString::Format( wxS( "\n... %zu more nets" ), nets.size() - lines );
    }

    void describeNet( wxString& aText, const wxString& aNet, bool aBlock )
    {
        const SCH_CONNECTIVITY::NET_ITEMS_BY_SHEET itemsBySheet = m_query.NetItems( aNet, false );
        const std::vector<wxString>                signals = m_query.SignalNames( aNet );

        // Of a bus, the signals are its members
        const bool isBus = signals.size() != 1 || signals[0] != aNet;

        std::vector<std::pair<const SCH_PIN*, const SCH_SHEET_PATH*>> pins;
        std::vector<wxString>                                         labels;
        std::vector<wxString>                                         sheets;
        std::map<wxString, size_t>                                    power;
        wxString                                                      netclass;

        for( const auto& [path, items] : itemsBySheet )
        {
            sheets.push_back( sheetName( path ) );

            for( const SCH_ITEM* item : items )
            {
                if( netclass.IsEmpty() )
                    netclass = item->GetEffectiveNetClass( &path )->GetHumanReadableName();

                switch( item->Type() )
                {
                case SCH_PIN_T:
                {
                    const SCH_PIN*    pin = static_cast<const SCH_PIN*>( item );
                    const SCH_SYMBOL* symbol = dynamic_cast<const SCH_SYMBOL*>( pin->GetParentSymbol() );

                    // As the netlist has it: also a power symbol whose library lacks the flag is no part
                    if( symbol && !symbol->IsPower() && !symbol->GetRef( &path ).StartsWith( wxS( "#" ) ) )
                        pins.emplace_back( pin, &path );
                    else if( symbol && pin->IsPower() ) // PWR_FLAG has a pin that names nothing
                        power[valueOf( symbol, path )]++;

                    break;
                }

                case SCH_LABEL_T:
                case SCH_GLOBAL_LABEL_T:
                case SCH_HIER_LABEL_T:
                case SCH_SHEET_PIN_T:
                {
                    const SCH_LABEL_BASE* label = static_cast<const SCH_LABEL_BASE*>( item );

                    labels.push_back( labelKind( label ) + wxS( " " ) + labelText( label, path ) + labelShape( label )
                                      + wxS( " on " ) + sheetName( path ) );
                    break;
                }

                default: break;
                }
            }
        }

        std::sort( pins.begin(), pins.end(),
                   []( const auto& a, const auto& b )
                   {
                       return StrNumCmp( pinName( a.first, *a.second ), pinName( b.first, *b.second ) ) < 0;
                   } );

        std::vector<wxString> pinTexts;
        wxString              lastName;
        const SCH_ITEM*       lastSymbol = nullptr;

        for( const auto& [pin, path] : pins )
        {
            const SCH_SYMBOL* symbol = static_cast<const SCH_SYMBOL*>( pin->GetParentSymbol() );
            wxString          text = pinName( pin, *path );

            // Units may share a pin
            if( text == lastName )
                continue;

            lastName = text;

            if( aBlock )
            {
                if( pin->GetShownName() != wxS( "~" ) && !pin->GetShownName().IsEmpty()
                    && pin->GetShownName() != pin->GetShownNumber() )
                {
                    text << ' ' << Data( UnescapeString( pin->GetShownName() ) );
                }

                if( pin->GetType() != ELECTRICAL_PINTYPE::PT_PASSIVE )
                    text << ' ' << pin->GetCanonicalElectricalTypeName();

                if( symbol != lastSymbol )
                    text << wxS( " (" ) << valueOf( symbol, *path ) << wxS( ")" );
            }

            lastSymbol = symbol;
            pinTexts.push_back( text );
        }

        aText << ( isBus ? wxS( "\nbus " ) : wxS( "\nnet " ) ) << netName( aNet );

        if( !netclass.IsEmpty() )
            aText << wxS( " (class " ) << Data( netclass ) << wxS( ")" );

        if( isBus )
        {
            std::vector<wxString> members;

            for( const wxString& signal : signals )
                members.push_back( netName( signal ) );

            SortNatural( members );
            aText << wxS( ": " ) << Count( members.size(), wxS( "member" ) ) << wxS( ": " )
                  << Join( members, m_full ? 500 : 16 );
        }

        // The same labels in every channel of a repeated sheet, say, are worth one mention
        SortNatural( labels );
        labels.erase( std::unique( labels.begin(), labels.end() ), labels.end() );
        SortNatural( sheets );

        if( !aBlock )
        {
            if( !isBus )
                aText << wxS( ": " ) << Join( pinTexts, 6 );

            return;
        }

        const wxString partner = PairPartner( aNet );

        if( !partner.IsEmpty() && m_query.HasNet( partner ) )
            aText << wxS( ", differential pair with " ) << netName( partner );

        if( !isBus )
        {
            aText << wxS( "\n  " ) << Count( pinTexts.size(), wxS( "pin" ) );

            if( !pinTexts.empty() )
                aText << wxS( ": " ) << Join( pinTexts, m_full ? 500 : 16 );
        }

        for( const auto& [symbol, count] : power )
            labels.push_back( Count( count, wxS( "power symbol" ) ) + wxS( " " ) + symbol );

        if( !labels.empty() )
            aText << wxS( "\n  named by: " ) << Join( labels, m_full ? 200 : 6 );

        aText << ( sheets.size() == 1 ? wxS( "\n  on sheet " ) : wxS( "\n  on sheets " ) )
              << Join( sheets, m_full ? 200 : 8 );
    }

    SCH_EDIT_FRAME*                    m_frame;
    SCHEMATIC&                         m_schematic;
    const SCH_SHEET_PATH               m_sheet;
    const wxString                     m_variant; ///< The one shown, empty for the default
    SCH_CONNECTIVITY::NAVIGATION_QUERY m_query;
    bool                               m_netsKnown;
    IDE_DETAIL                         m_detail;
    bool                               m_full;

    std::vector<const SCH_SYMBOL*>     m_parts;
    std::vector<const SCH_PIN*>        m_pins;
    std::vector<const SCH_ITEM*>       m_wires; ///< Buses, junctions and entries too
    std::vector<const SCH_LABEL_BASE*> m_labels;
    std::vector<const SCH_SHEET*>      m_sheets;
    std::vector<const SCH_ITEM*>       m_others;
    size_t                             m_power = 0; ///< Selected power symbols

    std::set<wxString>         m_highlighted;
    std::map<wxString, size_t> m_selectedNets; ///< Of items other than parts, with the number of wires
};

} // namespace


SCH_IDE_TOOL::SCH_IDE_TOOL() :
        IDE_TOOL( "eeschema.Agent" )
{
}


bool SCH_IDE_TOOL::Init()
{
    CONDITIONAL_MENU& menu = m_toolMgr->GetTool<SCH_SELECTION_TOOL>()->GetToolMenu().GetMenu();

    menu.AddItem( sendSelection, SELECTION_CONDITIONS::NotEmpty, 1000 );

    return IDE_TOOL::Init();
}


SCH_EDIT_FRAME* SCH_IDE_TOOL::frame() const
{
    return getEditFrame<SCH_EDIT_FRAME>();
}


wxString SCH_IDE_TOOL::IdeDocumentPath()
{
    const SCH_SCREEN* screen = frame()->GetCurrentSheet().LastScreen();

    return screen ? frame()->Prj().AbsolutePath( screen->GetFileName() ) : wxString();
}


bool SCH_IDE_TOOL::IsDocument( const kiapi::common::types::DocumentSpecifier& aDocument )
{
    return !frame()->IsClosing() && aDocument.type() == kiapi::common::types::DocumentType::DOCTYPE_SCHEMATIC
           && wxString::FromUTF8( aDocument.project().path() ) == frame()->Prj().GetProjectPath()
           && wxString::FromUTF8( aDocument.project().name() ) == frame()->Prj().GetProjectName();
}


/// False when the sheet was changed after its connectivity was published, which then gives no nets for its items
static bool isPublished( const SCHEMATIC& aSchematic, const SCH_SCREEN& aScreen )
{
    const auto& revisions = aSchematic.Connectivity().Published().Auxiliary().ScreenRevisions();
    const auto  revision = revisions.find( aScreen.ConnectivityId() );

    return revision != revisions.end() && revision->second == aScreen.ConnectivityRevision();
}


bool SCH_IDE_TOOL::updateConnectivity()
{
    // The old connection graph keeps what it knew
    if( !ADVANCED_CFG::GetCfg().m_ConnectivityEngine )
        return true;

    if( frame()->Schematic().IsConnectivityCurrent() )
        return true;

    // An edit that moves no connection, such as placing a field, or the undo of one, leaves this to whoever
    // needs the nets next. Not while a tool has half of an edit on the sheet, though. This one is the current
    // tool while it sends the selection, whatever tool is at work below it.
    const bool idle = m_toolMgr->GetCurrentTool() == this ? frame()->ToolStackIsEmpty()
                                                          : frame()->CanAcceptApiCommands();

    return idle && frame()->RecalculateConnections( nullptr, NO_CLEANUP )
           && frame()->Schematic().IsConnectivityCurrent();
}


IDE_DESCRIPTION SCH_IDE_TOOL::IdeDescribe( IDE_DETAIL aDetail )
{
    const SCH_SELECTION& selection = m_toolMgr->GetTool<SCH_SELECTION_TOOL>()->GetSelection();

    if( selection.Empty() && HighlightedNets().empty() )
        return {};

    DESCRIBER describer( frame(), aDetail, updateConnectivity() );

    return describer.Describe( selection, HighlightedNets(), HighlightedNetChain(),
                               aDetail == IDE_DETAIL::BRIEF ? std::nullopt : subjectArea( false ) );
}


std::vector<wxString> SCH_IDE_TOOL::HighlightedNets()
{
    const wxString& chainName = frame()->GetHighlightedNetChain();

    if( !chainName.IsEmpty() )
    {
        if( const SCH_NETCHAIN* chain = frame()->Schematic().NetChains().GetNetChainByName( chainName ) )
            return { chain->GetNets().begin(), chain->GetNets().end() };
    }

    if( frame()->GetHighlightedConnection().IsEmpty() )
        return {};

    return { frame()->GetHighlightedConnection() };
}


wxString SCH_IDE_TOOL::HighlightedNetChain()
{
    return frame()->GetHighlightedNetChain();
}


size_t SCH_IDE_TOOL::fingerprint()
{
    const SCH_SHEET_PATH& sheet = frame()->GetCurrentSheet();
    size_t                hash = hash_val( frame()->GetHighlightedConnection(), frame()->GetHighlightedNetChain(),
                                           sheet.GetCurrentHash(), frame()->GetUndoCommandCount(),
                                           frame()->Schematic().GetCurrentVariant() );

    if( const SCH_SCREEN* screen = sheet.LastScreen() )
    {
        hash_combine( hash, screen->ConnectivityRevision() );

        // Described without its nets while a tool was at work, it is worth another description after that
        hash_combine( hash, !isPublished( frame()->Schematic(), *screen ) && !frame()->CanAcceptApiCommands() );
    }

    for( const EDA_ITEM* item : m_toolMgr->GetTool<SCH_SELECTION_TOOL>()->GetSelection() )
        hash_combine( hash, item );

    return hash;
}


bool SCH_IDE_TOOL::isMoving()
{
    const SCH_SELECTION& selection = m_toolMgr->GetTool<SCH_SELECTION_TOOL>()->GetSelection();

    return !selection.Empty() && selection.Front()->IsMoving();
}


std::optional<BOX2I> SCH_IDE_TOOL::subjectArea( bool aWithHighlights )
{
    const SCH_SELECTION& selection = m_toolMgr->GetTool<SCH_SELECTION_TOOL>()->GetSelection();
    BOX2I                area;

    for( const EDA_ITEM* item : selection )
    {
        if( item->IsSCH_ITEM() )
            area.Merge( item->GetBoundingBox() );
    }

    if( !aWithHighlights && !selection.Empty() )
        return area.IsValid() ? std::optional( area ) : std::nullopt;

    const SCH_CONNECTIVITY::NAVIGATION_QUERY query( frame()->Schematic() );

    for( const wxString& net : HighlightedNets() )
    {
        for( const auto& [path, items] : query.NetItems( net, false ) )
        {
            if( path != frame()->GetCurrentSheet() )
                continue;

            for( const SCH_ITEM* item : items )
                area.Merge( item->GetBoundingBox() );
        }
    }

    return area.IsValid() ? std::optional( area ) : std::nullopt;
}


std::optional<BOX2I> SCH_IDE_TOOL::ItemsArea( const std::vector<KIID>& aItems )
{
    BOX2I area;

    for( const KIID& id : aItems )
    {
        // Only the sheet that is open has its items in the view
        const SCH_ITEM* item = frame()->GetCurrentSheet().ResolveItem( id );

        if( !item )
            return std::nullopt;

        area.Merge( item->GetBoundingBox() );
    }

    return area;
}


BOX2I SCH_IDE_TOOL::DocumentArea()
{
    const VECTOR2I page = frame()->GetScreen()->GetPageSettings().GetSizeIU( schIUScale.IU_PER_MILS );

    return BOX2I( VECTOR2I( 0, 0 ), page );
}


std::unique_ptr<KIGFX::PAINTER> SCH_IDE_TOOL::createPainter( KIGFX::GAL* aGal )
{
    auto painter = std::make_unique<KIGFX::SCH_PAINTER>( aGal );

    painter->SetSchematic( &frame()->Schematic() );
    *painter->GetSettings() = *static_cast<SCH_RENDER_SETTINGS*>( getView()->GetPainter()->GetSettings() );
    return painter;
}


std::vector<IDE_DIAGNOSTICS> SCH_IDE_TOOL::IdeDiagnostics( const std::function<bool( const wxString& )>& aWanted,
                                                           size_t aLimit )
{
    SCHEMATIC&                   schematic = frame()->Schematic();
    const SCH_SHEET_LIST         sheets = schematic.Hierarchy();
    const SCH_RC_ITEM_RESOLVER   resolver( sheets );
    std::vector<IDE_DIAGNOSTICS> result;
    std::set<const SCH_SCREEN*>  seen;

    auto sheetName = [&]( const SCH_SHEET_PATH& aPath ) -> wxString
    {
        // A violation keeps the path, but not the sheets on it, which the user may have deleted since
        const std::optional<SCH_SHEET_PATH> path = sheets.GetSheetPathByKIIDPath( aPath.PathRef() );

        return path ? Data( path->PathHumanReadable( true ) ) : wxString( wxS( "that is deleted" ) );
    };

    for( const SCH_SHEET_PATH& sheet : sheets )
    {
        const SCH_SCREEN* screen = sheet.LastScreen();

        // Several sheets may show one file, which holds the markers of all of them
        if( !screen || !seen.insert( screen ).second )
            continue;

        const wxString filePath = frame()->Prj().AbsolutePath( screen->GetFileName() );

        if( !aWanted( filePath ) )
            continue;

        std::vector<const MARKER_BASE*> markers;

        for( const SCH_ITEM* item : screen->Items().OfType( SCH_MARKER_T ) )
            markers.push_back( static_cast<const SCH_MARKER*>( item ) );

        const size_t    omitted = keepMostSevere( markers, aLimit );
        IDE_DIAGNOSTICS file{ filePath, wxS( "ERC" ), schematic.GetErcState(), {}, omitted };

        std::vector<wxString> uses;

        for( const SCH_SHEET_PATH& use : sheets )
        {
            if( use.LastScreen() == screen )
                uses.push_back( sheetName( use ) );
        }

        for( const MARKER_BASE* marker : markers )
        {
            const std::shared_ptr<ERC_ITEM> violation = std::static_pointer_cast<ERC_ITEM>( marker->GetRCItem() );
            wxString                        place = wxS( " on sheet " );

            // As ERC_REPORT has it
            if( violation->MainItemHasSheetPath() )
                place << sheetName( violation->GetMainItemSheetPath() );
            else if( violation->IsSheetSpecific() )
                place << sheetName( violation->GetSpecificSheetPath() );
            else if( uses.size() == 1 )
                place << uses[0];
            else
                place = wxS( " on every one of the sheets " ) + Join( uses, 8 );

            if( violation->AuxItemHasSheetPath() && violation->MainItemHasSheetPath()
                && violation->GetAuxItemSheetPath().PathRef() != violation->GetMainItemSheetPath().PathRef() )
            {
                place << wxS( ", its second item on sheet " ) << sheetName( violation->GetAuxItemSheetPath() );
            }

            place << wxS( " at " ) << position( marker->GetPos() ) << wxS( " mm" );
            file.entries.push_back( describeViolation( *violation, marker->GetSeverity(), place, resolver ) );
        }

        result.push_back( std::move( file ) );
    }

    return result;
}
