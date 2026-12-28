#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QVector>

class Index;

// What the user decided about one photo. Each decision carries when it was
// made (milliseconds, UTC; 0 for never), so copies of it from two computers
// merge field by field with the newer one winning.
struct StackChoice {
    // Votes: above 0 voted up, -1 voted out, 0 neither.
    int votes = 0;
    qint64 votesAt = 0;
    // The stack it was put in by hand, or empty for on its own. Without a
    // stackAt, photos stack by when they were taken.
    QString stack;
    qint64 stackAt = 0;
    // Where it was, for people reading the shared file; the id is the key.
    QString path;

    bool sameDecisions(const StackChoice &o) const {
        return votes == o.votes && votesAt == o.votesAt && stack == o.stack && stackAt == o.stackAt;
    }
};
using StackChoices = QHash<QString, StackChoice>; // by item id, in one account

// Stacks: takes of the same picture, shown as one tile with the best on top.
// Photos in a folder taken within ten seconds of one another stack on their
// own; the user's choices then add photos, take them out, and rank them.
// Stacks are worked out, never stored: only the choices are.
class Stacks : public QObject {
    Q_OBJECT

public:
    struct Stack {
        QVector<int> photos; // index nodes, the best first
        // One photo is ahead of all the others, so there is nothing left to
        // decide.
        bool culled = false;
    };
    static constexpr qint64 kGapMs = 10 * 1000;

    Stacks(Index *index, QObject *parent = nullptr);

    // Photos stack; videos don't.
    static bool stackable(const QString &name);

    // Every photo in a folder, by stack, in the folder's order. A photo on its
    // own is a stack of one.
    QVector<Stack> inFolder(int folder);
    // The stack a photo is in; empty for anything that isn't a photo.
    Stack of(int node);
    int votes(int node) const;

    void setVotes(int node, int votes);
    // Takes a photo out of its stack, to stand on its own.
    void separate(int node);
    // Puts photos in the stack node is in. They leave the ones they were in.
    void join(int node, const QVector<int> &photos);

    StackChoices choices(const QString &account) const { return m_choices.value(account); }
    // Takes in choices made elsewhere; returns whether any were news.
    bool merge(const QString &account, const StackChoices &theirs);

signals:
    // Stacks may differ now. byUser: from a choice made here, not merged in.
    void changed(const QString &account, bool byUser);

private:
    struct Folder {
        QVector<Stack> stacks;
        QHash<int, int> stackOf;
    };
    const Folder &folder(int node);
    StackChoice &choice(int node);
    void save(const QString &account, const QString &id);

    Index *m_index;
    QHash<QString, StackChoices> m_choices; // by account
    QHash<int, Folder> m_folders;           // worked out so far
};
