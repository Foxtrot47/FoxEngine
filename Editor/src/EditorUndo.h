#pragma once
#include <functional>
#include <string>
#include <vector>

namespace Editor {

// Linear undo/redo stack of closure pairs. Entries capture raw pointers into
// the loaded scene, so the stack must be cleared whenever a scene (re)loads.
class UndoStack
{
public:
    struct Entry
    {
        std::string           label;
        std::function<void()> undo;
        std::function<void()> redo;
    };

    void Push(Entry entry);
    // Folds entry into the last undoable entry so both form one user step:
    // undo runs entry.undo first, redo runs entry.redo last. Pushes it when
    // nothing can be undone.
    void Amend(Entry entry);
    void Undo();
    void Redo();
    // Undoes the last entry and forgets it (no redo step).
    void Revert();
    void Clear();

    bool CanUndo() const { return m_cursor > 0; }
    bool CanRedo() const { return m_cursor < m_entries.size(); }
    const char* UndoLabel() const { return CanUndo() ? m_entries[m_cursor - 1].label.c_str() : ""; }
    const char* RedoLabel() const { return CanRedo() ? m_entries[m_cursor].label.c_str() : ""; }

private:
    std::vector<Entry> m_entries;
    size_t             m_cursor = 0;
};

} // namespace Editor
