/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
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
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef LIVE_EDITORS_H
#define LIVE_EDITORS_H

#include <memory>
#include <vector>

#include <kicommon.h>
#include <wx/string.h>

class wxTimer;


/// What the editors of one project need of each other to take in changed files, see LIVE_FILES.
class KICOMMON_API LIVE_EDITOR
{
public:
    virtual ~LIVE_EDITOR() = default;

    /// The project's file, empty if there is none.
    virtual wxString ProjectFile() const = 0;

    /// Look after the document and its files.  Called several times per second.
    virtual void Tick() = 0;

    /// True unless a load, an operation, a dialog or a client's commit is going on.
    virtual bool Idle() const = 0;

    /// What is open in the editor that loading its document again would lose, as the event to wait
    /// for ("the simulator is closed"), or empty.  Saving doesn't have to wait for it.
    virtual wxString LoadBlocker() const = 0;

    virtual bool Unsaved() const = 0;

    /// Put unsaved edits in the local history or in copies.
    /// @return false if that failed, and they had better not be dropped.
    virtual bool PreserveEdits() = 0;

    /// Try to load what taking in the project file as it is on disk would load again.
    /// @throw IO_ERROR if that fails.
    virtual void CheckProjectLoadable() = 0;

    /// Bring the settings the editor holds into the project file object.
    virtual void SyncProject() = 0;

    /// Between these the project file is taken in, and nobody is to be asked about it.
    virtual void BeginLoading() = 0;
    virtual void EndLoading() = 0;

    /// The project file is another program's version now, which no save may replace unless it is kept.
    virtual void ProjectLoaded() = 0;
};


/// The editors open in this process, each of them given its Tick() in turn: never two at a time,
/// nor one while another's is still loading a document, during which events are handled.
class KICOMMON_API LIVE_EDITORS
{
public:
    static LIVE_EDITORS& Instance();

    ~LIVE_EDITORS();

    void Add( LIVE_EDITOR* aEditor );
    void Remove( LIVE_EDITOR* aEditor );

    bool IsOpen( const LIVE_EDITOR* aEditor ) const;

    /// The other editors of the same project.
    std::vector<LIVE_EDITOR*> Others( const LIVE_EDITOR* aEditor ) const;

private:
    LIVE_EDITORS();

    void tick();

    std::vector<LIVE_EDITOR*> m_editors;
    std::unique_ptr<wxTimer>  m_timer;          ///< While there is an editor
    bool                      m_ticking = false;
};

#endif // LIVE_EDITORS_H
