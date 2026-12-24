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

#ifndef RC_RUN_STATE_H
#define RC_RUN_STATE_H

/// What the violations that a document holds are worth. An empty list alone does not tell.
enum class RC_RUN_STATE
{
    NOT_RUN,   ///< Never since the document was loaded, or the violations were deleted
    CURRENT,   ///< Run to the end, nothing edited since
    OUTDATED,  ///< Run to the end, then the document was edited
    CANCELLED  ///< Not run to the end
};

#endif // RC_RUN_STATE_H
