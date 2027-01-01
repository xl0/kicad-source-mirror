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

#include <api/sch_context.h>
#include <api/sch_api_save.h>

#include <live_files.h>
#include <mdw/client/mdw_client.h>
#include <sch_edit_frame.h>


class SCH_EDIT_FRAME_CONTEXT : public SCH_CONTEXT
{
public:
    explicit SCH_EDIT_FRAME_CONTEXT( SCH_EDIT_FRAME* aFrame ) :
            m_frame( aFrame )
    {
    }

    SCHEMATIC* GetSchematic() const override
    {
        return &m_frame->Schematic();
    }

    PROJECT& Prj() const override
    {
        return m_frame->Prj();
    }

    TOOL_MANAGER* GetToolManager() const override
    {
        return m_frame->GetToolManager();
    }

    KIWAY* GetKiway() const override
    {
        return &m_frame->Kiway();
    }

    wxString GetCurrentFileName() const override
    {
        return m_frame->GetCurrentFileName();
    }

    bool CanAcceptApiCommands() const override
    {
        return m_frame->CanAcceptApiCommands();
    }

    std::optional<SCH_SHEET_PATH> GetCurrentSheet() const override
    {
        return m_frame->GetCurrentSheet();
    }

    bool SaveSchematic( wxString& aError ) override
    {
        // Files checked out from a workspace are saved through it
        if( MDW_CLIENT::Get().ProjectSource() || !m_frame->GetLiveFiles() )
            return SCH_API_SAVE::SaveSchematic( m_frame->Schematic(), m_frame->Prj() );

        if( m_frame->GetLiveFiles()->SaveNow() )
            return true;

        aError = m_frame->GetLiveFiles()->SaveError();
        return false;
    }

    bool SaveSchematicAs( const wxString& aFileName, wxString& aError ) override
    {
        return false;
    }

    bool SaveSchematicCopy( const wxString& aFileName, bool aCreateProject, bool aOverwrite ) override
    {
        return SCH_API_SAVE::SaveSchematicCopy( m_frame->Schematic(), m_frame->Prj(), aFileName,
                                                aCreateProject, aOverwrite );
    }

    bool RevertToSaved( wxString& aError ) override
    {
        wxFileName fn = m_frame->Prj().AbsolutePath( m_frame->Schematic().GetFileName() );

        if( fn.GetFullPath().IsEmpty() || !wxFileExists( fn.GetFullPath() ) )
            return false;

        if( m_frame->GetLiveFiles() && !m_frame->GetLiveFiles()->BeforeRevert( aError ) )
            return false;

        if( m_frame->ReloadFromDisk( KICTL_UNATTENDED ) )
            return true;

        aError = m_frame->GetOpenError();
        return false;
    }

    bool Convert( wxString& aError ) override
    {
        return !m_frame->GetLiveFiles() || m_frame->GetLiveFiles()->Convert( &aError );
    }

private:
    SCH_EDIT_FRAME* m_frame;
};


std::shared_ptr<SCH_CONTEXT> CreateSchFrameContext( SCH_EDIT_FRAME* aFrame )
{
    return std::make_shared<SCH_EDIT_FRAME_CONTEXT>( aFrame );
}
