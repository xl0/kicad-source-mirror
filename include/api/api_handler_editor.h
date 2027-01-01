/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Jon Evans <jon@craftyjon.com>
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

#ifndef KICAD_API_HANDLER_EDITOR_H
#define KICAD_API_HANDLER_EDITOR_H

#include <chrono>
#include <deque>

#include <api/api_handler.h>
#include <api/common/commands/editor_commands.pb.h>
#include <base_units.h>
#include <commit.h>
#include <google/protobuf/empty.pb.h>
#include <kiid.h>
#include <page_info.h>

using namespace kiapi::common;
using kiapi::common::types::DocumentSpecifier;
using kiapi::common::types::ItemRequestStatus;
using kiapi::common::commands::ItemDeletionStatus;

class AGENT_WAITS_NOTICE;
class EDA_BASE_FRAME;
class EDA_GROUP;
struct BEGUN_WORK;
class TITLE_BLOCK;
class TOOL_PUT_DOWN;

/**
 * Base class for API handlers related to editor frames
 */
class API_HANDLER_EDITOR : public API_HANDLER
{
public:
    API_HANDLER_EDITOR( EDA_BASE_FRAME* aFrame = nullptr );
    ~API_HANDLER_EDITOR() override;

    /// @return true while any client has begun a commit and neither pushed nor dropped it
    bool HasOpenCommit() const;

    /// A failed request's own commit (one the client did not begin) is reverted and dropped, so
    /// that its edits do not stay in the document and the next request does not push them
    void onRequestFailed( const std::string& aClientName ) override;

    /// Drops the commits that were begun over the connection
    bool onConnectionClosed( std::uint32_t aConnection ) override;

    bool MayTakeTime( const std::string& aTypeName ) const override;
    bool IsHandAtWork() const override;

    /**
     * Prepares for an undo or redo by the person.  It must not meet a client's commit that is under way: what that has
     * put on the document or taken off belongs to the commit, and an undo step may be about the same items.
     *
     * Commits that no client has used for some seconds are dropped, so that one that hangs can't keep undo away; the
     * client is told at its next edit.
     *
     * @return false if a client is at work.
     */
    bool ReadyForUndo();

    /**
     * Prepares for an edit of these items by the person.  Open commits of clients that touch one of them are dropped as a
     * whole; the person is told now, the clients at their next edit.
     *
     * To be called before a tool takes hold of its items or their images: the drop takes back what the commit has changed
     * and takes away what it has added.  So read the selection after it.  Not for actions that only read, such as Copy.
     *
     * @param aItems are those that the tool will change, also those that a drag pulls along.
     * @param aDropped is set to true if a commit was dropped, and what the caller knew of the items is out of date.
     * @return false if the tool must not start.
     */
    bool ReadyToEdit( const std::vector<EDA_ITEM*>& aItems, bool* aDropped = nullptr );

    /// Forgets all commits, whose items are about to be freed with the document, and which ApplyEdits were carried out in it.  To
    /// be called before that.
    void ForgetCommits();

protected:
    /// The files a save of the open document writes, the main one first, for documents that can be
    /// read-only or in conflict with their files.
    virtual std::vector<wxString> documentFiles() const { return {}; }

    /// Convert the files of a read-only document, see LIVE_FILES::Convert().
    virtual bool convertDocument( wxString& aError ) { return true; }

    /// @return true while the document is in an older file format and open read-only
    bool isReadOnly() const;

    /// Refuse to change a read-only document.
    std::optional<ApiResponseStatus> checkRequest( const std::string& aTypeName, const ApiRequest& aRequest ) override;

    /**
     * Check that the document can be saved: it isn't read-only, no commit is open, whose half-done
     * changes would be written, and none of its files was changed by another program.
     *
     * @return an error naming the situation, or std::nullopt.
     */
    std::optional<ApiResponseStatus> checkForSave() const;

    /// The state to report for the document or the part of it in @p aFiles
    commands::DocumentModifiedState documentState( const std::vector<wxString>& aFiles, bool aModified ) const;

    /// @return true if documentState() tells of changes that are not in the document's files
    bool hasUnsavedChanges( bool aModified ) const;

    HANDLER_RESULT<google::protobuf::Empty> handleConvertDocument(
            const HANDLER_CONTEXT<commands::ConvertDocument>& aCtx );

    /// If the header is valid, returns the item container
    HANDLER_RESULT<std::optional<KIID>> validateItemHeaderDocument(
            const kiapi::common::types::ItemHeader& aHeader );

