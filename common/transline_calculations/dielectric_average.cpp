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

#include <transline_calculations/dielectric_average.h>


namespace TRANSLINE_CALCULATIONS
{
DIELECTRIC_LAYER SeriesDielectric( const std::vector<DIELECTRIC_LAYER>& aLayers )
{
    double height = 0.0;
    double elastance = 0.0;
    double loss = 0.0;

    for( const DIELECTRIC_LAYER& layer : aLayers )
    {
        if( layer.Height <= 0.0 )
            continue;

        height += layer.Height;
        elastance += layer.Height / layer.E_r;
        loss += layer.Loss_Tangent * layer.Height / layer.E_r;
    }

    if( height <= 0.0 )
        return {};

    return { height, height / elastance, loss / elastance };
}


DIELECTRIC_LAYER ParallelDielectric( const std::vector<DIELECTRIC_LAYER>& aLayers )
{
    double inverseHeight = 0.0;
    double capacitance = 0.0;
    double loss = 0.0;

    for( const DIELECTRIC_LAYER& layer : aLayers )
    {
        if( layer.Height <= 0.0 )
            continue;

        inverseHeight += 1.0 / layer.Height;
        capacitance += layer.E_r / layer.Height;
        loss += layer.Loss_Tangent * layer.E_r / layer.Height;
    }

    if( inverseHeight <= 0.0 )
        return {};

    return { 1.0 / inverseHeight, capacitance / inverseHeight, loss / capacitance };
}
} // namespace TRANSLINE_CALCULATIONS
