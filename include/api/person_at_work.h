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


#ifndef PERSON_AT_WORK_H
#define PERSON_AT_WORK_H

#include <optional>
#include <string>

#include <wx/string.h>
#include <wx/timer.h>
#include <wx/weakref.h>

class EDA_BASE_FRAME;
class EDA_DRAW_FRAME;

/// What the person has begun in an editor, which an edit from elsewhere would disturb.
struct BEGUN_WORK
{
    std::string clause;     ///< For clients, with the way out: "the PCB editor has a track begun (...): finish it or ..."
    wxString    until;      ///< For the person, in their language, what an agent waits for: "'Route Single Track' is finished"
};

/// @return what is going on in the canvas of the editor.  Not a tool that is on with nothing begun.
std::optional<BEGUN_WORK> WorkBegunInCanvas( const EDA_DRAW_FRAME& aFrame );

/**
 * A tool that is on with nothing begun is put down as long as this exists, as if the person had pressed Escape, and then
 * taken up again.  Between two events it may still point to an item, such as the one under the pointer, and an edit may
 * free that.  Tools that point to none, but show something that would be gone, are left alone, as is one with something
 * begun: ask WorkBegunInCanvas() before.
 */
class TOOL_PUT_DOWN
{
public:
    /// @param aFrame may be null: a document without a window has no tools.
    explicit TOOL_PUT_DOWN( EDA_BASE_FRAME* aFrame );
    ~TOOL_PUT_DOWN();

    TOOL_PUT_DOWN( const TOOL_PUT_DOWN& ) = delete;
    TOOL_PUT_DOWN& operator=( const TOOL_PUT_DOWN& ) = delete;

private:
    wxWeakRef<EDA_BASE_FRAME> m_frame;
    std::string               m_action;     ///< The one that starts the tool
};

/**
 * Says in the editor's status bar that an agent waits for the person, while its requests are being refused.
 * Not in the info bar: that moves the canvas under the pointer.
 */
class AGENT_WAITS_NOTICE : public wxTimer
{
public:
    ~AGENT_WAITS_NOTICE() override;

    /// An edit was refused.  Shown from the second on that this goes on.
    void Refused( EDA_BASE_FRAME& aFrame, const wxString& aUntil );

    /// An edit has gone through.
    void Done();

    void Notify() override;

private:
    void hide();

    wxWeakRef<EDA_BASE_FRAME> m_frame;
    wxLongLong                m_first = 0;      ///< When the refusals began, 0 if there are none
    wxLongLong                m_last = 0;
    wxString                  m_text;
    wxString                  m_covered;        ///< What the status bar said before
    bool                      m_shown = false;
};

#endif // PERSON_AT_WORK_H
