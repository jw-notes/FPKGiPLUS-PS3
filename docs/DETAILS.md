# How FPKGi+ works

This page covers how FPKGi+ for PS3 handles downloads, installs, licences, game pages, updates and secure connections. For setup and everyday use, see the [README](../README.md).

FPKGi+ does not include any games or PKGs. Everything described here acts on content lists and files that you supply.

## Downloads

### Resuming

Downloads resume with HTTP byte ranges, and a partial download is only continued from the same version of the remote file. The server's `ETag` and/or `Last-Modified` and the file size are saved with the resume data (`<file>.pkg.part.meta` for one connection, inside `<file>.pkg.part.chunks` for several). They are sent back as `If-Range` with every range request and compared with every answer.

If the file changed on the server, before a resume or during a download, the partial data is discarded and the download starts again. Old and new bytes are never mixed, and the finished entry says the file was restarted. Some cases cannot detect a same-size replacement:

- A weak `ETag` is not sent in `If-Range` (`Last-Modified` is used instead), but it is still compared.
- A server that sends neither validator is resumed on the file size alone.
- Mirrors of one file that report different validators are treated as a change, which costs a restart rather than risking a mixed file.

### Free space

Before a download starts or resumes, FPKGi+ checks the free space at its destination. The space needed is the size reported by the server, less the bytes already saved by every connection, plus a 16 MB reserve. If that does not fit, the download stops with **Not enough free space**, showing how much is still to download, how much is free and how much to free. The partial download is kept, and **Retry** continues it.

Free space is read from the system for the internal hard disk and FAT32 drives, and from FPKGi+'s own drivers for NTFS (libntfs_ext) and exFAT (FatFs) drives. The Downloads heading shows the destination's free space, and when saving to a USB drive, the console's as well (Send to XMB copies there). If free space cannot be read, the download is never blocked, and Downloads shows **free space not reported**.

### The queue

Downloads run one at a time, top down. **L2** and **R2** on the Downloads tab move the selected waiting download (queued or paused) up or down among the other waiting ones; the one downloading and finished ones keep their place.

Queued, paused and running downloads are saved in order to `download-queue.json`, with each title's details and destination, and written atomically. On the next launch:

- Each entry is checked (address, title, destination, expected file name). Unusable entries are dropped, and an unreadable file is set aside as `download-queue.json.bad`.
- Queued downloads continue once the catalogue has loaded. Paused ones stay paused.
- A download that was running when the app closed or crashed comes back **Paused**, labelled *Interrupted when FPKGi+ closed*. **Resume** continues it.
- A download whose USB drive is not connected is **Paused**, labelled *USB drive N is not connected*. Nothing is written to the empty mount point, and the download is never moved to the console or another drive.

Failed and stopped downloads are not saved in the queue, but their partial files remain listed in Downloads and can be continued from there.

### Destinations

Console downloads go to `/dev_hdd0/packages/`, and USB downloads go to the selected drive's top folder. Custom paths are not offered. Changing the destination only affects new downloads; queued and paused jobs keep the destination they were queued with, including across restarts. In USB mode, FPKGi+ waits for a drive instead of writing to the console.

### Stopping and deleting

**Stop** keeps the partial download. **Downloads > Square > Delete file**, or the title's **Options > Delete partial download**, removes the PKG, partial files, resume data and queue entry together. Files still in use by a transfer or an install are protected. A PKG whose size does not match is never offered as complete and cannot be installed.

## Installing

FPKGi+ hands every package to the console's own installer, as PKGi-PS3 does; it never unpacks packages into `/dev_hdd0/game` itself (the XMB would not list a title installed that way).

- **Send to XMB** (Cross on a finished download) reads the PKG's header, prepares its licence (see the README's *Licences*), moves the PKG into the console's internal package folder (`/dev_hdd0/vsh/game_pkg/`) and adds an install task. The XMB lists it under **Game > ★ Package Manager > ★ PlayStation™Network Content**, where you install it.
- A PKG on an NTFS or exFAT drive is copied to `/dev_hdd0/packages/` first (the XMB cannot read those drives); the copy on the drive stays.
- Until it is installed, the package stays on the Downloads tab as **Waiting in XMB**; **Options > Delete PKG waiting in the XMB** removes it.
- A title counts as installed when its folder in `/dev_hdd0/game/` holds its files. Installed games are deleted from the XMB (**Triangle > Delete**): the XMB keeps its own record of what it installed, and deleting only the folder would leave the title listed with a blank icon, so FPKGi+ only explains how.

