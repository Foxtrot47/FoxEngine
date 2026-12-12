#include "EditorUndo.h"

namespace Editor {

void UndoStack::Push(Entry entry)
{
    m_entries.resize(m_cursor); // drop any redo tail
    m_entries.push_back(std::move(entry));
    m_cursor = m_entries.size();
}

void UndoStack::Amend(Entry entry)
{
    if (!CanUndo())
    {
        Push(std::move(entry));
        return;
    }
    m_entries.resize(m_cursor); // drop any redo tail
    Entry& last = m_entries.back();
    last.undo = [first = std::move(entry.undo), then = std::move(last.undo)] { first(); then(); };
    last.redo = [first = std::move(last.redo), then = std::move(entry.redo)] { first(); then(); };
}

void UndoStack::Undo()
{
    if (!CanUndo())
        return;
    --m_cursor;
    m_entries[m_cursor].undo();
}

void UndoStack::Redo()
{
    if (!CanRedo())
        return;
    m_entries[m_cursor].redo();
    ++m_cursor;
}

void UndoStack::Revert()
{
    if (!CanUndo())
        return;
    Undo();
    m_entries.resize(m_cursor);
}

void UndoStack::Clear()
{
    m_entries.clear();
    m_cursor = 0;
}

} // namespace Editor
