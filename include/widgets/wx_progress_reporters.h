/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2017 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * Author: Tomasz Wlostowski <tomasz.wlostowski@cern.ch>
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

#ifndef WX_PROGRESS_REPORTERS_H
#define WX_PROGRESS_REPORTERS_H

#include <wx/frame.h>
#include <wx/progdlg.h>
#include <wx/gauge.h>
#include <wx/appprogress.h>

#include <core/throttle.h>
#include <widgets/progress_reporter_base.h>

class KISTATUSBAR;

#define PR_NO_ABORT 0
#define PR_CAN_ABORT wxPD_CAN_ABORT


#if ( defined( _WIN32 ) && wxCHECK_VERSION( 3, 3, 0 ) ) || defined( __WXGTK__ )
// In order to get a dark mode compatible progress dialog on Windows with wx 3.3
// On GTK wxProgressDialog is the same dialog, but only this one can be shown after its construction
#define WX_PROGRESS_REPORTER_BASE wxGenericProgressDialog
#else
#define WX_PROGRESS_REPORTER_BASE wxProgressDialog
#endif

/**
 * Multi-thread safe progress reporter dialog, intended for use of tasks that parallel reporting
 * back of work status.
 *
 * @see PROGRESS_REPORTER.
 */
class WX_PROGRESS_REPORTER : public PROGRESS_REPORTER_BASE, public WX_PROGRESS_REPORTER_BASE
{
public:
    /**
     * The #PROGRESS_REPORTER will stay on top of \a aParent.
     *
     * The style is wxPD_AUTO_HIDE | wxPD_CAN_ABORT | wxPD_ELAPSED_TIME.
     *
     * @param aParent is the wxDialog of Frame that manage this.
     * @param aTitle is the dialog progress title
     * @param aNumPhases is the number of "virtual sections" of the progress bar
     *   aNumPhases = 1 is the usual progress bar
     *   aNumPhases = n creates n virtual progress bar zones: a 0 to 100 percent width
     *   of a virtual zone fills 0 to 1/n progress bar full size of the nth virtual zone index
     * @param aCanAbort indicates if the Cancel button should be shown
     * @param aReserveSpaceForMessage will ensure that the dialog is laid out for status messages,
     *        preventing layout issues on Windows when reporting a message after the initial layout.
     *        Will also cause the messages to be ellipsized.
     */
    WX_PROGRESS_REPORTER( wxWindow* aParent, const wxString& aTitle, int aNumPhases, int aCanAbort,
                          bool aReserveSpaceForMessage = true );
    ~WX_PROGRESS_REPORTER();

    /**
     * Change the title displayed on the window caption.
     */
    void SetTitle( const wxString& aTitle ) override
    {
        WX_PROGRESS_REPORTER_BASE::SetTitle( aTitle );
    }

    void SetIndeterminate( bool aIndeterminate ) override { m_indeterminate.store( aIndeterminate ); }

    /**
     * Show each new phase at once, past the throttle, so a short phase's message is never skipped. Off by
     * default, as a caller that advances a phase per item would refresh on every one.
     */
    void SetRefreshOnPhaseChange( bool aRefresh ) { m_refreshOnPhaseChange = aRefresh; }

    /**
     * Show @p aMessage and ignore the text of Report() until UnpinMessage(), so a caller can name a step better than
     * the code it calls. Progress values still flow.
     */
    void PinMessage( const wxString& aMessage );
    void UnpinMessage();

    void Report( const wxString& aMessage ) override;

#ifdef __WXGTK__
    bool Show( bool aShow = true ) override;
#endif

    ///< Gate expensive dialog work while always allowing the final tick.
    static bool shouldRefresh( int aProgress, int aMaxProgress, int aPhase, int aNumPhases, int aShownPhase,
                               bool aRefreshOnPhaseChange, THROTTLE& aThrottle )
    {
        bool finalTick = aMaxProgress > 0 && aProgress >= aMaxProgress && aPhase + 1 >= aNumPhases;

        return finalTick || ( aRefreshOnPhaseChange && aPhase != aShownPhase ) || aThrottle.Ready();
    }

protected:
    bool updateUI() override;

    ///< Event categories served after each refresh.
    virtual long drainCategories() const { return wxEVT_CATEGORY_TIMER; }

private:
    wxAppProgressIndicator m_appProgressIndicator;
    bool                   m_reservedSize;

    // Rate-limit expensive dialog repaint and event draining.
    THROTTLE               m_updateThrottle;
    std::atomic_bool       m_lastUpdateResult;
    std::atomic_bool       m_indeterminate;
    std::atomic_int        m_shownPhase;
    bool                   m_refreshOnPhaseChange = false;
    bool                   m_messagePinned = false; ///< Guarded by m_mutex
};


/**
 * Reports in the status bar of a frame, for work that the user has not started: no window comes up in front of what they do.
 *
 * Nothing is shown in the first second.  From then on the frame is disabled, as under a progress dialog, and Esc in it cancels.
 * What the user clicks and types is not lost: KiCad gets it when the work is done.
 */
class STATUSBAR_PROGRESS_REPORTER : public PROGRESS_REPORTER_BASE
{
public:
    /// @param aCanAbort is PR_CAN_ABORT or PR_NO_ABORT
    STATUSBAR_PROGRESS_REPORTER( wxFrame* aFrame, const wxString& aTitle, int aNumPhases, int aCanAbort );
    ~STATUSBAR_PROGRESS_REPORTER();

protected:
    bool updateUI() override;

private:
    wxFrame*                              m_frame;
    KISTATUSBAR*                          m_statusBar = nullptr;  ///< Once something is shown there
    wxString                              m_title;
    bool                                  m_canAbort;
    std::chrono::steady_clock::time_point m_start;
    THROTTLE                              m_updateThrottle;
};


class GAUGE_PROGRESS_REPORTER : public PROGRESS_REPORTER_BASE, public wxGauge
{
public:
    /**
     * @param aParent is the parent of the wxGauge control
     * @param aNumPhases is the number of "virtual sections" of the progress bar
     *   aNumPhases = 1 is the usual progress bar
     *   aNumPhases = n creates n virtual progress bar zones: a 0 to 100 percent width
     *   of a virtual zone fills 0 to 1/n progress bar full size of the nth virtual zone index
     */
    GAUGE_PROGRESS_REPORTER( wxWindow* aParent, int aNumPhases );

private:
    bool updateUI() override;
};

#endif
