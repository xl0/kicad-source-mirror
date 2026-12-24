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

#ifndef KICAD_API_ITEM_DIFF_H
#define KICAD_API_ITEM_DIFF_H

#include <memory>
#include <string>
#include <vector>

#include <google/protobuf/any.pb.h>

#include <api/common/commands/editor_commands.pb.h>

/*
 * Items of a document as the API packs them, compared as data: whether somebody has changed one since a client read it.
 */

namespace kiapi::common
{

/// @return the message in it, nullptr if its type is unknown or it cannot be read
std::unique_ptr<google::protobuf::Message> UnpackAny( const google::protobuf::Any& aMessage );

/// @return the ID of a packed item, empty if it has none
std::string ItemId( const google::protobuf::Message& aItem );

/// @return what to call a packed item in a message to a person, such as "Symbol R1"
std::string DescribeItem( const google::protobuf::Message& aItem );

/// @return true for an item that KiCad makes anew by itself, with another ID: a teardrop
bool IsRemadeByItself( const google::protobuf::Message& aItem );

/**
 * Compare two states of an item.
 *
 * What KiCad makes itself doesn't count, as it differs without an edit: the fills of zones, computed texts, the parent, and in
 * the library definition of a symbol and the shapes of a custom pad the IDs, which are new at each load.  Nor does the order of what has an ID or a name.
 *
 * @return the differences, those of the item itself before those of its parts; empty if it is unchanged
 */
std::vector<commands::FieldChange> DiffItems( const google::protobuf::Message& aAsRead, const google::protobuf::Message& aNow );

} // namespace kiapi::common

#endif // KICAD_API_ITEM_DIFF_H
