#include "stacksession.h"

#include <QSet>
#include <algorithm>
#include <limits>

#include "index.h"
#include "previews.h"
#include "stacks.h"

StackSession::StackSession(Index *index, Stacks *stacks, Previews *previews, QObject *parent)
    : QAbstractListModel(parent), m_index(index), m_stacks(stacks), m_previews(previews) {
    connect(m_stacks, &Stacks::changed, this, &StackSession::refresh);
    connect(m_index, &Index::rebuilt, this, &StackSession::refresh);
    connect(m_previews, &Previews::changed, this, &StackSession::refreshPreview);
}

int StackSession::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : count(); }

QHash<int, QByteArray> StackSession::roleNames() const {
    return {{NameRole, "name"}, {VotesRole, "votes"}, {CoarseRole, "coarse"}, {SharpRole, "sharp"},
            {CloseUpRole, "closeUp"}, {PreviewStateRole, "previewState"}, {OthersRole, "others"}};
}

QVariant StackSession::data(const QModelIndex &index, int role) const {
    if (index.row() < 0 || index.row() >= m_rows.size())
        return {};
    const int node = m_rows[index.row()];
    switch (role) {
    case NameRole:
        return m_index->node(node).name;
    case VotesRole:
        return m_stacks->votes(node);
    case CoarseRole:
        return m_previews->coarseUrl(node);
    case SharpRole:
        return m_previews->sharpUrl(node);
    case CloseUpRole:
        return m_previews->closeUpUrl(node);
    case PreviewStateRole:
        return m_previews->state(node);
    case OthersRole:
        return m_adding ? int(m_stacks->of(node).photos.size()) - 1 : 0;
    }
    return {};
}

StackSession::Id StackSession::idOf(int node) const { return {m_index->node(node).account, m_index->node(node).id}; }
int StackSession::nodeOf(const Id &id) const { return m_index->findId(id.first, id.second); }

bool StackSession::culled() const { return !m_stack.isEmpty() && m_stacks->of(m_stack.first()).culled; }

QString StackSession::folder() const {
    if (m_stack.isEmpty())
        return {};
    const Index::Node &n = m_index->node(m_stack.first());
    return m_index->accountName(n.account) + (n.path.contains('/') ? " › " + n.path.section('/', 0, -2).replace('/', " › ")
                                                                   : QString());
}

int StackSession::node() const {
    if (m_adding)
        return m_stack.value(0, -1);
    return m_rows.value(m_current, -1);
}

bool StackSession::open(int node) {
    const QVector<int> photos = m_stacks->of(node).photos;
    if (photos.isEmpty())
        return false;
    m_adding = false;
    m_stack = photos;
    reset(photos, 0);
    if (!m_opened) {
        m_opened = true;
        emit openedChanged();
    }
    return true;
}

void StackSession::close() {
    if (!m_opened)
        return;
    if (m_adding)
        stopAdding();
    m_opened = false;
    m_previews->setCloseUps({}, {});
    emit openedChanged();
}

void StackSession::reset(const QVector<int> &rows, int row) {
    beginResetModel();
    m_rows = rows;
    m_ids.clear();
    for (int n : m_rows)
        m_ids << idOf(n);
    m_stackIds.clear();
    for (int n : m_stack)
        m_stackIds << idOf(n);
    m_current = rows.isEmpty() ? -1 : qBound(0, row, int(rows.size()) - 1);
    endResetModel();
    emit stackChanged();
    emit currentChanged();
    load();
}

// Changes the rows one move at a time, so the views keep the pictures they
// have loaded and can slide them into place.
void StackSession::setRows(const QVector<int> &rows) {
    const QSet<int> kept(rows.cbegin(), rows.cend());
    for (int i = int(m_rows.size()) - 1; i >= 0; --i)
        if (!kept.contains(m_rows[i])) {
            beginRemoveRows({}, i, i);
            m_rows.removeAt(i);
            endRemoveRows();
        }
    for (int i = 0; i < rows.size(); ++i) {
        const int from = int(m_rows.indexOf(rows[i], i));
        if (from == i)
            continue;
        if (from < 0) {
            beginInsertRows({}, i, i);
            m_rows.insert(i, rows[i]);
            endInsertRows();
        } else if (i + 1 < m_rows.size() && m_rows[i + 1] == rows[i]) {
            // The photo here belongs further on: one move, not one for each
            // photo it passes.
            const int to = int(rows.indexOf(m_rows[i]));
            const int end = qMin(to, int(m_rows.size()) - 1);
            beginMoveRows({}, i, i, {}, end + 1);
            m_rows.move(i, end);
            endMoveRows();
        } else {
            beginMoveRows({}, from, from, {}, i);
            m_rows.move(from, i);
            endMoveRows();
        }
    }
    m_ids.clear();
    for (int n : m_rows)
        m_ids << idOf(n);
    m_stackIds.clear();
    for (int n : m_stack)
        m_stackIds << idOf(n);
    if (!m_rows.isEmpty())
        emit dataChanged(index(0), index(count() - 1));
}

void StackSession::showRow(int row) {
    m_current = m_rows.isEmpty() ? -1 : qBound(0, row, count() - 1);
    // Told even when the number is the same: another photo may be there now.
    emit currentChanged();
    load();
}

void StackSession::setCurrent(int row) {
    if (row != m_current && row >= 0 && row < count())
        showRow(row);
}

void StackSession::step(int by) {
    if (m_rows.isEmpty())
        return;
    if (m_adding)
        setCurrent(qBound(0, m_current + by, count() - 1));
    else
        setCurrent(((m_current + by) % count() + count()) % count());
}

