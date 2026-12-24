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
#include <vector>

#include <string_utils.h>


/// Control and format characters, among them those that change the direction of text or cannot be seen
static bool isInvisible( wxUint32 aChar )
{
    return aChar < 0x20 || ( aChar >= 0x7F && aChar < 0xA0 ) || aChar == 0xAD || aChar == 0x61C
           // Joiners, fillers and variation selectors, some of which count as letters
           || aChar == 0x34F || aChar == 0x115F || aChar == 0x1160 || ( aChar >= 0x17B4 && aChar <= 0x17B5 )
           || ( aChar >= 0x180B && aChar <= 0x180F ) || aChar == 0x2800 || aChar == 0x3164
           || ( aChar >= 0xFE00 && aChar <= 0xFE0F ) || aChar == 0xFFA0
           || ( aChar >= 0x200B && aChar <= 0x200F ) || ( aChar >= 0x2028 && aChar <= 0x202E )
           || ( aChar >= 0x2060 && aChar <= 0x206F ) || aChar == 0xFEFF || ( aChar >= 0xFFF0 && aChar <= 0xFFFB )
           || aChar >= 0xE0000;
}


/// Characters of names, numbers and units in the scripts that put spaces between words
static bool isPlain( wxUint32 aChar )
{
    if( aChar <= 0x20 || aChar == ',' || aChar == ';' || aChar == '"' || aChar == '`' )
        return false;

    // Latin and Greek, and the ohm sign
    return aChar < 0x7F || ( aChar > 0xA0 && aChar < 0x400 ) || aChar == 0x2126;
}


/// Replace each < that may open a tag, whoever reads it, by ‹
static wxString withoutTags( const wxString& aText )
{
    std::vector<wxUniChar> chars( aText.begin(), aText.end() );

    // What follows the text is not known, nor whether it is by the same author
    bool opens = true;

    for( auto it = chars.rbegin(); it != chars.rend(); ++it )
    {
        const wxUint32 c = it->GetValue();

        if( c == ' ' )
            continue;

        // Full-width and small forms too
        if( opens && ( c == '<' || c == 0xFF1C || c == 0xFE64 ) )
            *it = wxUniChar( 0x2039 );

        // Not the digits of D<0>. Letters of other scripts can look like ours.
        opens = ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || c == '/' || c == '!' || c == '?' || c == '|'
                || c >= 0x80;
    }

    wxString text;

    for( wxUniChar c : chars )
        text << c;

    return text;
}


wxString IDE_TEXT::DataUnquoted( const wxString& aText, size_t aLimit )
{
    wxString text;
    size_t   length = 0;
    bool     cut = false;

    for( wxUniChar c : aText )
    {
        if( length == aLimit )
        {
            cut = true;
            break;
        }

        if( isInvisible( c.GetValue() ) )
        {
            // One space for a line break of two characters
            if( text.EndsWith( wxS( " " ) ) )
                continue;

            c = ' ';
        }

        text << c;
        ++length;
    }

    text = withoutTags( text );

    if( cut )
        text << wxS( "..." );

    return text;
}


wxString IDE_TEXT::Data( const wxString& aText, size_t aLimit )
{
    wxString text = DataUnquoted( aText, aLimit );

    if( !text.IsEmpty()
        && std::all_of( text.begin(), text.end(),
                        []( wxUniChar aChar )
                        {
                            return isPlain( aChar.GetValue() );
                        } ) )
    {
        return text;
    }

    text.Replace( wxS( "\"" ), wxS( "'" ) );
    return wxS( "\"" ) + text + wxS( "\"" );
}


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
        wxString text = Data( pin.number );

        if( !pin.name.IsEmpty() && pin.name != pin.number && pin.name != wxS( "~" ) && pin.name != pin.net )
            text << ' ' << Data( pin.name );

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
        nets.push_back( ( net.IsEmpty() ? wxString( wxS( "not connected" ) ) : Data( net ) ) + wxS( ": " )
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