### Licences on Cobra

On Cobra firmware, opening a RIF's normal path (`/dev_hdd0/home/<user>/exdata/<content-id>.rif`) can make Cobra create one there. FPKGi+ therefore checks, reads and writes RIFs through Cobra's raw path (a leading `//`), and reads the file back after writing it; only if that fails does it write through the normal path. A licence that already exists and differs is never overwritten. If a licence cannot be prepared, the download does not start, and the reason is written to the log (`downloads: ... not started: ...`).

## Launching

Installed PSN titles (title IDs starting `NP`) can be started from their page: FPKGi+ saves the download queue, closes and runs the title's `USRDIR/EBOOT.BIN`. Disc games' folders hold only their updates, so they are started from the XMB with the disc.

## Homebrew

The PS3 build ships no homebrew list: the PS4's built-in list is of PS4 packages. The Homebrew tab appears once you add a homebrew content list. Homebrew is never looked up on the PlayStation Store.

## App updates

About 30 seconds after starting, FPKGi+ asks GitHub for the latest release of `jw-notes/FPKGiPLUS-PS3` (https://github.com/jw-notes/FPKGiPLUS-PS3) and compares its tag with the running version. **Settings > Software update** shows the result, and selecting it checks again straight away. When a newer release has a `.pkg` attached, **Download** saves it to `/dev_hdd0/packages/FPKGiPlus-update.pkg`. The file is accepted only if its size matches the release and its SHA-256 matches the digest GitHub publishes for the file; otherwise it is deleted.

FPKGi+ never installs its own package. Every install path (Send to XMB, and installs from a link) refuses a package whose title ID, or whose header content ID, is FPKGi+'s (`FPKP30000`). Close the app and install the update from **Package Manager > Install Package Files**.

## Game details

When a title is opened for the first time, its details and pictures are looked up in the background:

- **PlayStation Store:** the list's content ID in its region's store (UP: USA, EP: Europe, JP: Japan, HP: Asia, KP: Korea). If that product is gone, the same title ID is tried (a demo is never taken for a game), then the name without the list's tags ("Starhawk (US)" is searched as "Starhawk"), keeping to PS3 listings; only release words such as *HD*, *Full Game* or *Edition* may differ. Overview, publisher, release date, genre, players and age rating are kept. Use **Options > Find game info** to pick a store product yourself.
- **Screenshots:** the store has none for PS3 titles, so in-game screenshots and title screens come from [libretro-thumbnails](https://github.com/libretro-thumbnails), matched by name and region (PS3, PS1, PS2 and PSP folders). Its name lists are cached in `OpenMedia/` for 30 days. Nothing else is used: a wrong picture is worse than none.
- **Artwork:** the package's own XMB background (PIC1.PNG), read from the list's link with range requests (its file table, then the picture in one request). It needs no licence.

Everything found is saved by content ID (a game and its add-ons share a title ID) in `Info/`: 256 files, each a zlib-compressed JSON object, so details for 20,000 titles take a few MB and only the file of the title being shown is read (the last four are kept in memory). They are not loaded at startup: kept for every title they would not fit in the PS3's memory. A `store-metadata.json` from an earlier build is moved into `Info/` once. A title the store answered for is not looked up again; when the store cannot be reached or refuses requests, it is asked again on a later visit. Homebrew is not looked up. Fields in `metadata.json` take priority over looked-up ones. Details saved by earlier builds in `wikidata-metadata.json` are not read.

Pictures are cached in `Screenshots/` at the size they are drawn, so the PS3 never scales or copies them while drawing: thumbnails at 395 x 222 (JPEG quality 80, made without keeping a full-size copy), and a 1600 x 900 copy only of pictures opened in the gallery. While less than 32 MB of memory is free, full-size pictures and XMB-background thumbnails are not loaded (the page shows "This picture could not be loaded" instead of the app running out of memory).

## Covers

A list title without a cover gets one from, in turn: [GameTDB](https://www.gametdb.com) by title ID (mostly disc games), [libretro-thumbnails](https://github.com/libretro-thumbnails) box art matched by name and region (about 9,500 PS1, 8,500 PS2 and 1,800 PSP covers, few PS3), and the PlayStation Store's square 240 x 240 picture for the content ID. Covers are kept in `Covers/` as JPEGs about 14 KB each, under the same file names as before the later sources were added.

## Cache images & info

**Settings > Cache images & info** fetches, for every tab or one chosen tab, each title's details, cover and screenshot thumbnails in the background, five titles at a time, while FPKGi+ is open. Its threads wait while the pad is in use (until 1.5 s after the last press) and while less than 32 MB of memory is free, so browsing stays smooth. Its store lookup is the quick one (content ID, then title ID in the title's own store); a title not found that way is marked `quick_checked` and gets the full lookup when its page is opened. Thumbnails of the packages' XMB backgrounds are off by default (the menu's **XMB background thumbnails**): each needs a 1-2 MB download and a 1920 x 1080 PNG decode, so pages make their own when opened. Full-screen pictures are not fetched (about 200 KB each; the gallery fetches them when opened). Measured on the console with three threads: 1.5 s a title; with five, roughly 4-5 hours and about 250 MB for 17,500 titles (longer while you browse, more with backgrounds); the dialog shows the estimate and the free space first. While it runs, a thin bar along the bottom of the header fills from every tab, and the Settings row shows a bar, the count and the time left. Titles already cached cost no requests, so a stopped run continues where it was. Titles are copied from the catalogue 50 at a time and details written in batches of 25, so the run holds little memory. It stops when less than 1 GB is free, and waits when the PlayStation Store asks it to slow down. The Settings row shows its progress and the time left; selecting it again stops it.

The details page shows only what is known. Up to six pictures appear under the facts; **Pictures** shows them all full screen (Left/Right or L1/R1 to browse).

## Unlock keys

Some PSN games ship as a trial package that an unlock key (a small add-on) turns into the full game. When a game's list row supplies no licence (RAP `MISSING`, empty, `NOT REQUIRED` or not 32 hex digits, and no RAP link), FPKGi+ looks in the DLC list for an unlock key with the same title ID: a name with "Unlock Key", "Unlock License", "Full Game Unlock", "Full Version Unlock", "Trial Unlock", "unlock exdata/edat" or 解除キー, but not a character unlock or an item pack. Downloading the game (directly or in the background) adds the key too, unless it is already downloaded or queued, or its own row has no RAP either (then it would unlock nothing: 16 of the 239 keys in the PKGi DLC list). The game's page lists it as **Unlock key**. A game with a RAP in its list gets no key.

## About and the update log

**Settings > About FPKGi+** shows pages, flipped with Left/Right (or L1/R1) and scrolled with Up/Down: About, then one page per release from `assets/changelog.txt` (shipped in `USRDIR/assets`), newest first, then Credits. In that file, a line `# 01.00` (optionally with a date: `# 01.00 · 2026-11-29`) starts a release; the lines under it are its notes, and those starting `- ` are shown as bullets. Editing the file is enough: nothing is built from it.

## Long names

Text too long for its space ends in "..." except on the selected item (a store tile, a list row, a Downloads row, a menu entry) and on the details page, where it scrolls sideways: a pause of 1.5 s at its start, then round and round. On the PS3, redraws the pad did not cause are limited to 4 a second, so the scrolling moves in steps there.

## Secure connections

HTTPS goes through libcurl with mbedTLS (from the toolchain's portlibs, as PKGi-PS3 uses), because the firmware's own TLS cannot reach GitHub or jsDelivr. Certificate and hostname checks are always on, against the Mozilla CA bundle shipped in the package (`assets/cacert.pem`, MPL 2.0). Only when curl's TLS layer itself fails does a request fall back to the firmware's HTTP library, with a watchdog that aborts transactions that stall. Plain `http://` (most PSN package links and Sony's picture servers) goes through FPKGi+'s own socket code: the firmware's HTTP library never returned for a plain download on hardware.

The two compatibility certificates in the package (`godaddy-secure-g2.pem`, `letsencrypt-gen-y.pem`) are pinned by fingerprint and checked before each release; where each came from is recorded in `licenses/*-SOURCE.txt`. Certificates are never fetched or accepted at run time to recover from a TLS error.

## USB drives

The PS3 reads FAT32 drives itself (`/dev_usb000` to `/dev_usb007`). FPKGi+ also mounts NTFS drives (MBR or GPT) with [libntfs_ext](https://github.com/Estwald/libntfs_ext) and exFAT drives with [FatFs](https://elm-chan.org/fsw/ff/) as they are plugged in, checking the ports every 3 seconds and unmounting a drive when it is removed and when FPKGi+ closes. With one drive connected it is used automatically; with several, you choose. A Windows drive left hibernated (Fast Startup) is mounted read-only and not offered for downloads.
