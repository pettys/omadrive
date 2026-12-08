#pragma once

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

#include "index.h"

// What both sides looked like the last time a file was in sync.
struct BaseEntry {
    FileStamp remote;
    FileStamp local;
    // False until the index shows the remote copy an upload made; until then
    // the file missing from OneDrive means "not listed yet", not "deleted".
    bool confirmed = true;
};

struct SyncAction {
    enum Kind { Download, Upload, DeleteRemote, TrashLocal, Conflict, Record, Forget };
    Kind kind;
    QString path;
    FileStamp remote;
    FileStamp local;
};

// Decides, file by file, what a sync pass does: three-way, against the last
// synced state, so an edit on either side travels to the other, deletions
// travel too, and an edit on both sides is a conflict for the user, never a
// guess. Mod times within two seconds are equal, since OneDrive keeps whole
// seconds.
QVector<SyncAction> planSync(const QHash<QString, FileStamp> &remote, const QHash<QString, FileStamp> &local,
                             const QHash<QString, BaseEntry> &base, const QSet<QString> &conflicted);

bool sameStamp(const FileStamp &a, const FileStamp &b);
