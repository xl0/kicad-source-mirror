/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Jon Evans <jon@craftyjon.com>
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

#ifndef KICAD_API_HANDLER_FP_LIBRARIES_H
#define KICAD_API_HANDLER_FP_LIBRARIES_H

#include <api/api_handler_libraries.h>
#include <api/common/commands/library_commands.pb.h>

class KIWAY;


class API_HANDLER_FP_LIBRARIES : public API_HANDLER_LIBRARIES
{
public:
    /// aKiway: where the footprint editor is looked for, which a save must not overwrite and which shows what changed
    API_HANDLER_FP_LIBRARIES( KIWAY* aKiway );

protected:
    LIBRARY_MANAGER_ADAPTER* adapterForProject( PROJECT& aProject ) const override;

    bool packLibraryItem( const LIB_ID& aId, google::protobuf::Any& aOutput ) const override;

    std::vector<wxString> getItemNames( LIBRARY_MANAGER_ADAPTER& aAdapter,
                                        const wxString& aNickname ) const override;

private:
    HANDLER_RESULT<kiapi::common::types::LibraryCommandStatus>
    handleSaveLibraryItem( const HANDLER_CONTEXT<kiapi::common::commands::SaveLibraryItem>& aCtx );

    HANDLER_RESULT<kiapi::common::types::LibraryCommandStatus>
    handleDeleteLibraryItem( const HANDLER_CONTEXT<kiapi::common::commands::DeleteLibraryItem>& aCtx );

    /// The reason not to write aId while the footprint editor holds unsaved changes to it, or empty
    wxString heldByEditor( const LIB_ID& aId ) const;

    /// The footprint editor, viewer and chooser show the library as it is now
    void libraryChanged() const;

    KIWAY* m_kiway;
};

#endif //KICAD_API_HANDLER_FP_LIBRARIES_H
