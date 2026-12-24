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

#ifndef KICAD_IDE_TEXT_H
#define KICAD_IDE_TEXT_H

#include <cstddef>
#include <vector>

#include <wx/string.h>


/**
 * Pieces of the descriptions that editors give to coding agents. The language is English whatever the user's,
 * except for what comes from the design or from KiCad's own item descriptions.
 */
namespace IDE_TEXT
{
/// One pin of a described part
struct PIN
{
    wxString number;
    wxString name;
    wxString net; ///< Empty when it has none
};

/// A length with at most three decimals and no unit
wxString Mm( double aMm );

/// (x, y)
wxString Position( double aXMm, double aYMm );

/// "1 track", "5 tracks"
wxString Count( size_t aCount, const wxString& aSingular );

/// "2 of the 5 tracks", "all 5 tracks", "the only track"
wxString CountOf( size_t aCount, size_t aTotal, const wxString& aSingular );

/// Join up to aLimit items and say how many are left out
wxString Join( const std::vector<wxString>& aItems, size_t aLimit, const wxString& aSeparator = wxS( ", " ) );

/// The nets of a part with the pins on each, up to aLimit nets. One pin is "NUMBER NAME".
wxString PinsByNet( const std::vector<PIN>& aPins, size_t aLimit, const wxString& aSeparator );

/// The other net of a differential pair by the usual suffixes, empty if aNet has none
wxString PairPartner( const wxString& aNet );

/// Sort by value the way people order references and pin numbers: R2 before R10
void SortNatural( std::vector<wxString>& aItems );
} // namespace IDE_TEXT

#endif // KICAD_IDE_TEXT_H
