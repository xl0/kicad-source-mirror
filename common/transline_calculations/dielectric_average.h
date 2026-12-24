/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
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

#ifndef TRANSLINE_CALCULATIONS_DIELECTRIC_AVERAGE_H
#define TRANSLINE_CALCULATIONS_DIELECTRIC_AVERAGE_H

#include <vector>


namespace TRANSLINE_CALCULATIONS
{
/// A homogeneous dielectric layer between two conductors
struct DIELECTRIC_LAYER
{
    double Height{ 0.0 };
    double E_r{ 0.0 };
    double Loss_Tangent{ 0.0 };
};

/**
 * Get the single layer equivalent to dielectrics stacked between two conductors.
 *
 * The field crosses one layer after the other, so they are capacitors in series: E_r is the mean of the layers'
 * permittivities, harmonic and weighted by height. This takes the field as perpendicular to the layers and neglects
 * fringing. Loss tangents are weighted by the energy stored in each layer, which holds for small losses.
 *
 * Layers with no height are ignored; without any others, all values are 0. If the E_r of a layer is 0 (not
 * specified), the resulting E_r is 0 and Loss_Tangent has no meaning.
 */
DIELECTRIC_LAYER SeriesDielectric( const std::vector<DIELECTRIC_LAYER>& aLayers );

/**
 * Get the single layer equivalent to dielectrics which each separate the same conductor from a ground plane of
 * their own, as above and below a stripline.
 *
 * These are capacitors in parallel: E_r is the mean weighted by the inverse of the height, so the closer plane counts
 * for more. The approximations are those of SeriesDielectric(). Layers with no height are ignored; without any
 * others, all values are 0.
 */
DIELECTRIC_LAYER ParallelDielectric( const std::vector<DIELECTRIC_LAYER>& aLayers );
} // namespace TRANSLINE_CALCULATIONS

#endif
