/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2014 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * @author Maciej Suminski <maciej.suminski@cern.ch>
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

#ifndef ZONE_FILLER_TOOL_H
#define ZONE_FILLER_TOOL_H

#include <api/api_change_scope.h>
#include <tools/pcb_tool_base.h>
#include <zone.h>
#include <zone_filler.h>


class PCB_EDIT_FRAME;
class PROGRESS_REPORTER;
class WX_PROGRESS_REPORTER;
class PCB_GENERATOR;
class BOARD_COMMIT;

#define ZONE_FILLER_TOOL_NAME "pcbnew.ZoneFiller"

/**
 * Handle actions specific to filling copper zones.
 */
class ZONE_FILLER_TOOL : public PCB_TOOL_BASE
{
public:
    ZONE_FILLER_TOOL();
    ~ZONE_FILLER_TOOL();

    /// @copydoc TOOL_INTERACTIVE::Reset()
    void Reset( RESET_REASON aReason ) override;

    void CheckAllZones( wxWindow* aCaller, PROGRESS_REPORTER* aReporter = nullptr );

    /// @return true if the fill completed, false if it was cancelled or failed
    bool FillAllZones( wxWindow* aCaller, PROGRESS_REPORTER* aReporter = nullptr, bool aHeadless = false );

    /**
     * Run the shared post-fill refresh once a fill commit has been pushed with connectivity
     * updates skipped.
     *
     * Rebuilds connectivity and, unless \a aHeadless, repaints the ratsnest along with the
     * remove-unconnected vias and pads that a plain canvas refresh would leave stale.  Callers
     * with no frame attached (e.g. the headless IPC API handler) must pass true.
     */
    void PostFillRefresh( bool aHeadless = false );

    int ZoneFill( const TOOL_EVENT& aEvent );
    int ZoneFillAll( const TOOL_EVENT& aEvent );
    int ZoneFillDirty( const TOOL_EVENT& aEvent );

    struct GIVEN_TEARDROPS
    {
        std::vector<std::unique_ptr<ZONE>> made;
        std::vector<std::unique_ptr<ZONE>> gone;
    };

    /**
     * Fill the zones that are marked as in need of it, as a part of the last undo step; if there is something to redo without one.
     *
     * @param aGiven has fills worked out elsewhere, by a copy made when MarkCount() was \a aMarks: zones without one in there, and those
     * marked again since, are left as they are.  Those of teardrops are added to it.
     * @param aTeardrops are what became of those of that copy, if it was one of the board as it is now: see TEARDROP_MANAGER::TakeFromCopy()
     */
    void FillMarkedZones( ZONE_FILLER::GIVEN_FILLS* aGiven = nullptr, uint64_t aMarks = 0, GIVEN_TEARDROPS* aTeardrops = nullptr );
    int ZoneUnfill( const TOOL_EVENT& aEvent );
    int ZoneUnfillAll( const TOOL_EVENT& aEvent );

    bool IsBusy() { return m_fillInProgress; }

    PROGRESS_REPORTER* GetProgressReporter();

    void DirtyZone( ZONE* aZone )
    {
        m_dirtyZoneIDs[aZone->m_Uuid] = ++m_markCount;
        m_dirtiedByClient = API_CHANGE_SCOPE::KeepsWindows();
    }

    /// Undo or redo has put this zone back as it was, with its fill: that is out of date if it was so then.
    void ZoneRestored( const ZONE& aZone );

    /// @return true if zones wait to be filled again, such as after the user has cancelled that
    bool HasDirtyZones() const { return !DirtyZones().empty(); }
    std::vector<KIID> DirtyZones() const;

    /// @return a number that grows with each mark
    uint64_t MarkCount() const { return m_markCount; }

    static bool IsZoneFillAction( const TOOL_EVENT* aEvent );

    /**
     * Kicks all the generators as they may need to update after a zone fill update
     */
    std::vector<PCB_GENERATOR*> RegenerateDirtyGenerators( BOARD_COMMIT& aCommit );

private:
    /// Refocus on an idle event (used after the Progress Reporter messes up the focus).
    void singleShotRefocus( wxIdleEvent& );

    /// @param aByClient is true for a fill that an API client's work needs: that one opens no window
    std::unique_ptr<PROGRESS_REPORTER> createReporter( wxWindow* aParent, const wxString& aTitle, bool aByClient );

    void rebuildConnectivity( bool aHeadless = false );
    void refresh();

    /**
     * Triggers refill of zones near the given generators
     *
     * @param aUndoFlag is APPEND_UNDO or SKIP_UNDO, as for the fill before it
     */
    void refillAroundGenerators( const std::vector<PCB_GENERATOR*>& aRegenerated, int aUndoFlag );

    /// Set up handlers for various events.
    void setTransitions() override;

private:
    std::unique_ptr<ZONE_FILLER> m_filler;
    bool                         m_fillInProgress;

    std::map<KIID, uint64_t>     m_dirtyZoneIDs;            ///< With m_markCount when each was marked last
    uint64_t                     m_markCount = 0;
    bool                         m_dirtiedByClient = false; ///< By the last change, if its fill waits in the event queue
};

#endif
