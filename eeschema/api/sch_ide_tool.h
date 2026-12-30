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

#ifndef KICAD_SCH_IDE_TOOL_H
#define KICAD_SCH_IDE_TOOL_H

#include <api/ide_tool.h>

class SCH_EDIT_FRAME;


/// What coding agents get to know about the schematic editor
class SCH_IDE_TOOL : public IDE_TOOL
{
public:
    SCH_IDE_TOOL();

    bool Init() override;

    wxString                     IdeDocumentPath() override;
    IDE_DESCRIPTION              IdeDescribe( IDE_DETAIL aDetail ) override;
    std::vector<IDE_DIAGNOSTICS> IdeDiagnostics( const std::function<bool( const wxString& )>& aWanted,
                                                 size_t aLimit ) override;

    std::vector<wxString> HighlightedNets() override;
    wxString              HighlightedNetChain() override;

    bool IsDocument( const kiapi::common::types::DocumentSpecifier& aDocument ) override;

    std::optional<BOX2I> ItemsArea( const std::vector<KIID>& aItems ) override;
    BOX2I                DocumentArea() override;

protected:
    size_t               fingerprint() override;
    bool                 isMoving() override;
    std::optional<BOX2I> subjectArea( bool aWithHighlights ) override;

    /// Most are symbols with all that is on them
    double drawingWork( const KIGFX::VIEW_ITEM* aItem, int aLayer ) const override { return 5.0; }

    std::unique_ptr<KIGFX::PAINTER> createPainter( KIGFX::GAL* aGal ) override;

private:
    SCH_EDIT_FRAME* frame() const;

    /// Bring the published connectivity up to date if need be. False if it cannot be done now, or fails.
    bool updateConnectivity();
};

#endif // KICAD_SCH_IDE_TOOL_H
