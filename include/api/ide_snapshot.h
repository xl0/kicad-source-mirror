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

#ifndef KICAD_IDE_SNAPSHOT_H
#define KICAD_IDE_SNAPSHOT_H

#include <functional>
#include <memory>
#include <string>

#include <wx/image.h>

#include <math/box2.h>

struct EDA_IU_SCALE;

namespace KIGFX
{
class GAL;
class PAINTER;
class VIEW;
}


/// A picture of a part of a document
struct IDE_SNAPSHOT
{
    wxImage image; ///< Not IsOk() when it could not be made
    BOX2I   area;  ///< What it shows, in internal units

    /// The same with no more pixels than all vision models take in
    IDE_SNAPSHOT Shrunk() const;

    std::string EncodePng() const;
};


/// Makes a painter that draws like the one of the editor
using IDE_PAINTER_FACTORY = std::function<std::unique_ptr<KIGFX::PAINTER>( KIGFX::GAL* )>;


/// Picks pixels for an area: a side that is 0 follows from the other, both 0 make a picture of the size that
/// vision models take without scaling it down
VECTOR2I IdeSnapshotSize( const BOX2I& aArea, VECTOR2I aSize );


/**
 * Draw an area of what a view holds, with the layers it shows, on the CPU and without touching the view.
 *
 * @param aArea grows on one axis to the proportions of aSize.
 */
IDE_SNAPSHOT RenderIdeSnapshot( const KIGFX::VIEW& aView, const IDE_PAINTER_FACTORY& aPainterFactory,
                                const EDA_IU_SCALE& aIuScale, BOX2I aArea, const VECTOR2I& aSize );

#endif // KICAD_IDE_SNAPSHOT_H