    HANDLER_RESULT<bool> validateDocument( const DocumentSpecifier& aDocument );

    /**
     * Checks if the editor can accept commands.  If so, a tool that the person has on with nothing begun is put down
     * until the request has ended, see TOOL_PUT_DOWN.
     *
     * @param aReadOnly the request only reads the document: always allowed but while the document is half of something.
     *                  An item that the person is moving is then told as it is at that moment.
     * @return an error status with what to wait for if busy, std::nullopt if not busy
     */
    std::optional<ApiResponseStatus> checkForBusy( bool aReadOnly = false );

    /**
     * What an edit would disturb now, for an editor with a window.  Not a tool that is on with nothing begun.
     *
     * @param aWhere is set to the window where the person can end it if that is another one.
     */
    std::optional<BEGUN_WORK> whatIsInTheWay( EDA_BASE_FRAME*& aWhere ) const;

    void onRequestBegins( const std::string& aTypeName ) override;
    void onRequestEnds() override;

    HANDLER_RESULT<commands::BeginCommitResponse> handleBeginCommit(
        const HANDLER_CONTEXT<commands::BeginCommit>& aCtx );

    HANDLER_RESULT<commands::EndCommitResponse> handleEndCommit(
        const HANDLER_CONTEXT<commands::EndCommit>& aCtx );

    /// Opens a commit for a client that has none
    void beginCommit( const std::string& aClientName, const KIID& aId );

    HANDLER_RESULT<commands::ApplyEditsResponse> handleApplyEdits(
        const HANDLER_CONTEXT<commands::ApplyEdits>& aCtx );

    /// @return those of the items that are different now or gone
    HANDLER_RESULT<std::vector<commands::ItemChange>> changedSince(
        const commands::ItemsAsRead& aAsRead, const HANDLER_CONTEXT<commands::ApplyEdits>& aCtx );

    /// @return the responses to the edits if these only update items to what they are already; otherwise empty
    std::vector<google::protobuf::Any> responsesIfUnchanged( const HANDLER_CONTEXT<commands::ApplyEdits>& aCtx );

    /**
     * To be known for each request that ApplyEdits allows, as some succeed in part.
     *
     * @return why the response to an edit is not a full success, empty if it is
     */
    virtual std::string problemIn( const google::protobuf::Any& aResponse ) const;

    /// @return what differs after every change of the document, see ApplyEdits.unchanged_since; empty if the editor has no such
    virtual std::string documentRevision() const { return {}; }

    /// @return the names of the nets that these edits would add to the document by naming them; with aAlsoUnused also of those
    ///         that it has, but that no item is on
    virtual std::set<std::string> unknownNets(
        const google::protobuf::RepeatedPtrField<google::protobuf::Any>& aEdits, bool aAlsoUnused ) const { return {}; }

    /// Remove the nets of these names, as far as they exist.  Nothing uses them any more
    virtual void removeNets( const std::set<std::string>& aNames ) {}

    /// Throws if the client's commit has ended without them, until they begin another or end it, too, so that the rest
    /// of it isn't taken for edits of their own.
    virtual COMMIT* getCurrentCommit( const std::string& aClientName );

    /// @return whether the commit has changed, added or deleted the item, or something that is one with it for undo.
    virtual bool commitTouches( const COMMIT& aCommit, const EDA_ITEM* aItem ) const;

    /// What to call an item in a message.
    std::string describe( const EDA_ITEM* aItem ) const;

    /// @param aCommitFlags are those of COMMIT::Push()
    virtual void pushCurrentCommit( const std::string& aClientName, const wxString& aMessage,
                                    int aCommitFlags = 0 );

    /**
     * Push the client's commit and refill the zones that its changes touch, in the same undo command.
     * @return true if they are filled, false if not, such as when the person has cancelled that.  Nothing, with the commit
     *         left open, in an editor without zones.
     */
    virtual std::optional<bool> pushAndRefillZones( const std::string& aClientName, const wxString& aMessage,
                                                    bool aOnlyMark = false )
    {
        return std::nullopt;
    }

    /// @return true if zones wait to be filled again, whoever has edited around them
    virtual bool zonesStale() const { return false; }

    HANDLER_RESULT<commands::UndoCommitResponse> handleUndoCommit(
        const HANDLER_CONTEXT<commands::UndoCommit>& aCtx );

    HANDLER_RESULT<commands::RedoCommitResponse> handleRedoCommit(
        const HANDLER_CONTEXT<commands::RedoCommit>& aCtx );