// What to fetch: the photo showing, then outwards from it.
void StackSession::load() {
    if (m_current < 0)
        return;
    QVector<int> order{m_rows[m_current]};
    // A stack loads whole; the rest of a folder only near where it is.
    const int reach = m_adding ? 16 : count();
    for (int d = 1; d <= reach; ++d) {
        if (m_current + d < count())
            order << m_rows[m_current + d];
        if (m_current - d >= 0)
            order << m_rows[m_current - d];
    }
    m_previews->setCloseUps(m_adding ? order.mid(0, 5) : order, order);
}

void StackSession::voteUp() {
    if (m_adding || m_current < 0)
        return;
    const int node = m_rows[m_current];
    m_stacks->setVotes(node, m_stacks->votes(node) + 1);
    showRow(int(m_rows.indexOf(node)));
}

void StackSession::voteOut() {
    if (m_adding || m_current < 0)
        return;
    const int row = m_current;
    m_stacks->setVotes(m_rows[row], -1);
    // The next photo has slid into its place. When it was the last still in
    // the running, back to the one before it.
    int in = 0;
    while (in < count() && m_stacks->votes(m_rows[in]) >= 0)
        ++in;
    showRow(in == 0 ? row : qMin(row, in - 1));
}

bool StackSession::remove() {
    if (m_adding || m_current < 0 || count() < 2)
        return false;
    const int row = m_current;
    const int gone = m_rows[row];
    // Stay with the stack, not the photo that leaves it.
    m_current = row + 1 < count() ? row + 1 : row - 1;
    m_stacks->separate(gone);
    showRow(row);
    return true;
}

bool StackSession::goToStack(int by) {
    if (m_adding || m_stack.isEmpty())
        return false;
    const QVector<Stacks::Stack> all = m_stacks->inFolder(m_index->node(m_stack.first()).parent);
    int at = 0;
    while (at < all.size() && !all[at].photos.contains(m_stack.first()))
        ++at;
    for (at += by; at >= 0 && at < all.size(); at += by)
        if (all[at].photos.size() > 1)
            return open(all[at].photos.first());
    return false;
}

// ---- Adding -----------------------------------------------------------------

QVector<int> StackSession::candidates() const {
    QVector<int> photos;
    if (m_stack.isEmpty())
        return photos;
    const int first = m_stack.first();
    for (int c : m_index->children(m_index->node(first).parent))
        if (!m_index->node(c).dir && Stacks::stackable(m_index->node(c).name) && !m_stack.contains(c))
            photos << c;
    // By when they were taken, then those that don't say, by name. For a
    // stack that doesn't say either, simply by name.
    if (m_index->node(first).taken > 0)
        std::stable_sort(photos.begin(), photos.end(), [this](int a, int b) {
            const qint64 x = m_index->node(a).taken, y = m_index->node(b).taken;
            return x > 0 && (y <= 0 || x < y);
        });
    return photos;
}

bool StackSession::startAdding() {
    const QVector<int> photos = candidates();
    if (m_adding || photos.isEmpty())
        return false;
    // Start at the photo nearest the stack.
    const int first = m_stack.first();
    const qint64 taken = m_index->node(first).taken;
    int start = 0;
    if (taken > 0) {
        qint64 nearest = std::numeric_limits<qint64>::max();
        for (int i = 0; i < photos.size(); ++i) {
            const qint64 t = m_index->node(photos[i]).taken;
            if (t > 0 && qAbs(t - taken) < nearest) {
                nearest = qAbs(t - taken);
                start = i;
            }
        }
    } else {
        const QVector<int> &all = m_index->children(m_index->node(first).parent);
        const auto place = all.indexOf(first);
        while (start + 1 < photos.size() && all.indexOf(photos[start]) < place)
            ++start;
    }
    m_adding = true;
    reset(photos, start);
    return true;
}

void StackSession::stopAdding() {
    if (!m_adding)
        return;
    m_adding = false;
    reset(m_stack, 0);
}

void StackSession::add(bool wholeStack) {
    if (!m_adding || m_current < 0)
        return;
    const int row = m_current;
    const int node = m_rows[row];
    m_stacks->join(m_stack.first(), wholeStack ? m_stacks->of(node).photos : QVector<int>{node});
    if (m_rows.isEmpty())
        stopAdding();
    else
        showRow(row);
}

// ---- Keeping up -------------------------------------------------------------

void StackSession::refresh() {
    if (!m_opened)
        return;
    // Nodes may have been renumbered, and photos may be gone: find the stack
    // again by the photo showing, or failing that any it had.
    const Id showing = m_ids.value(m_current, Id{-1, QString()});
    QVector<Id> anchors = m_stackIds;
    if (!m_adding)
        anchors.prepend(showing);
    int anchor = -1;
    for (const Id &id : std::as_const(anchors))
        if ((anchor = nodeOf(id)) >= 0)
            break;
    const QVector<int> photos = anchor < 0 ? QVector<int>() : m_stacks->of(anchor).photos;
    if (photos.isEmpty()) {
        m_adding = false;
        m_stack.clear();
        reset({}, 0);
        close();
        return;
    }
    m_stack = photos;
    bool same = true;
    for (int i = 0; i < m_rows.size() && same; ++i)
        same = nodeOf(m_ids[i]) == m_rows[i] || nodeOf(m_ids[i]) < 0;
    const QVector<int> rows = m_adding ? candidates() : photos;
    const int at = int(rows.indexOf(nodeOf(showing)));
    if (!same) {
        reset(rows, at < 0 ? m_current : at);
        return;
    }
    setRows(rows);
    emit stackChanged();
    showRow(at < 0 ? m_current : at);
}

void StackSession::refreshPreview(int node) {
    if (!m_opened)
        return;
    const int row = int(m_rows.indexOf(node));
    if (row >= 0)
        emit dataChanged(index(row), index(row), {CoarseRole, SharpRole, CloseUpRole, PreviewStateRole});
}
