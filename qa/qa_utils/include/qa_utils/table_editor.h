/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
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

#ifndef QA_UTILS_TABLE_EDITOR_H
#define QA_UTILS_TABLE_EDITOR_H

#include <map>
#include <memory>
#include <string>

#include <eda_item.h>
#include <tool/conditional_menu.h>
#include <tool/selection.h>
#include <tool/selection_conditions.h>
#include <tool/tool_event.h>
#include <tool/tool_manager.h>
#include <tool/edit_table_tool_base.h> // needs those above


namespace KI_TEST
{

/// Stands in for a commit. The tests look at the table itself.
struct NULL_COMMIT
{
    NULL_COMMIT( TOOL_MANAGER* ) {}

    void Modify( EDA_ITEM*, BASE_SCREEN* ) {}
    void Remove( EDA_ITEM*, BASE_SCREEN* ) {}
    void Push( const wxString& ) {}
};


/**
 * Runs the row and column operations of the table tools on a table, without a frame.
 */
template <typename T_TABLE, typename T_TABLECELL>
class TABLE_EDITOR : public EDIT_TABLE_TOOL_BASE<T_TABLE, T_TABLECELL, NULL_COMMIT>
{
public:
    using BASE = EDIT_TABLE_TOOL_BASE<T_TABLE, T_TABLECELL, NULL_COMMIT>;
    using ACTION = int ( BASE::* )( const TOOL_EVENT& );

    using BASE::doAddRowAbove;
    using BASE::doAddRowBelow;
    using BASE::doAddColumnBefore;
    using BASE::doAddColumnAfter;
    using BASE::doDeleteRows;
    using BASE::doDeleteColumns;
    using BASE::doMergeCells;

    /**
     * Column n becomes 1000 * ( n + 1 ) wide and row n 100 * ( n + 1 ) high. The text of a cell
     * becomes its row and column, "00" for the first one.
     */
    TABLE_EDITOR( std::unique_ptr<T_TABLE> aTable ) :
            m_table( std::move( aTable ) )
    {
        VECTOR2I pos = m_table->GetPosition();

        for( int col = 0; col < m_table->GetColCount(); ++col )
            m_table->SetColWidth( col, 1000 * ( col + 1 ) );

        for( int row = 0; row < m_table->GetRowCount(); ++row )
        {
            m_table->SetRowHeight( row, 100 * ( row + 1 ) );

            for( int col = 0; col < m_table->GetColCount(); ++col )
                m_table->GetCell( row, col )->SetText( wxString::Format( wxT( "%d%d" ), row, col ) );
        }

        m_table->Normalize();
        m_table->SetPosition( pos );
    }

    /// Run an action with the cells between two corners selected.
    void Run( ACTION aAction, int aRow, int aCol, int aLastRow, int aLastCol )
    {
        for( int row = aRow; row <= aLastRow; ++row )
        {
            for( int col = aCol; col <= aLastCol; ++col )
            {
                m_table->GetCell( row, col )->SetSelected();
                m_selection.Add( m_table->GetCell( row, col ) );
            }
        }

        ( this->*aAction )( TOOL_EVENT() );
        clearSelection();
    }

    void Run( ACTION aAction, int aRow, int aCol ) { Run( aAction, aRow, aCol, aRow, aCol ); }

    /**
     * The cells, rows separated by " | ". A cell is its text, "." if it has none, followed by
     * [columns x rows] if it is merged. A cell covered by a merged one is "-".
     */
    std::string Layout() const
    {
        std::string layout;

        for( int row = 0; row < m_table->GetRowCount(); ++row )
        {
            for( int col = 0; col < m_table->GetColCount(); ++col )
            {
                T_TABLECELL* cell = m_table->GetCell( row, col );
                wxString     text = cell->GetText();
                int          cols = cell->GetColSpan();
                int          rows = cell->GetRowSpan();

                text.Replace( wxT( "\n" ), wxT( "+" ) );

                if( cols == 0 && rows == 0 )
                    text += wxT( "-" );
                else if( text.IsEmpty() )
                    text = wxT( "." );

                if( cols != rows || cols > 1 )
                    text += wxString::Format( wxT( "[%dx%d]" ), cols, rows );

                if( col > 0 )
                    layout += " ";
                else if( row > 0 )
                    layout += " | ";

                layout += text.ToStdString();
            }
        }

        return layout;
    }

    T_TABLE& Table() { return *m_table; }

private:
    TOOL_MANAGER* getToolMgr() override { return &m_toolMgr; }
    BASE_SCREEN*  getScreen() override { return nullptr; }

    const SELECTION& getTableCellSelection() override { return m_selection; }

    void clearSelection() override
    {
        for( EDA_ITEM* item : m_selection )
            item->ClearSelected();

        m_selection.Clear();
    }

    T_TABLECELL* copyCell( T_TABLECELL* aSource ) override
    {
        T_TABLECELL* cell = static_cast<T_TABLECELL*>( aSource->Clone() );
        cell->SetText( wxEmptyString );
        return cell;
    }

    std::unique_ptr<T_TABLE> m_table;
    TOOL_MANAGER             m_toolMgr;
    SELECTION                m_selection;
};

} // namespace KI_TEST

#endif // QA_UTILS_TABLE_EDITOR_H
