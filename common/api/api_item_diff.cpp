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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <api/api_item_diff.h>

#include <algorithm>
#include <map>
#include <set>
#include <string_view>

#include <fmt/format.h>
#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>

#include <api/board/board_types.pb.h>
#include <api/common/types/base_types.pb.h>

using google::protobuf::Any;
using google::protobuf::Descriptor;
using google::protobuf::DescriptorPool;
using google::protobuf::FieldDescriptor;
using google::protobuf::Message;
using google::protobuf::MessageFactory;
using google::protobuf::Reflection;


namespace kiapi::common
{

namespace
{

struct VALUE
{
    std::string label;  ///< Its field, for a person
    std::string text;
};


/// An item taken apart.  The keys are paths of field names, with elements of lists by their ID, name or position.
struct CONTENT
{
    std::map<std::string, VALUE> values;
    std::map<std::string, VALUE> elements;     ///< Of lists; the text says what it is
};


std::string mm( int64_t aNm )
{
    return fmt::format( "{}", aNm / 1e6 );
}


std::string number( double aValue )
{
    return fmt::format( "{:.9g}", aValue == 0 ? 0.0 : aValue );   // No -0
}


const Message* messageIn( const Message& aMessage, const std::string& aField )
{
    const FieldDescriptor* field = aMessage.GetDescriptor()->FindFieldByName( aField );

    if( !field || field->is_repeated() || field->cpp_type() != FieldDescriptor::CPPTYPE_MESSAGE
        || !aMessage.GetReflection()->HasField( aMessage, field ) )
    {
        return nullptr;
    }

    return &aMessage.GetReflection()->GetMessage( aMessage, field );
}


std::string stringIn( const Message& aMessage, const std::string& aField )
{
    const FieldDescriptor* field = aMessage.GetDescriptor()->FindFieldByName( aField );

    if( !field || field->is_repeated() || field->type() != FieldDescriptor::TYPE_STRING )
        return {};

    return aMessage.GetReflection()->GetString( aMessage, field );
}


/// Texts are messages within messages
std::string textIn( const Message& aMessage )
{
    if( std::string text = stringIn( aMessage, "text" ); !text.empty() )
        return text;

    for( const char* field : { "text", "textbox" } )
    {
        if( const Message* inner = messageIn( aMessage, field ) )
            return textIn( *inner );
    }

    return {};
}


std::string nameOf( const Message& aItem )
{
    for( const char* field : { "reference_field", "name_field" } )
    {
        if( const Message* inner = messageIn( aItem, field ) )
            return textIn( *inner );
    }

    for( const char* field : { "number", "name", "key" } )
    {
        if( std::string name = stringIn( aItem, field ); !name.empty() )
            return name;
    }

    return {};
}


std::string kindOf( const Message& aItem )
{
    std::string kind( aItem.GetDescriptor()->name() );

    for( const std::string part : { "Schematic", "Board", "Instance" } )
    {
        if( size_t pos = kind.find( part ); pos != std::string::npos && kind.size() > part.size() )
            kind.erase( pos, part.size() );
    }

    return kind;
}


/// @return the nearest position from aPos on, or before it, where text can be cut without breaking a character
size_t cut( const std::string& aText, size_t aPos )
{
    aPos = std::min( aPos, aText.size() );

    while( aPos > 0 && aPos < aText.size() && ( aText[aPos] & 0xC0 ) == 0x80 )
        --aPos;

    return aPos;
}


/// Shorten long texts to the part from where they differ
void shorten( std::string& aFirst, std::string& aSecond )
{
    constexpr size_t LENGTH = 80;
    constexpr size_t BEFORE = 20;

    if( std::max( aFirst.size(), aSecond.size() ) <= LENGTH )
        return;

    const size_t same = std::ranges::mismatch( aFirst, aSecond ).in1 - aFirst.begin();
    const size_t from = same > BEFORE ? same - BEFORE : 0;

    for( std::string* text : { &aFirst, &aSecond } )
    {
        const size_t begin = cut( *text, from );
        const size_t end = cut( *text, begin + LENGTH );
        std::string  part = text->substr( begin, end - begin );

        if( begin > 0 && !part.empty() )
            part = "..." + part;

        if( end < text->size() )
            part += "...";

        *text = part;
    }
}


/// What an element of a list is about, which may be wrapped together with what only the list knows about it
std::unique_ptr<Message> wrappedItem( const Message& aElement )
{
    const Any* any = dynamic_cast<const Any*>( messageIn( aElement, "item" ) );

    return any ? UnpackAny( *any ) : nullptr;
}


/// What KiCad makes itself, or what is not of the item
bool isIgnored( const Message& aMessage, const FieldDescriptor* aField, const FieldDescriptor* aVia, bool aInDefinition )
{
    static const std::set<std::string> fields = {
        "kiapi.common.types.SheetPath.path_human_readable",
        "kiapi.board.types.Zone.filled",
        "kiapi.board.types.Zone.filled_polygons",
        "kiapi.board.types.Via.zone_layer_overrides",   // The zone filler's
        "kiapi.board.types.Pad.zone_layer_overrides",
        "kiapi.board.types.TuningPattern.state",
        "kiapi.board.types.DrillChart.row_shapes",
        "kiapi.board.types.DrillChart.row_keys",
        "kiapi.board.types.StackupTable.row_keys"
    };

    static const std::set<std::pair<std::string, std::string>> fieldsVia = {
        { "kiapi.board.types.Dimension.text", "text" },
        { "kiapi.board.types.DrillChart.table", "cells" },
        { "kiapi.board.types.DrillChart.table", "row_heights" },
        { "kiapi.board.types.StackupTable.table", "cells" },
        { "kiapi.board.types.StackupTable.table", "row_heights" }
    };

    const std::string name( aField->name() );

    if( aField->cpp_type() == FieldDescriptor::CPPTYPE_MESSAGE && aField->message_type() == types::KIID::descriptor()
        && ( name == "parent" || ( aInDefinition && name == "id" ) ) )
    {
        return true;
    }

    return fields.contains( std::string( aField->full_name() ) )
           || ( aVia && fieldsVia.contains( { std::string( aVia->full_name() ), name } ) );
}


/// @param aIndex is the position in a list, or -1
std::string scalarText( const Message& aMessage, const FieldDescriptor* aField, int aIndex )
{
    const Reflection* reflection = aMessage.GetReflection();
    const bool        single = aIndex < 0;

    switch( aField->cpp_type() )
    {
    case FieldDescriptor::CPPTYPE_INT32:
        return fmt::format( "{}", single ? reflection->GetInt32( aMessage, aField )
                                         : reflection->GetRepeatedInt32( aMessage, aField, aIndex ) );

    case FieldDescriptor::CPPTYPE_INT64:
        return fmt::format( "{}", single ? reflection->GetInt64( aMessage, aField )
                                         : reflection->GetRepeatedInt64( aMessage, aField, aIndex ) );

    case FieldDescriptor::CPPTYPE_UINT32:
        return fmt::format( "{}", single ? reflection->GetUInt32( aMessage, aField )
                                         : reflection->GetRepeatedUInt32( aMessage, aField, aIndex ) );

    case FieldDescriptor::CPPTYPE_UINT64:
        return fmt::format( "{}", single ? reflection->GetUInt64( aMessage, aField )
                                         : reflection->GetRepeatedUInt64( aMessage, aField, aIndex ) );

    case FieldDescriptor::CPPTYPE_DOUBLE:
        return number( single ? reflection->GetDouble( aMessage, aField )
                              : reflection->GetRepeatedDouble( aMessage, aField, aIndex ) );

    case FieldDescriptor::CPPTYPE_FLOAT:
        return number( single ? reflection->GetFloat( aMessage, aField )
                              : reflection->GetRepeatedFloat( aMessage, aField, aIndex ) );

    case FieldDescriptor::CPPTYPE_BOOL:
        return ( single ? reflection->GetBool( aMessage, aField )
                        : reflection->GetRepeatedBool( aMessage, aField, aIndex ) ) ? "true" : "false";

    case FieldDescriptor::CPPTYPE_ENUM:
        return std::string( ( single ? reflection->GetEnum( aMessage, aField )
                                     : reflection->GetRepeatedEnum( aMessage, aField, aIndex ) )->name() );

    case FieldDescriptor::CPPTYPE_STRING:
    {
        const std::string text = single ? reflection->GetString( aMessage, aField )
                                        : reflection->GetRepeatedString( aMessage, aField, aIndex );

        if( aField->type() == FieldDescriptor::TYPE_BYTES )
            return fmt::format( "{} bytes, hash {:x}", text.size(), std::hash<std::string>()( text ) );

        return text.empty() ? "\"\"" : text;
    }

    case FieldDescriptor::CPPTYPE_MESSAGE:
        break;
    }

    return {};
}


/// @return the text of a message that is shown as one value, std::nullopt if it is to be taken apart
std::optional<std::string> valueText( const Message& aMessage )
{
    if( const auto* id = dynamic_cast<const types::KIID*>( &aMessage ) )
        return id->value();

    if( const auto* vector = dynamic_cast<const types::Vector2*>( &aMessage ) )
        return fmt::format( "{}, {} mm", mm( vector->x_nm() ), mm( vector->y_nm() ) );

    if( const auto* distance = dynamic_cast<const types::Distance*>( &aMessage ) )
        return fmt::format( "{} mm", mm( distance->value_nm() ) );

    if( const auto* angle = dynamic_cast<const types::Angle*>( &aMessage ) )
        return fmt::format( "{} degrees", number( angle->value_degrees() ) );

    if( const auto* lib = dynamic_cast<const types::LibraryIdentifier*>( &aMessage ) )
        return fmt::format( "{}:{}", lib->library_nickname(), lib->entry_name() );

    if( const auto* path = dynamic_cast<const types::SheetPath*>( &aMessage ) )
    {
        std::string text;

        for( const types::KIID& id : path->path() )
            text += "/" + id.value();

        return text;
    }

    return std::nullopt;
}


void addList( CONTENT& aContent, const Message& aMessage, const FieldDescriptor* aField, const std::string& aKey,
              const std::string& aLabel, bool aInDefinition );


/**
 * @param aVia is the field that holds the message, nullptr for the item itself
 * @param aInDefinition is true for what belongs to the library definition of a symbol
 */
void add( CONTENT& aContent, const Message& aMessage, const std::string& aKey, const std::string& aLabel,
          const FieldDescriptor* aVia, bool aInDefinition )
{
    if( const Any* any = dynamic_cast<const Any*>( &aMessage ) )
    {
        if( std::unique_ptr<Message> inner = UnpackAny( *any ) )
            add( aContent, *inner, aKey, aLabel, aVia, aInDefinition );
        else
            aContent.values[aKey] = { aLabel, fmt::format( "{} {:x}", any->type_url(),
                                                           std::hash<std::string>()( any->value() ) ) };

        return;
    }

    if( std::optional<std::string> text = valueText( aMessage ) )
    {
        aContent.values[aKey] = { aLabel, *text };
        return;
    }

    aInDefinition |= aMessage.GetDescriptor()->full_name() == "kiapi.schematic.types.SchematicSymbol";

    std::vector<const FieldDescriptor*> fields;
    aMessage.GetReflection()->ListFields( aMessage, &fields );

    // One that is there but has nothing in it isn't the same as none
    if( fields.empty() && aVia )
        aContent.values[aKey] = { aLabel, "set" };

    for( const FieldDescriptor* field : fields )
    {
        if( isIgnored( aMessage, field, aVia, aInDefinition ) )
            continue;

        const std::string name( field->name() );
        const std::string key = aKey.empty() ? name : aKey + "." + name;
        std::string       label = aLabel.empty() ? name : aLabel + "." + name;

        // For a person a text within a text is one
        if( name == "text" && ( aLabel == "text" || aLabel.ends_with( ".text" ) ) )
            label = aLabel;

        if( field->is_repeated() )
        {
            // The shapes of a custom pad get new IDs at each load, too
            addList( aContent, aMessage, field, key, label,
                     aInDefinition || field->full_name() == "kiapi.board.types.PadStackLayer.custom_shapes" );
        }
        else if( field->cpp_type() == FieldDescriptor::CPPTYPE_MESSAGE )
        {
            const Message& inner = aMessage.GetReflection()->GetMessage( aMessage, field );

            // For a person the wrapped item and its wrapping are one
            const bool wrapped = name == "item" && field->message_type() == Any::descriptor();

            add( aContent, inner, key, wrapped ? aLabel : label, field, aInDefinition );
        }
        else
        {
            aContent.values[key] = { label, scalarText( aMessage, field, -1 ) };
        }
    }
}


void addList( CONTENT& aContent, const Message& aMessage, const FieldDescriptor* aField, const std::string& aKey,
              const std::string& aLabel, bool aInDefinition )
{
    const Reflection* reflection = aMessage.GetReflection();
    const int         size = reflection->FieldSize( aMessage, aField );

    if( aField->cpp_type() != FieldDescriptor::CPPTYPE_MESSAGE )
    {
        std::string text;

        for( int ii = 0; ii < size; ++ii )
            text += ( ii ? ", " : "" ) + scalarText( aMessage, aField, ii );

        aContent.values[aKey] = { aLabel, text };
        return;
    }

    struct ELEMENT
    {
        const Message* message;
        std::string    key;
        std::string    label;
        std::string    description;
        std::string    content;     ///< Only in a definition, to have an order without IDs
    };

    std::vector<std::unique_ptr<Message>> unpacked;
    std::vector<ELEMENT>                  elements;

    for( int ii = 0; ii < size; ++ii )
    {
        const Message* element = &reflection->GetRepeatedMessage( aMessage, aField, ii );

        // References to other items, such as the members of a group
        if( const auto* id = dynamic_cast<const types::KIID*>( element ) )
        {
            aContent.elements[aKey + "[" + id->value() + "]"] = { aLabel + "[" + id->value() + "]", id->value() };
            continue;
        }

        if( const Any* any = dynamic_cast<const Any*>( element ) )
        {
            if( std::unique_ptr<Message> inner = UnpackAny( *any ) )
                element = unpacked.emplace_back( std::move( inner ) ).get();
        }

        std::unique_ptr<Message> wrapped = wrappedItem( *element );
        const Message&           item = wrapped ? *wrapped : *element;
        const std::string        name = aField->is_map()
                                                ? scalarText( *element, element->GetDescriptor()->map_key(), -1 )
                                                : nameOf( item );

        ELEMENT entry{ element, aInDefinition ? "" : ItemId( item ), "", DescribeItem( item ), "" };

        if( !entry.key.empty() || wrapped )
            entry.label = entry.description;
        else
            entry.label = name.empty() ? fmt::format( "{}", ii ) : name;

        if( entry.key.empty() && !name.empty() )
            entry.key = kindOf( item ) + " " + name;
        else if( entry.key.empty() )
            entry.key = wrapped ? kindOf( item ) : fmt::format( "{}", ii );

        if( aInDefinition && wrapped )
        {
            CONTENT content;
            add( content, *element, "", "", nullptr, true );

            for( const auto& [key, value] : content.values )
                entry.content += key + "=" + value.text + "\n";
        }

        elements.push_back( std::move( entry ) );
    }

    std::ranges::stable_sort( elements, {},
                              []( const ELEMENT& aElement )
                              {
                                  return std::tie( aElement.key, aElement.content );
                              } );

    std::map<std::string, int> seen;

    for( const ELEMENT& element : elements )
    {
        const int         count = ++seen[element.key];
        const std::string suffix = count > 1 ? fmt::format( " #{}]", count ) : "]";
        const std::string key = aKey + "[" + element.key + suffix;
        const std::string label = aLabel + "[" + element.label + suffix;

        aContent.elements[key] = { label, element.description };
        add( aContent, *element.message, key, label, aField, aInDefinition );
    }
}

} // namespace


std::unique_ptr<Message> UnpackAny( const Any& aMessage )
{
    std::string typeName;

    if( !Any::ParseAnyTypeUrl( aMessage.type_url(), &typeName ) )
        return nullptr;

    const Descriptor* type = DescriptorPool::generated_pool()->FindMessageTypeByName( typeName );
    const Message*    prototype = type ? MessageFactory::generated_factory()->GetPrototype( type ) : nullptr;

    if( !prototype )
        return nullptr;

    std::unique_ptr<Message> message( prototype->New() );

    if( !aMessage.UnpackTo( message.get() ) )
        return nullptr;

    return message;
}


std::string ItemId( const Message& aItem )
{
    const auto* id = dynamic_cast<const types::KIID*>( messageIn( aItem, "id" ) );

    return id ? id->value() : std::string();
}


bool IsRemadeByItself( const Message& aItem )
{
    const auto* zone = dynamic_cast<const kiapi::board::types::Zone*>( &aItem );

    return zone && zone->type() == kiapi::board::types::ZT_TEARDROP;
}


std::string DescribeItem( const Message& aItem )
{
    std::string name = nameOf( aItem );

    if( name.empty() )
        name = textIn( aItem );

    if( !name.empty() )
    {
        constexpr size_t LENGTH = 40;
        const size_t     end = cut( name, LENGTH );

        return kindOf( aItem ) + " " + name.substr( 0, end ) + ( end < name.size() ? "..." : "" );
    }

    for( const char* field : { "position", "start" } )
    {
        if( const auto* at = dynamic_cast<const types::Vector2*>( messageIn( aItem, field ) ) )
            return fmt::format( "{} at {}", kindOf( aItem ), *valueText( *at ) );
    }

    const std::string id = ItemId( aItem );

    return id.empty() ? kindOf( aItem ) : kindOf( aItem ) + " " + id;
}


std::vector<commands::FieldChange> DiffItems( const Message& aAsRead, const Message& aNow )
{
    std::vector<commands::FieldChange> changes;

    auto report =
            [&]( const std::string& aField, std::string aBefore, std::string aAfter )
            {
                shorten( aBefore, aAfter );

                commands::FieldChange& change = changes.emplace_back();
                change.set_field( aField );
                change.set_as_read( aBefore );
                change.set_now( aAfter );
            };

    // Such as a pin that became a label with the same ID
    if( aAsRead.GetDescriptor() != aNow.GetDescriptor() )
    {
        report( "type", kindOf( aAsRead ), kindOf( aNow ) );
        return changes;
    }

    CONTENT before;
    CONTENT after;
    add( before, aAsRead, "", "", nullptr, false );
    add( after, aNow, "", "", nullptr, false );

    // An element that came or went is one difference, not one for each of its fields
    std::set<std::string> reported;

    auto isReported =
            [&]( const std::string& aKey )
            {
                // What begins with a reported key comes right after it, as no reported key begins with another
                auto next = reported.upper_bound( aKey );
                return next != reported.begin() && aKey.starts_with( *std::prev( next ) );
            };

    // Both maps are sorted, so an element comes before those in it
    auto compareElements =
            [&]( const CONTENT& aIn, const CONTENT& aNotIn, bool aIsBefore )
            {
                for( const auto& [key, element] : aIn.elements )
                {
                    if( aNotIn.elements.contains( key ) || isReported( key ) )
                        continue;

                    reported.insert( key );
                    report( element.label, aIsBefore ? element.text : "", aIsBefore ? "" : element.text );
                }
            };

    compareElements( before, after, true );
    compareElements( after, before, false );

    for( const auto& [key, value] : before.values )
    {
        auto now = after.values.find( key );

        if( isReported( key ) )
            continue;

        if( now == after.values.end() )
            report( value.label, value.text, "" );
        else if( now->second.text != value.text )
            report( value.label, value.text, now->second.text );
    }

    for( const auto& [key, value] : after.values )
    {
        if( !before.values.contains( key ) && !isReported( key ) )
            report( value.label, "", value.text );
    }

    std::ranges::stable_sort( changes, {},
                              []( const commands::FieldChange& aChange )
                              {
                                  return std::ranges::count( aChange.field(), '.' );
                              } );

    return changes;
}

} // namespace kiapi::common
