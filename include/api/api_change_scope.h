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
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef KICAD_API_CHANGE_SCOPE_H
#define KICAD_API_CHANGE_SCOPE_H

#include <string>

#include <kicommon.h>
#include <kiid.h>

class wxEventLoopBase;

/**
 * While one exists, changes to a document are made through the API; without one they are the
 * user's.  So are those made in a dialog that the API's work opened, or while that work yields.
 * Used on the main thread only, where requests and API tasks run.
 */
class KICOMMON_API API_CHANGE_SCOPE
{
public:
    /**
     * @param aCommit becomes the ID of the first undo command made in the scope
     * @param aClient is the name of the client that asked for the work.  Not needed in a scope within that of the request
     */
    explicit API_CHANGE_SCOPE( const KIID& aCommit = niluuid, const std::string& aClient = {} );
    ~API_CHANGE_SCOPE();

    API_CHANGE_SCOPE( const API_CHANGE_SCOPE& ) = delete;
    API_CHANGE_SCOPE& operator=( const API_CHANGE_SCOPE& ) = delete;

    static bool IsActive();

    /// @return the name of the client whose work it is; empty if it is the user's, or if the client is not known
    static std::string GetClient();

    /// @return true if the windows, the keyboard focus and the pointer must stay where they are: a client's work is no
    /// reason to take them from what the user is doing, maybe in another program.  Not so for what the user does in
    /// another KiCad process, which comes as a request too.
    static bool KeepsWindows();

    /// The client asks for a window to come to the front: KeepsWindows() is false for the rest of its work.
    static void AllowRaise();

    /// Tell that a dialog waits for the user.  In a scope, all that is done after it is the user's
    /// work: many tools apply what was entered only when the dialog is closed.
    static void NoteDialog();

    /// To be called before a dialog that only tells the user about a problem: a client may have nobody at the screen.
    /// @return true if a request is at work.  It gets the problem by TakeProblem(), and no dialog must be shown.
    static bool NoteProblem( const wxString& aProblem );

    /// @return what was noted last, and forget it; empty if nothing
    static wxString TakeProblem();

    /// Tell that an undo command was made, undone or redone in the scope.
    static void NoteCommand();

    /// @return true if NoteCommand() was called since the outermost scope began
    static bool HasCommand();

    /// @return the ID for a new undo command: the commit's for the first one, else one of its own
    static KIID NextCommandId();

private:
    API_CHANGE_SCOPE* m_outer;
    API_CHANGE_SCOPE* m_outermost;              ///< Of the scopes that are the same piece of work
    wxEventLoopBase*  m_loop;
    bool              m_yielding;
    bool              m_hasCommand = false;     ///< Kept in m_outermost
    bool              m_handedToUser = false;   ///< Kept in m_outermost
    bool              m_mayRaise = false;       ///< Kept in m_outermost
    wxString          m_problem;                ///< Kept in m_outermost
    KIID              m_commit;
    std::string       m_client;                 ///< Kept in m_outermost
};

/**
 * While one exists, API_CHANGE_SCOPE::KeepsWindows() is true for work that KiCad does by itself, such as to load a file
 * that another program changed.  What it changes is not the API's.
 */
class KICOMMON_API KEEP_WINDOWS
{
public:
    KEEP_WINDOWS();
    ~KEEP_WINDOWS();

    KEEP_WINDOWS( const KEEP_WINDOWS& ) = delete;
    KEEP_WINDOWS& operator=( const KEEP_WINDOWS& ) = delete;

private:
    wxEventLoopBase* m_outer;
    bool             m_outerYielding;
};

#endif // KICAD_API_CHANGE_SCOPE_H