    /**
     * Undo or redo the last command if it is the commit named.
     *
     * @param aId is the commit's ID, or empty to go by the message
     * @return the ID and message of the commit
     */
    HANDLER_RESULT<std::pair<KIID, wxString>> undoRedoCommit( const types::ItemHeader& aHeader,
                                                              const std::string& aId, const wxString& aMessage,
                                                              bool aUndo );

    HANDLER_RESULT<commands::UnsavedChangesResponse> handleGetUnsavedChanges(
        const HANDLER_CONTEXT<commands::GetUnsavedChanges>& aCtx );

    HANDLER_RESULT<commands::ChangesSinceResponse> handleGetChangesSince(
        const HANDLER_CONTEXT<commands::GetChangesSince>& aCtx );

    HANDLER_RESULT<commands::SetHighlightedNetsResponse> handleSetHighlightedNets(
        const HANDLER_CONTEXT<commands::SetHighlightedNets>& aCtx );

    HANDLER_RESULT<commands::EditorViewResponse> handleGetEditorView(
        const HANDLER_CONTEXT<commands::GetEditorView>& aCtx );

    /**
     * Fill in what only this kind of editor has, such as the active layer.  Called with a frame only.
     * @return the same in words, in whole lines
     */
    virtual std::string describeView( commands::EditorViewResponse& aView ) { return {}; }

    /// Flags for COMMIT::Push() when a client's commit ends
    virtual int commitFlags() const { return 0; }

    /// Called after a client's commit was reverted, because it was dropped or its request failed
    virtual void onCommitReverted() {}

    HANDLER_RESULT<commands::CreateItemsResponse> handleCreateItems(
        const HANDLER_CONTEXT<commands::CreateItems>& aCtx );

    HANDLER_RESULT<commands::UpdateItemsResponse> handleUpdateItems(
        const HANDLER_CONTEXT<commands::UpdateItems>& aCtx );

    HANDLER_RESULT<commands::DeleteItemsResponse> handleDeleteItems(
        const HANDLER_CONTEXT<commands::DeleteItems>& aCtx );

    HANDLER_RESULT<commands::HitTestResponse> handleHitTest(
        const HANDLER_CONTEXT<commands::HitTest>& aCtx );

    virtual HANDLER_RESULT<commands::GetDocumentModifiedStateResponse>
    handleGetDocumentModifiedState( const HANDLER_CONTEXT<commands::GetDocumentModifiedState>& aCtx );

    HANDLER_RESULT<types::TitleBlockInfo> handleGetTitleBlockInfo(
            const HANDLER_CONTEXT<commands::GetTitleBlockInfo>& aCtx );

    HANDLER_RESULT<google::protobuf::Empty> handleSetTitleBlockInfo(
            const HANDLER_CONTEXT<commands::SetTitleBlockInfo>& aCtx );

    HANDLER_RESULT<types::PageSettings> handleGetPageSettings(
            const HANDLER_CONTEXT<commands::GetPageSettings>& aCtx );

    HANDLER_RESULT<types::PageSettings> handleSetPageSettings(
            const HANDLER_CONTEXT<commands::SetPageSettings>& aCtx );

    /**
     * Override this to create an appropriate COMMIT subclass for the frame in question
     * @return a new COMMIT, bound to the editor frame
     */
    virtual std::unique_ptr<COMMIT> createCommit() = 0;

    /**
     * Override this to specify which document type this editor handles
     */
    virtual types::DocumentType thisDocumentType() const = 0;

    /**
     * @return true if the given document is valid for this editor and is currently open
     */
    virtual tl::expected<bool, ApiResponseStatus> validateDocumentInternal( const DocumentSpecifier& aDocument ) const = 0;

    /**
     * Returns the internal-unit scale that the concrete editor uses. API wire coordinates
     * are always in nanometers, so this scale drives conversion to the editor's native IU.
     * Defaults to pcbIUScale; schematic-like editors must override.
     */
    virtual const EDA_IU_SCALE& getIuScale() const { return pcbIUScale; }

    /// Runs handleCreateUpdateItemsInternal; aResults receives the status and state of each item, in the order of aItems
    HANDLER_RESULT<ItemRequestStatus> createUpdateItems( bool aCreate,
        const std::string& aClientName,
        const types::ItemHeader& aHeader,
        const google::protobuf::RepeatedPtrField<google::protobuf::Any>& aItems,
        std::vector<std::pair<commands::ItemStatus, google::protobuf::Any>>& aResults,
        const API_CAPABILITY_SET& aActiveCapabilities );

