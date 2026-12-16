#pragma once
#include <algorithm>
#include <vector>

namespace Editor {

// One scene entity: a kind plus its index in that kind's runtime list.
// Indices shift when an entity of the same kind is removed or inserted, so
// long-lived references go through SelectionSet::OnRemoved/OnInserted.
struct Selection
{
    enum class Kind { None, World, Camera, Sun, SpotLight, PointLight, Mesh,
                      Object, Emitter, Empty, Actor, ActorPart, ReflectionProbe, Decal };

    Kind kind  = Kind::None;
    int  index = 0;
    int  part  = -1; // component part index when kind == Kind::ActorPart

    bool Is(Kind k, int i = 0, int p = -1) const { return kind == k && index == i && part == p; }
    void Set(Kind k, int i = 0, int p = -1)      { kind = k; index = i; part = p; }
    void Clear()                                 { kind = Kind::None; index = 0; part = -1; }

    friend bool operator==(const Selection& a, const Selection& b)
    {
        return a.kind == b.kind && a.index == b.index && a.part == b.part;
    }
    friend bool operator!=(const Selection& a, const Selection& b) { return !(a == b); }
};

// The editor's selection (UE-style): an ordered set of entities whose last
// element is the primary one, the gizmo pivot and the Details target.
// Plain click: Set. Ctrl+click: Toggle. Shift+click: Add.
class SelectionSet
{
public:
    // Last selected entity; None when the set is empty.
    Selection Primary() const { return m_items.empty() ? Selection{} : m_items.back(); }
    const std::vector<Selection>& Items() const { return m_items; }
    bool   Empty() const { return m_items.empty(); }
    size_t Count() const { return m_items.size(); }

    bool Contains(const Selection& s) const
    {
        return std::find(m_items.begin(), m_items.end(), s) != m_items.end();
    }
    bool Contains(Selection::Kind k, int i = 0, int p = -1) const { return Contains(Selection{ k, i, p }); }
    // True when s is the only selected entity.
    bool IsOnly(const Selection& s) const { return m_items.size() == 1 && m_items[0] == s; }

    // Replaces the selection (a None entity clears it).
    void Set(const Selection& s)
    {
        m_items.clear();
        if (s.kind != Selection::Kind::None)
            m_items.push_back(s);
    }
    void Set(Selection::Kind k, int i = 0, int p = -1) { Set(Selection{ k, i, p }); }

    // Appends s, or moves it to the end when already selected: s becomes primary.
    void Add(const Selection& s)
    {
        if (s.kind == Selection::Kind::None)
            return;
        Remove(s);
        m_items.push_back(s);
    }
    void Remove(const Selection& s)
    {
        m_items.erase(std::remove(m_items.begin(), m_items.end(), s), m_items.end());
    }
    void Toggle(const Selection& s)
    {
        if (Contains(s))
            Remove(s);
        else
            Add(s);
    }
    void Clear() { m_items.clear(); }

    // Index maintenance after a structural edit: removed is no longer
    // selected and later entities of its kind move down one slot; inserted
    // pushes entities of its kind at or after its index up one slot.
    void OnRemoved(const Selection& removed)
    {
        Remove(removed);
        if (removed.kind == Selection::Kind::Actor)
        {
            m_items.erase(std::remove_if(m_items.begin(), m_items.end(), [&](const Selection& s) {
                return s.kind == Selection::Kind::ActorPart && s.index == removed.index;
            }), m_items.end());
        }
        for (Selection& s : m_items)
        {
            if ((s.kind == removed.kind ||
                 (removed.kind == Selection::Kind::Actor && s.kind == Selection::Kind::ActorPart)) &&
                s.index > removed.index)
                --s.index;
        }
    }
    void OnInserted(const Selection& inserted)
    {
        for (Selection& s : m_items)
        {
            if ((s.kind == inserted.kind ||
                 (inserted.kind == Selection::Kind::Actor && s.kind == Selection::Kind::ActorPart)) &&
                s.index >= inserted.index)
                ++s.index;
        }
    }

private:
    std::vector<Selection> m_items;
};

} // namespace Editor
