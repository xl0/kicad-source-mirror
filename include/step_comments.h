/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef STEP_COMMENTS_H
#define STEP_COMMENTS_H

#include <cctype>
#include <istream>


/**
 * Move a stream to the first line which is neither blank nor part of a comment, as both may come
 * before the "ISO-10303-21;" tag of a STEP file.
 *
 * Blanks at the start of that line are kept: the format of IGES files depends on the column.
 */
inline void SkipStepComments( std::istream& aStream )
{
    std::streampos start = aStream.tellg();
    char           c;

    while( aStream.get( c ) )
    {
        if( c == '/' && aStream.peek() == '*' )
        {
            aStream.get();

            char prev = 0;

            while( aStream.get( c ) && !( prev == '*' && c == '/' ) )
                prev = c;

            // The tag may follow on the same line
            aStream >> std::ws;
            start = aStream.tellg();
        }
        else if( c == '\n' )
        {
            start = aStream.tellg();
        }
        else if( !std::isspace( static_cast<unsigned char>( c ) ) )
        {
            break;
        }
    }

    aStream.clear();
    aStream.seekg( start );
}

#endif // STEP_COMMENTS_H
