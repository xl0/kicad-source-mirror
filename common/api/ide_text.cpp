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

#include <api/ide_text.h>

#include <algorithm>
#include <map>

#include <string_utils.h>


wxString IDE_TEXT::Mm( double aMm )
{
    // The C locale: commas would read as separators
    wxString text = wxString::FromCDouble( aMm, 3 );

    while( text.EndsWith( wxS( "0" ) ) )
        text.RemoveLast();

    if( text.EndsWith( wxS( "." ) ) )
        text.RemoveLast();

    return text == wxS( "-0" ) ? wxString( wxS( "0" ) ) : text;
}


wxString IDE_TEXT::Position( double aXMm, double aYMm )
{
    return wxS( "(" ) + Mm( aXMm ) + wxS( ", " ) + Mm( aYMm ) + wxS( ")" );
}


wxString IDE_TEXT::Count( size_t aCount, const wxString& aSingular )
{
    wxString text = wxString::Format( wxS( "%zu %s" ), aCount, aSingular );

    if( aCount != 1 )
        text += wxS( "s" );

    return text;
}


wxString IDE_TEXT::CountOf( size_t aCount, size_t aTotal, const wxString& aSingular )
{
    if( aTotal == 1 )
        return wxS( "the only " ) + aSingular;

    if( aCount == aTotal )
        return wxS( "all " ) + Count( aTotal, aSingular );

    return wxString::Format( wxS( "%zu of the %s" ), aCount, Count( aTotal, aSingular ) );
}


wxString IDE_TEXT::Join( const std::vector<wxString>& aItems, size_t aLimit, const wxString& aSeparator )
{
    wxString text;

    for( size_t i = 0; i < std::min( aItems.size(), aLimit ); ++i )
    {
        if( i > 0 )
            text += aSeparator;

        text += aItems[i];
    }

    if( aItems.size() > aLimit )
        text << aSeparator << wxString::Format( wxS( "... %zu more" ), aItems.size() - aLimit );

    return text;
}


wxString IDE_TEXT::PinsByNet( const std::vector<PIN>& aPins, size_t aLimit, const wxString& aSeparator )
{
    std::vector<wxString>                     order;
    std::map<wxString, std::vector<wxString>> pins;

    for( const PIN& pin : aPins )
    {
        auto [it, added] = pins.try_emplace( pin.net );

        if( added )
            order.push_back( pin.net );

        // Names repeat the number on parts without pin names
        wxString text = pin.number;

        if( !pin.name.IsEmpty() && pin.name != pin.number && pin.name != wxS( "~" ) && pin.name != pin.net )
            text << ' ' << pin.name;

        // A pad may be made of several with one number
        if( std::find( it->second.begin(), it->second.end(), text ) == it->second.end() )
            it->second.push_back( text );
    }

    // What is not connected matters least
    std::stable_partition( order.begin(), order.end(),
                           []( const wxString& aNet )
                           {
                               return !aNet.IsEmpty();
                           } );

    std::vector<wxString> nets;

    for( const wxString& net : order )
    {
        nets.push_back( ( net.IsEmpty() ? wxString( wxS( "not connected" ) ) : net ) + wxS( ": " )
                        + Join( pins[net], aLimit ) );
    }

    wxString text = Join( nets, aLimit, aSeparator );

    if( nets.size() > aLimit )
        text += wxS( " nets" );

    return text;
}


wxString IDE_TEXT::PairPartner( const wxString& aNet )
{
    size_t pos = aNet.length();

    // D_P1 pairs with D_N1
    while( pos > 0 && ( wxIsdigit( aNet[pos - 1] ) || aNet[pos - 1] == '_' ) )
        --pos;

    if( pos == 0 )
        return wxEmptyString;

    wxString partner = aNet;

    switch( static_cast<wxChar>( aNet[pos - 1] ) )
    {
    case '+': partner[pos - 1] = '-'; return partner;
    case '-': partner[pos - 1] = '+'; return partner;
    case 'P': partner[pos - 1] = 'N'; return partner;
    case 'N': partner[pos - 1] = 'P'; return partner;
    default:  return wxEmptyString;
    }
}


void IDE_TEXT::SortNatural( std::vector<wxString>& aItems )
{
    std::sort( aItems.begin(), aItems.end(),
               []( const wxString& a, const wxString& b )
               {
                   return StrNumCmp( a, b ) < 0;
               } );
}
