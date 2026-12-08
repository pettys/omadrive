#include "syncplan.h"

#include <QStringList>
#include <algorithm>

bool sameStamp(const FileStamp &a, const FileStamp &b) {
    return a.size == b.size && qAbs(a.mtime - b.mtime) < 2000;
}

namespace {

// The remote copy changed since the last sync. One older than what was last
// recorded is the index not having caught up with an upload yet, not an edit.
bool remoteChanged(const FileStamp &r, const BaseEntry &b) {
    return !sameStamp(r, b.remote) && r.mtime >= b.remote.mtime - 2000;
}

} // namespace

QVector<SyncAction> planSync(const QHash<QString, FileStamp> &remote, const QHash<QString, FileStamp> &local,
                             const QHash<QString, BaseEntry> &base, const QSet<QString> &conflicted) {
    QSet<QString> paths;
    for (auto it = remote.begin(); it != remote.end(); ++it)
        paths.insert(it.key());
    for (auto it = local.begin(); it != local.end(); ++it)
        paths.insert(it.key());
    for (auto it = base.begin(); it != base.end(); ++it)
        paths.insert(it.key());
    QStringList sorted(paths.begin(), paths.end());
    std::sort(sorted.begin(), sorted.end());

    QVector<SyncAction> actions;
    for (const QString &path : sorted) {
        if (conflicted.contains(path))
            continue;
        const bool hasR = remote.contains(path), hasL = local.contains(path), hasB = base.contains(path);
        const FileStamp r = remote.value(path), l = local.value(path);
        const BaseEntry b = base.value(path);
        auto act = [&](SyncAction::Kind kind) { actions.append({kind, path, r, l}); };

        if (hasR && hasL && !hasB) {
            act(sameStamp(r, l) ? SyncAction::Record : SyncAction::Conflict);
        } else if (hasR && !hasL && !hasB) {
            act(SyncAction::Download);
        } else if (!hasR && hasL && !hasB) {
            act(SyncAction::Upload);
        } else if (hasR && !hasL) {
            // Deleted here: delete it there too, unless it changed there since,
            // in which case the newer copy wins over the deletion.
            act(remoteChanged(r, b) ? SyncAction::Download : SyncAction::DeleteRemote);
        } else if (!hasR && hasL) {
            if (!b.confirmed)
                continue;
            act(sameStamp(l, b.local) ? SyncAction::TrashLocal : SyncAction::Upload);
        } else if (!hasR && !hasL) {
            act(SyncAction::Forget);
        } else {
            const bool rc = remoteChanged(r, b), lc = !sameStamp(l, b.local);
            if (rc && lc)
                act(sameStamp(r, l) ? SyncAction::Record : SyncAction::Conflict);
            else if (rc)
                act(SyncAction::Download);
            else if (lc)
                act(SyncAction::Upload);
            else if (!b.confirmed && sameStamp(r, b.remote))
                act(SyncAction::Record);
        }
    }
    return actions;
}
