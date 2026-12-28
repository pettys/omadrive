#include "stacks.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSet>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>

#include "index.h"
#include "previews.h"

namespace {

// Later than both now and the choice it replaces, so a choice made here wins
// over the one it was made about even when another computer's clock is ahead.
qint64 after(qint64 previous) { return qMax(QDateTime::currentMSecsSinceEpoch(), previous + 1); }

} // namespace

Stacks::Stacks(Index *index, QObject *parent) : QObject(parent), m_index(index) {
    QSqlQuery q(m_index->db());
    q.exec("CREATE TABLE IF NOT EXISTS choices(account TEXT, id TEXT, votes INT, votesAt INT, stack TEXT, "
           "stackAt INT, path TEXT, PRIMARY KEY(account, id)) WITHOUT ROWID");
    q.exec("SELECT account, id, votes, votesAt, stack, stackAt, path FROM choices");
    while (q.next())
        m_choices[q.value(0).toString()].insert(
            q.value(1).toString(), {q.value(2).toInt(), q.value(3).toLongLong(), q.value(4).toString(),
                                    q.value(5).toLongLong(), q.value(6).toString()});
    connect(m_index, &Index::rebuilt, this, [this] { m_folders.clear(); });
}

bool Stacks::stackable(const QString &name) {
    static const QSet<QString> videos{"mp4", "mov", "m4v", "avi", "mkv", "wmv", "3gp", "webm"};
    return Previews::previewable(name) && !videos.contains(QFileInfo(name).suffix().toLower());
}

const Stacks::Folder &Stacks::folder(int node) {
    const auto known = m_folders.constFind(node);
    if (known != m_folders.cend())
        return *known;

    const Index::Node &parent = m_index->node(node);
    const StackChoices choices = m_choices.value(m_index->accountName(parent.account));
    QVector<int> photos; // in the folder's order, which is by name
    for (int c : parent.children)
        if (!m_index->node(c).dir && stackable(m_index->node(c).name))
            photos << c;

    // By time first, over every photo with one, so taking a photo out of the
    // middle of a stack doesn't split what is left.
    QVector<int> timed;
    for (int p : photos)
        if (m_index->node(p).taken > 0)
            timed << p;
    std::stable_sort(timed.begin(), timed.end(),
                     [this](int a, int b) { return m_index->node(a).taken < m_index->node(b).taken; });
    QHash<int, QString> keyOf;
    QString key;
    for (int i = 0; i < timed.size(); ++i) {
        if (i == 0 || m_index->node(timed[i]).taken - m_index->node(timed[i - 1]).taken > kGapMs)
            key = QStringLiteral("time:%1").arg(timed[i]);
        keyOf.insert(timed[i], key);
    }

    Folder f;
    QHash<QString, int> stackOfKey;
    for (int p : photos) {
        const StackChoice c = choices.value(m_index->node(p).id);
        QString k = keyOf.value(p);
        if (c.stackAt > 0)
            k = c.stack.isEmpty() ? QString() : QStringLiteral("hand:") + c.stack;
        int at = k.isEmpty() ? -1 : stackOfKey.value(k, -1);
        if (at < 0) {
            at = int(f.stacks.size());
            f.stacks.append(Stack());
            if (!k.isEmpty())
                stackOfKey.insert(k, at);
        }
        f.stacks[at].photos.append(p);
        f.stackOf.insert(p, at);
    }
    for (Stack &s : f.stacks) {
        auto votesOf = [&](int p) { return choices.value(m_index->node(p).id).votes; };
        // Most votes first; the photos are by name already.
        std::stable_sort(s.photos.begin(), s.photos.end(), [&](int a, int b) { return votesOf(a) > votesOf(b); });
        s.culled = s.photos.size() > 1 && votesOf(s.photos[0]) > votesOf(s.photos[1]);
    }
    return *m_folders.insert(node, f);
}

QVector<Stacks::Stack> Stacks::inFolder(int node) { return node < 0 ? QVector<Stack>() : folder(node).stacks; }

