#pragma once

#include <QAbstractListModel>
#include <QPair>
#include <QString>
#include <QVector>

class Index;
class Previews;
class Stacks;

// Stack View: one stack open for culling. Its rows are the photos in the band
// at the bottom, the best first, and `current` is the one shown large.
//
// While adding, the rows are instead the folder's other photos, by when they
// were taken, starting beside the stack.
class StackSession : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(bool opened READ opened NOTIFY openedChanged)
    Q_PROPERTY(bool adding READ adding NOTIFY stackChanged)
    Q_PROPERTY(bool culled READ culled NOTIFY stackChanged)
    Q_PROPERTY(int count READ count NOTIFY stackChanged)
    // Photos in the stack, whichever the rows are.
    Q_PROPERTY(int stackSize READ stackSize NOTIFY stackChanged)
    Q_PROPERTY(QString folder READ folder NOTIFY stackChanged)
    Q_PROPERTY(int current READ current WRITE setCurrent NOTIFY currentChanged)

public:
    // closeUp: the picture for the large view. stackSize: while adding, how
    // many are in the stack the photo is in now.
    enum Role { NameRole = Qt::UserRole + 1, VotesRole, CoarseRole, SharpRole, CloseUpRole, PreviewStateRole, OthersRole };

    StackSession(Index *index, Stacks *stacks, Previews *previews, QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool opened() const { return m_opened; }
    bool adding() const { return m_adding; }
    bool culled() const;
    int count() const { return int(m_rows.size()); }
    int stackSize() const { return int(m_stack.size()); }
    QString folder() const;
    int current() const { return m_current; }
    void setCurrent(int row);

    // Opens the stack a photo is in, with its best showing.
    bool open(int node);
    // The photo that was showing, or the stack's best while adding.
    Q_INVOKABLE void close();
    int node() const;

    // Moves by this many photos: round and round in a stack, to the ends of
    // the folder while adding.
    Q_INVOKABLE void step(int by);
    Q_INVOKABLE void voteUp();
    // Voted out: to the end of the band, and on to the photo after it.
    Q_INVOKABLE void voteOut();
    // Takes the photo out of the stack. False when it is the only one.
    Q_INVOKABLE bool remove();
    // The folder's next stack, or with -1 the one before; false at the end.
    Q_INVOKABLE bool goToStack(int by);
    // False when the folder has no other photos.
    Q_INVOKABLE bool startAdding();
    Q_INVOKABLE void stopAdding();
    // Adds the photo showing, or everything in its stack.
    Q_INVOKABLE void add(bool wholeStack);

    // The index or the choices changed: show them as they are now.
    void refresh();
    void refreshPreview(int node);

signals:
    void openedChanged();
    void stackChanged();
    void currentChanged();

private:
    using Id = QPair<int, QString>; // account and item id, which outlive nodes
    Id idOf(int node) const;
    int nodeOf(const Id &id) const;
    QVector<int> candidates() const;
    void setRows(const QVector<int> &rows);
    void showRow(int row);
    void reset(const QVector<int> &rows, int row);
    void load();

    Index *m_index;
    Stacks *m_stacks;
    Previews *m_previews;
    bool m_opened = false;
    bool m_adding = false;
    QVector<int> m_rows;
    QVector<Id> m_ids;      // of m_rows
    QVector<Id> m_stackIds; // of m_stack
    QVector<int> m_stack;
    int m_current = -1;
};
