/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Mark Roszko <mark.roszko@gmail.com>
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

#pragma once

#include <optional>
#include <kiway.h>
#include <widgets/wx_progress_reporters.h>

class JOB;
class JOBSET;
struct JOBSET_DESTINATION;
class JOB_SPECIAL_COPYFILES;
struct JOBSET_JOB;
class REPORTER;
class PROGRESS_REPORTER;
class PROJECT;
class TITLE_BLOCK;

class JOBS_PROGRESS_REPORTER : public WX_PROGRESS_REPORTER
{
public:
    JOBS_PROGRESS_REPORTER(wxWindow* aParent, const wxString& aTitle ) :
            WX_PROGRESS_REPORTER( aParent, aTitle, 1000, PR_NO_ABORT )
    {}

    void AdvancePhase() override
    {
    }

    void AdvanceJob( const wxString& aMessage )
    {
        m_jobStatus = aMessage;
        WX_PROGRESS_REPORTER::Report( aMessage );
    }

    void Report( const wxString& aMessage ) override
    {
        WX_PROGRESS_REPORTER::Report( m_jobStatus + wxS( "\n" ) + aMessage );
    }

private:
    wxString m_jobStatus;
};


class JOBS_RUNNER
{
public:
    JOBS_RUNNER( KIWAY* aKiway, JOBSET* aJobsFile, PROJECT* aProject,
                 REPORTER& aReporter, JOBS_PROGRESS_REPORTER* aProgressReporter );

    bool RunJobsAllDestinations( bool aBail = false );
    bool RunJobsForDestination( JOBSET_DESTINATION* aDestination, bool aBail = false );

    /**
     * Find where a special job gets its title block variables, such as ${REVISION}, from.
     *
     * Special jobs have no document of their own, so they use the project's schematic, or its board
     * when there is no schematic.
     *
     * @return nothing when the job uses no such variable or the project has neither document.
     */
    static std::optional<KIWAY::FACE_T> GetTitleBlockFace( const JOB& aJob, const PROJECT* aProject );

private:
    int runSpecialExecute( const JOBSET_JOB* aJob, REPORTER* aReporter, PROJECT* aProject,
                           const TITLE_BLOCK* aTitleBlock );
    int runSpecialCopyFiles( const JOB_SPECIAL_COPYFILES* aJob, PROJECT* aProject, const TITLE_BLOCK* aTitleBlock,
                             std::vector<wxString>& aPathsWritten );
    int runSpecialArchive( const JOBSET_JOB* aJob, REPORTER* aReporter, PROJECT* aProject );

private:
    KIWAY*                  m_kiway;
    JOBSET*                 m_jobsFile;
    REPORTER&               m_reporter;
    JOBS_PROGRESS_REPORTER* m_progressReporter;
    PROJECT*                m_project;
};