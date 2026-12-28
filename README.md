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
- **Sync** runs while Omadrive runs, which from login is all the time: a systemd
  user service starts it in the background, with no window (see Background).
  It is three-way: each synced file's last
  known state on both sides is kept, so an edit on either side travels to the
  other, a deletion travels too (OneDrive's goes to its recycle bin, this
  computer's to the trash), and an edit on both sides becomes a conflict for you
  to settle. OneDrive is checked every minute while the window is in front and
  every five otherwise; changes here are picked up from file system events.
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
| P | | switch between the list and previews |
| V | | open Stack View on the photo (in previews, Enter opens a stack too) |
| + or − | | bigger or smaller previews |
| C | | show conflicts |
| A | | add a OneDrive account |
| ? or F1 | | the shortcuts |
| Ctrl+R | check OneDrive now | check OneDrive now |
| F10 | the menu | the menu |
| Ctrl+L | | back to the search bar |
| Q or Ctrl+Q | | quit |

`omadrive some words` opens with that search made.

## Previews

**Files** and **Preview**, at the right of the path, switch the folder or the
search results between the list and a grid of thumbnails (or press P). The
slider beside them, or + and −, sizes the tiles. In the grid the arrows move tile
by tile, Enter opens, and Backspace goes up a folder. Omadrive remembers the
choice and the size. A mouse wheel moves the grid as many rows per notch as it
moves the list, whatever the tile size; a touchpad follows your fingers.

Thumbnails come from OneDrive's own (`/thumbnails/0/{small,medium,large}/content`)
and are made for photos and videos, never by downloading the file:

- **An open stack first,** at up to 1920 pixels, then the grid.
- **What's on screen first,** then the two rows above and below it. Nothing else
  is asked for.
- **Coarse, then sharp.** Each tile gets OneDrive's 96-pixel thumbnail first and
  then the sharp one: `medium` (176 px) for tiles that size or smaller, otherwise
  `large` (800 px). A grey spinner beside the name means it is getting the
  picture; an accent-coloured one means it is sharpening it.
- **Scrolling waits.** A tile scrolled into view is asked for only once it has
  been in view for 1.2 seconds, and a tile scrolled away starts nothing new. A
  folder you just opened loads at once.
- **Sixteen at a time.** When Graph says to slow down (429 or 503), everything
  waits as long as it says.
- **Kept on disk** in `~/.cache/omadrive/thumbnails`, named by the file's
  modification time, so an edited photo gets new thumbnails. A file
  OneDrive has no thumbnail for is remembered and not asked for again.

## Stacks

Takes of the same picture show in Preview as one tile, with the best on top and
a count. Photos in a folder stack when each was taken within ten seconds of the
one before, by the time the camera recorded. A stack whose best is still to be
picked has bright edges and a solid **4 ?**; once one photo is ahead of the
others it turns quiet, with **✓ 4**. Files and search results still show every
photo, and S and D on a stack act on its top photo only.

**Stack View** (Enter on a stack, or V on any photo) shows one photo large and
the whole stack in a band below, every photo loaded beforehand so ← and → flip
between them at once. Its keys are always on screen:

| Key | Does |
| --- | --- |
| ← → | the photo before or after, round and round |
| ↑ | vote it up; on one voted out, bring it back in |
| ↓ | vote it out: marked, and moved to the end |
| R | take it out of the stack (the photo itself is untouched) |
| A | add photos: ← → through the rest of the folder, Enter adds one, Shift+Enter its whole stack, Esc is done |
| PgUp PgDn | the folder's previous or next stack |
| Esc | leave |

The band is ordered by votes, then by name.

The choices live in the index's `choices` table and are shared between computers
through `Apps/omadrive/stacks.json` on each account. Saving merges that file
with the choices here, each decision's newer version winning, and writes it back
if it lacks any; so when two computers save at once, the one overwritten notices
and writes again. A file that is missing or damaged never clears a choice, and
one from a newer Omadrive is left alone. The stacks themselves are never stored.

An index from before stacks is listed once more, for the photos' times; nothing
syncs until that is done, a few minutes for 70,000 items.

## Background

Only one Omadrive runs at a time: a second launch hands its request to the
first and exits. `omadrive --background` runs it with no window, which is what
the systemd user service does at login; opening Omadrive from the launcher then
shows the window of the copy already running, and closing that window leaves it
syncing. In that mode Q closes the window, and the menu's **Stop syncing and
quit** ends it.

| Command | Does |
| --- | --- |
| `omadrive [words]` | open the window, with that search made |
| `omadrive --background` | sync without a window |
| `omadrive --conflicts` | open the window on the conflicts |
| `omadrive --sync` | have the running copy check OneDrive now |
| `omadrive --quit` | stop the running copy |

## In the bar

An Omarchy bar widget shows a cloud that turns while Omadrive syncs or checks
OneDrive and carries a dot when something needs you (a conflict, held-back
deletions, an error); it dims when Omadrive isn't running. Clicking it shows
the last sync, anything to settle, and the files that went up or down lately,
grouped into three-minute blocks, with a button to open Omadrive. A right
click checks OneDrive now.

The app writes what the widget shows to `~/.local/state/omadrive/status.json`
whenever it changes and every minute regardless, so a file gone stale means
Omadrive stopped. Uploads and downloads are kept for a month in the index's
`activity` table.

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

Then, once, to sync from login and show it in the bar:

```sh
systemctl --user daemon-reload
systemctl --user enable --now omadrive
ln -sfn ~/.local/share/omadrive/omarchy-plugin ~/.config/omarchy/plugins/omadrive
omarchy-shell shell rescanPlugins
omarchy bar put omadrive.panel --after omarchy.tray
```

Needs Qt 6 (base, declarative), CMake, a C++17 compiler, and `rclone` at run time.
`scripts/look` shows the window offscreen against a throwaway copy of the index
with nothing synced; never point `omarchy agent look app` at the real data, as it
may change HOME. `scripts/i18n-extract.py` rewrites `src/i18n/en.json` from the sources after a
string changes.
