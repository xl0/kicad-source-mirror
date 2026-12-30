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

#ifndef KICAD_IDE_TOOL_H
#define KICAD_IDE_TOOL_H

#include <future>
#include <memory>
#include <string>
#include <tuple>

#include <wx/timer.h>

#include <api/ide_server.h>
#include <api/ide_snapshot.h>
#include <kiid.h>
#include <tool/tool_interactive.h>
#include <widgets/report_severity.h>

namespace kiapi::common::types
{
class DocumentSpecifier;
}

namespace KIGFX
{
class VIEW_ITEM;
}

class EDA_DRAW_FRAME;
class MARKER_BASE;
class IDE_API_HANDLER;
class RC_ITEM;
class RC_ITEM_RESOLVER;
class TOOL_ACTION;


/**
 * Connects an editor to the IDE server: describes the selection and the highlighted nets to agents when they
 * change, and answers API requests for the same (DescribeSelection, GetHighlightedNets) and for pictures
 * (CaptureView, RenderArea).
 *
 * Changes are found by comparing a fingerprint of the state whenever the editor goes idle, because several of
 * the ways to highlight a net tell nobody. Nothing is described before the state has been stable for a moment,
 * nor while no agent is connected.
 *
 * A picture of the selection follows once the user has let go of mouse and view for half a second, unless it would
 * keep them waiting. It is drawn on the main thread, made a PNG on another one, and named with this selection only.
 */
class IDE_TOOL : public TOOL_INTERACTIVE, public IDE_SOURCE, public wxEvtHandler
{
public:
    static TOOL_ACTION sendSelection;

    IDE_TOOL( const std::string& aName );
    ~IDE_TOOL() override;

    bool Init() override;
    void Reset( RESET_REASON aReason ) override {}

    /// Write a full description of the selection to a file, with the paths of two pictures, and mention that file
    /// to the agents
    int SendSelection( const TOOL_EVENT& aEvent );

    bool IdeIsBusy() override;
    bool IdeIsActive() override;
    void IdeRefresh() override;
    wxString IdePicture() override;

    /// Exact names, as nets have them in the API
    virtual std::vector<wxString> HighlightedNets() = 0;

    /// The highlighted net chain, empty when there is none
    virtual wxString HighlightedNetChain() = 0;

    virtual bool IsDocument( const kiapi::common::types::DocumentSpecifier& aDocument ) = 0;

    /// The bounding box of the given items, nothing if one of them does not exist or cannot be seen
    virtual std::optional<BOX2I> ItemsArea( const std::vector<KIID>& aItems ) = 0;

    /// The whole board or sheet
    virtual BOX2I DocumentArea() = 0;

    /// The canvas, whatever it takes to get it
    IDE_SNAPSHOT CaptureView();

    IDE_SNAPSHOT RenderArea( const BOX2I& aArea, const VECTOR2I& aSize );

    /// Write a picture for agents to read
    wxString WriteSnapshot( const wxString& aName, const IDE_SNAPSHOT& aSnapshot );

    const EDA_IU_SCALE& IuScale() const;

    /// from (x, y) to (x, y) mm
    wxString areaText( const BOX2I& aArea ) const;

    /// Enough space around an area to recognize where it is
    int DefaultMargin( const BOX2I& aArea ) const;

protected:
    /// Anything that changes with the selection, the highlighted nets and what a description says about them.
    /// Runs on every idle event, so it must take microseconds.
    virtual size_t fingerprint() = 0;

    /**
     * The bounding box of the selected items or, without any, of the highlighted nets, as far as they are on what is
     * shown. Nothing if none of them is.
     *
     * @param aWithHighlights adds the highlighted nets to selected items.
     */
    virtual std::optional<BOX2I> subjectArea( bool aWithHighlights ) = 0;

    /// A painter with the settings of the editor's
    virtual std::unique_ptr<KIGFX::PAINTER> createPainter( KIGFX::GAL* aGal ) = 0;

    /// How long it takes to draw an item on a layer of the view, compared to a track on a board
    virtual double drawingWork( const KIGFX::VIEW_ITEM* aItem, int aLayer ) const { return 1.0; }

    /// True while the user moves the selected items
    virtual bool isMoving() = 0;

    /// Leave the aLimit most severe markers, those first, and return how many went. Excluded ones do not count.
    static size_t keepMostSevere( std::vector<const MARKER_BASE*>& aMarkers, size_t aLimit );

    /// @param aPlace says where it is, in our words
    IDE_DIAGNOSTICS::ENTRY describeViolation( const RC_ITEM& aItem, SEVERITY aSeverity, const wxString& aPlace,
                                              const RC_ITEM_RESOLVER& aResolver ) const;

    EDA_DRAW_FRAME* drawFrame() const;

    void setTransitions() override;

private:
    void onIdle( wxIdleEvent& aEvent );
    void onTimer( wxTimerEvent& aEvent );
    void onPictureTimer( wxTimerEvent& aEvent );

    void startPicture();
    void drawPicture();
    void forgetPicture();

    /// What changes while the user moves the pointer or the view
    using HAND = std::tuple<wxLongLong, wxPoint, VECTOR2D, double>;
    HAND hand() const;

    /// The sum of drawingWork() for what is seen of an area, and something for the picture itself
    double drawingWorkIn( const BOX2I& aArea ) const;

    std::weak_ptr<IDE_SERVER>        m_ideServer; ///< Gone when the editor is destroyed late in shutdown
    std::unique_ptr<IDE_API_HANDLER> m_apiHandler;
    wxTimer                          m_timer;
    size_t                           m_fingerprint = 0;
    bool                             m_changed = false; ///< What the timer runs for: a change or a mere refresh

    wxTimer                  m_pictureTimer;
    HAND                     m_hand;             ///< When the timer was started
    std::future<std::string> m_png;              ///< The picture while it is made a PNG
    bool                     m_pngIsOld = false; ///< The selection has changed since that was drawn
    BOX2I                    m_pictureArea;
    wxString                 m_picturePath; ///< Empty while there is none
    wxString                 m_pictureLine; ///< See IdePicture()
    double                   m_msPerWork;   ///< As the last pictures had it
};

#endif // KICAD_IDE_TOOL_H