    /**
     * Checks the members a request gives a group.
     * @param aLeftOut ids of those that are not in the document; aStatus tells the client
     * @return false, with an error in aStatus, if the group would contain itself
     */
    static bool checkGroupMembers( EDA_GROUP* aGroup, const std::vector<EDA_ITEM*>& aMembers,
                                   const std::vector<std::string>& aLeftOut, commands::ItemStatus& aStatus );

    /// aItemHandler is called once for each item, in their order. Groups come after what they contain.
    virtual HANDLER_RESULT<ItemRequestStatus> handleCreateUpdateItemsInternal( bool aCreate,
        const std::string& aClientName,
        const types::ItemHeader &aHeader,
        const google::protobuf::RepeatedPtrField<google::protobuf::Any>& aItems,
        std::function<void( commands::ItemStatus, google::protobuf::Any )> aItemHandler,
        const API_CAPABILITY_SET& aActiveCapabilities ) = 0;

    virtual void deleteItemsInternal( std::map<KIID, ItemDeletionStatus>& aItemsToDelete,
                                      const std::string& aClientName ) = 0;

    virtual std::optional<EDA_ITEM*> getItemFromDocument( const DocumentSpecifier& aDocument,
                                                          const KIID& aId ) = 0;

    static std::vector<KICAD_T> parseRequestedItemTypes( const google::protobuf::RepeatedField<int>& aTypes );

    virtual std::optional<TITLE_BLOCK*> getTitleBlock( const DocumentSpecifier& aDocument ) { return std::nullopt; }

    virtual std::optional<PAGE_INFO> getPageSettings( const DocumentSpecifier& aDocument ) { return std::nullopt; }

    virtual bool setPageSettings( const DocumentSpecifier& aDocument, const PAGE_INFO& aPageInfo ) { return false; }

    virtual wxString getDrawingSheetFileName() { return wxEmptyString; }

    virtual void setDrawingSheetFileName( const wxString& aFileName ) {}

    virtual void onModified() {}

    /// See BASE_SCREEN::GetTimesUnmodified()
    virtual unsigned timesUnmodified();

    /// Mark the document as modified: the file has an edit whose commit was open when it was saved, so that
    /// the document can lose the edit without a command that tells of it.  Also after a push that broke off
    virtual void onEditSavedEarly();

    /// Call the above if there were edits and the document was saved since the client's BeginCommit
    void noteSavedEdit( const std::string& aClientName, bool aEdited );

    /// @return true if Undo would take the command with this ID next.  Never without a frame.
    bool isLastCommand( const KIID& aId ) const;

    /// Take back what the client's open commit did so far, and forget the commit
    virtual void dropCommit( const std::string& aClientName );

    /// The connection of the request being handled, 0 without a server
    std::uint32_t connection() const;

    /// Keep for the client why its last commit has ended, see m_endedCommits
    void noteEnded( const std::string& aClientName, const std::string& aReason );

    /**
     * Several programs may use one name, to wait for each other's commits.  None may edit in that of another.
     *
     * @return why the client can neither edit nor end a commit over this connection, std::nullopt if they can
     */
    std::optional<std::string> refusal( const std::string& aClientName ) const;

protected:
    std::map<std::string, std::pair<KIID, std::unique_ptr<COMMIT>>> m_commits;

    std::set<std::string> m_activeClients;

    /// The connection over which each client began its last commit, 0 without a server
    std::map<std::string, std::uint32_t> m_commitConnections;

    /// timesUnmodified() when each client began its last commit
    std::map<std::string, unsigned> m_commitTimesUnmodified;

    /// When each client last used its commit
    std::map<std::string, std::chrono::steady_clock::time_point> m_commitUsed;

    /// Clients whose commit has ended without them, the connections over which they began it, and why it ended.  Until they
    /// begin another over that connection or end it, too.
    std::map<std::pair<std::string, std::uint32_t>, std::string> m_endedCommits;

    /// The last ApplyEdits that were carried out, with their responses.  Without one while it is still under way
    std::deque<std::pair<KIID, std::optional<commands::ApplyEditsResponse>>> m_appliedEdits;

    struct REQUEST
    {
        bool                           leavesItems;     ///< It frees no item that a tool could point to
        std::unique_ptr<TOOL_PUT_DOWN> putDown;
    };

    /// Those being handled, the innermost last.  One comes within another when that shows a dialog or its progress.
    std::vector<REQUEST> m_requests;

    /// Null until the first refusal.
    std::unique_ptr<AGENT_WAITS_NOTICE> m_waitsNotice;

    EDA_BASE_FRAME* m_frame;
};

#endif //KICAD_API_HANDLER_EDITOR_H
