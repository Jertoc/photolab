#pragma once

#include <QHash>
#include <QString>

#include <deque>

// A cache of at most capacity entries by path, dropping the oldest added when full, rather than
// emptying itself, so a few entries past the limit don't cost every other one. Not thread-safe: its
// owner locks around it.
template <typename Value>
class BoundedCache {
public:
    explicit BoundedCache(qsizetype capacity) : m_capacity(capacity) {}

    const Value *find(const QString &key) const {
        const auto found = m_values.constFind(key);
        return found == m_values.cend() ? nullptr : &*found;
    }
    // Adds or replaces key's value; a replaced entry keeps its age.
    void insert(const QString &key, Value value) {
        if (!m_values.contains(key))
            m_order.push_back(key);
        m_values.insert(key, std::move(value));
        while (m_values.size() > m_capacity && !m_order.empty()) {
            m_values.remove(m_order.front());
            m_order.pop_front();
        }
    }
    qsizetype size() const { return m_values.size(); }

private:
    qsizetype m_capacity;
    QHash<QString, Value> m_values;
    // Each key in m_values once, oldest first.
    std::deque<QString> m_order;
};