Stacks::Stack Stacks::of(int node) {
    if (node < 0 || m_index->node(node).parent < 0)
        return {};
    const Folder &f = folder(m_index->node(node).parent);
    const int at = f.stackOf.value(node, -1);
    return at < 0 ? Stack() : f.stacks[at];
}

int Stacks::votes(int node) const {
    const Index::Node &n = m_index->node(node);
    const auto account = m_choices.constFind(m_index->accountName(n.account));
    if (account == m_choices.cend())
        return 0;
    const auto it = account->constFind(n.id);
    return it == account->cend() ? 0 : it->votes;
}

StackChoice &Stacks::choice(int node) {
    const Index::Node &n = m_index->node(node);
    StackChoice &c = m_choices[m_index->accountName(n.account)][n.id];
    c.path = n.path;
    return c;
}

void Stacks::save(const QString &account, const QString &id) {
    const StackChoice c = m_choices.value(account).value(id);
    QSqlQuery q(m_index->db());
    q.prepare("INSERT OR REPLACE INTO choices(account, id, votes, votesAt, stack, stackAt, path) VALUES(?,?,?,?,?,?,?)");
    for (const QVariant &v : {QVariant(account), QVariant(id), QVariant(c.votes), QVariant(c.votesAt), QVariant(c.stack),
                              QVariant(c.stackAt), QVariant(c.path)})
        q.addBindValue(v);
    q.exec();
}

void Stacks::setVotes(int node, int votes) {
    if (votes == this->votes(node))
        return;
    StackChoice &c = choice(node);
    c.votes = votes;
    c.votesAt = after(c.votesAt);
    const QString account = m_index->accountName(m_index->node(node).account);
    save(account, m_index->node(node).id);
    m_folders.clear();
    emit changed(account, true);
}

void Stacks::separate(int node) {
    if (of(node).photos.size() < 2)
        return;
    StackChoice &c = choice(node);
    c.stack.clear();
    c.stackAt = after(c.stackAt);
    const QString account = m_index->accountName(m_index->node(node).account);
    save(account, m_index->node(node).id);
    m_folders.clear();
    emit changed(account, true);
}

void Stacks::join(int node, const QVector<int> &photos) {
    const QVector<int> members = of(node).photos;
    if (members.isEmpty() || photos.isEmpty())
        return;
    const QString account = m_index->accountName(m_index->node(node).account);
    // A stack made by time gets a name here, given to all its photos, so it
    // stays together whatever becomes of any one of them.
    const StackChoice known = m_choices.value(account).value(m_index->node(node).id);
    const bool named = known.stackAt > 0 && !known.stack.isEmpty();
    const QString name = named ? known.stack : QUuid::createUuid().toString(QUuid::WithoutBraces).left(13);
    m_index->begin();
    for (int p : named ? photos : members + photos) {
        StackChoice &c = choice(p);
        c.stack = name;
        c.stackAt = after(c.stackAt);
        save(account, m_index->node(p).id);
    }
    m_index->commit();
    m_folders.clear();
    emit changed(account, true);
}

bool Stacks::merge(const QString &account, const StackChoices &theirs) {
    bool news = false;
    StackChoices &ours = m_choices[account];
    m_index->begin();
    for (auto it = theirs.cbegin(); it != theirs.cend(); ++it) {
        StackChoice merged = ours.value(it.key());
        // The newer one wins; at the very same moment, the greater, so every
        // computer settles on the same one.
        if (qMakePair(it->votesAt, it->votes) > qMakePair(merged.votesAt, merged.votes)) {
            merged.votes = it->votes;
            merged.votesAt = it->votesAt;
        }
        if (qMakePair(it->stackAt, it->stack) > qMakePair(merged.stackAt, merged.stack)) {
            merged.stack = it->stack;
            merged.stackAt = it->stackAt;
        }
        if (merged.sameDecisions(ours.value(it.key())))
            continue;
        merged.path = it->path;
        ours.insert(it.key(), merged);
        save(account, it.key());
        news = true;
    }
    m_index->commit();
    if (news) {
        m_folders.clear();
        emit changed(account, false);
    }
    return news;
}
