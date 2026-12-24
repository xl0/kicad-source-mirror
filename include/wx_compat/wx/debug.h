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

/**
 * @file
 * In place of the wxWidgets header of this name, which it includes.
 *
 * wxCHECK2( condition, continue ) skips what is invalid.  wxWidgets 3.4.0 has wrapped the macro in do ... while( 0 ),
 * where `continue` and `break` only leave the macro, and the code goes on with what is invalid.
 */

#pragma once

#include_next <wx/debug.h>

#undef wxCHECK2_MSG
#define wxCHECK2_MSG( cond, op, msg )                                                                                  \
    if( cond )                                                                                                         \
    {                                                                                                                  \
    }                                                                                                                  \
    else                                                                                                               \
    {                                                                                                                  \
        wxFAIL_COND_MSG( #cond, msg );                                                                                 \
        op;                                                                                                            \
    }                                                                                                                  \
    static_assert( true ) /* to force a semicolon */
