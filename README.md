# Omadrive

Find any file or folder in your OneDrive accounts the moment you type, and keep
the ones you pick synced under `~/omadrive`.

Omadrive keeps an index of every item in every account, in memory and in SQLite, so
a search is a scan of names that answers within a frame, with no network round
trip. The first run lists each drive once through Microsoft Graph's delta feed;
after that, each refresh asks only for what changed.

## How it works

- **rclone does the signing in and the transfers.** Each OneDrive account is an
  rclone remote of type `onedrive`. Omadrive reads them from `rclone config dump`,
  borrows the token rclone keeps fresh to read Graph's delta feed, and moves
  files with `rclone copy --files-from-raw`, `copyto` and `deletefile`.
- **The index** lives in `~/.local/share/omadrive/index.db`. An interrupted first
  listing resumes where it stopped. The Personal Vault is left out.
- **Sync** runs only while Omadrive is open. It is three-way: each synced file's last
  known state on both sides is kept, so an edit on either side travels to the
  other, a deletion travels too (OneDrive's goes to its recycle bin, this
  computer's to the trash), and an edit on both sides becomes a conflict for you
  to settle. OneDrive is checked every minute while the window is in front and
  every five while it isn't; changes here are picked up from file system events.
- **Synced copies** live at `~/omadrive/<account>/<path>`. Unsyncing moves them to
  the trash. The folder is pinned the first time anything syncs, so a different
  HOME never points the sync at an empty folder.
- **Guards against mistakes.** A synced folder or file missing here altogether
  is downloaded again, never taken as deleted. More than ten deletions at once,
  and over a quarter of what is synced, are held back on either side, and the
  status bar says so.

## Shortcuts

The search bar has the keyboard when Omadrive opens; typing replaces the folder with
results from every account. The ✕ in the bar clears it, the ⋮ beside it opens
the menu (add an account, show conflicts, show shortcuts, quit), and each part
of the path above the list goes to that folder when clicked.

| Key | In the search bar | In the list |
| --- | --- | --- |
| type | search | |
| ↓ or Enter | go to the list | |
| Esc | clear the search | back to the search bar |
| ↑ ↓ PgUp PgDn | | move (↑ on the first row goes back to the search bar) |
| Enter or → | | open a folder; show a result in its folder; open a synced file |
| ← or Backspace | | up a folder |
| S | | sync or unsync the file or folder, after asking |
| D | | download a copy to `~/Downloads` (asks first above 12 files or 100 MB) |
| C | | show conflicts |
| A | | add a OneDrive account |
| ? or F1 | | the shortcuts |
| Ctrl+R | check OneDrive now | check OneDrive now |
| F10 | the menu | the menu |
| Ctrl+L | | back to the search bar |
| Q or Ctrl+Q | | quit |

`omadrive some words` opens with that search made.

## Accounts

Press **A** and give the account a name: a terminal opens running
`rclone config create <name> onedrive`, which signs in through your browser.
Omadrive notices the new remote when rclone writes its config. Any OneDrive remote
already in rclone's config shows up on its own.

## Build

```sh
bin/build                                   # cmake into build/
bin/test                                    # the tests, offscreen
cmake --install build --prefix ~/.local     # into the app launcher
```

Needs Qt 6 (base, declarative), CMake, a C++17 compiler, and `rclone` at run time.
`scripts/look` shows the window offscreen against a throwaway copy of the index
with nothing synced; never point `omarchy agent look app` at the real data, as it
may change HOME. `scripts/i18n-extract.py` rewrites `src/i18n/en.json` from the sources after a
string changes.
