<div align="center">
  <img src="assets/ps3/ICON0.PNG" alt="FPKGi+ for PS3" width="320" height="176">

  A package browser and downloader for the PlayStation 3: your content lists, with covers, details and a download queue, handed to the XMB's own installer.

  <p>
    <img alt="Platform" src="https://img.shields.io/badge/PS3-HEN%20%2F%20CFW-003791">
    <img alt="Version" src="https://img.shields.io/badge/version-01.00-2e7d32">
    <img alt="Content lists" src="https://img.shields.io/badge/lists-PKGi%20%7C%20FPKGi%20JSON-6a4bd8">
    <img alt="Status" src="https://img.shields.io/badge/status-early%20release-c77d00">
    <a href="LICENSE"><img alt="Licence" src="https://img.shields.io/badge/licence-GPLv3-blue"></a>
  </p>

  <a href="docs/DETAILS.md">How it works</a> ·
  <a href="NOTICE">Licence and credits</a> ·
  <a href="#building-from-source">Building from source</a>
</div>

<br>

FPKGi+ is a package browser and downloader for PS3 consoles running HEN or CFW. Point it at your own content lists, browse them with cover art and game details, download PKGs to the console or a USB drive, and send them to the XMB to install. It reads PKGi-PS3's lists as they are, as well as FPKGi's content-list format, and is inspired by [PKGi](https://github.com/bucanero/pkgi-ps3) by bucanero.

> [!IMPORTANT]
> **FPKGi+ does not include any games or PKGs.** Everything it shows comes from content lists that you add yourself, and you are responsible for having the right to download and install whatever those lists point to.

> [!WARNING]
> **Early release.** FPKGi+ runs on the test console: it downloads to the console and to FAT32 and exFAT drives, hands packages to the XMB's installer, and creates licences from list RAPs (titles installed this way have launched). NTFS drives have not yet been tested with a real drive. See [How FPKGi+ works](docs/DETAILS.md).

## Screenshots

<table>
  <tr>
    <td><a href="docs/screenshots/store-grid.png"><img src="docs/screenshots/store-grid.png" alt="A store tab: PS3 games with their covers, and the selected title's details beside them"></a></td>
    <td><a href="docs/screenshots/game-details.png"><img src="docs/screenshots/game-details.png" alt="A game's page: its overview from the PlayStation Store, licence, size, release date, publisher and genre, with Download, Download in background and Pictures"></a></td>
  </tr>
  <tr>
    <td align="center">Browse your lists by platform, with covers</td>
    <td align="center">Each game's page, with its details and pictures</td>
  </tr>
  <tr>
    <td><a href="docs/screenshots/downloads.png"><img src="docs/screenshots/downloads.png" alt="The Downloads tab: finished packages ready to install, where each is saved, and the console's free space"></a></td>
    <td><a href="docs/screenshots/settings.png"><img src="docs/screenshots/settings.png" alt="Settings: download destination, connections, content sources, Cache images and info, theme"></a></td>
  </tr>
  <tr>
    <td align="center">Downloads, with the free space where they are saved</td>
    <td align="center">Settings</td>
  </tr>
</table>

## Features

- **Catalogue tabs:** PS3, PS2, PS1, PSP, DLC, Themes, Avatars and Demos, then Downloads and Settings. The games list is split by platform, and each title is shown in its own platform's case. A tab only appears when its content list has entries.
- **PKGi lists work as they are:** on first launch FPKGi+ imports PKGi-PS3's databases and list addresses. PKGi itself is not changed.
- **Every PlayStation format the PS3 installs:** PS3, PS2, PS1 Classic and PSP (games and minis) packages, DLC, themes and avatars. PS1 and PSP titles come in the PSP's own package format, which FPKGi+ reads too.
- **Downloads:** resumable downloads with up to 8 connections each, to the console or a USB drive (FAT32, NTFS or exFAT). Move downloads up and down the queue with L2 / R2; the queue survives closing the app. The free space of the destination (and of the console) is shown, and checked before each download starts.
- **Background downloads:** hand a package to the PS3's own Download Manager, as PKGi's background mode does, so it downloads while FPKGi+ is closed. See [Background downloads](#background-downloads).
- **Send to XMB:** a downloaded PKG goes to the console's own installer, the way PKGi does it. It stays on the Downloads tab as **Waiting in XMB** until you install it.
- **Licences (RAP/RIF):** a list's RAP is saved and turned into a signed RIF for the console's activated account, as PKGi-PS3 does. When a list has no RAP, FPKGi+ looks for a licence you already have. See [Licences](#licences).
- **Avatar and theme pictures:** they are no longer on any online store, so FPKGi+ reads each one out of its package with range requests (about 100 KB for an avatar), using its own NPDRM (EDAT) decrypter.
- **Game details:** overview, publisher, release date, genre, players and age rating from the PlayStation Store, found by the list's content ID and cached for offline use. Only the details that are known are shown. Covers come from the list, else [GameTDB](https://www.gametdb.com) by title ID, else [libretro-thumbnails](https://github.com/libretro-thumbnails) box art by name (most PS1, PS2 and PSP titles), else the PlayStation Store's square cover.
- **Cache images & info** (Settings): fetches the details, covers and screenshot thumbnails of every title, or of one tab, in the background, so pages open without waiting. It holds back while you use the controller. About 15 KB a title (roughly 250 MB and 4-5 hours for 17,500 titles); XMB-background thumbnails are optional. Already cached titles are skipped, so it can be stopped and started again. A bar under the header shows its progress from every tab.
- **Pictures:** each game's page shows its own XMB background, read out of its package with range requests, and in-game screenshots from [libretro-thumbnails](https://github.com/libretro-thumbnails) where it has them (mostly disc releases, and PS1, PS2 and PSP titles). Browse them full screen with **Pictures**. The PlayStation Store has no screenshots for PS3 titles.
- **Unlock keys:** when a game's list row supplies no licence (RAP `MISSING`, empty or `NOT REQUIRED`) and the DLC list has its unlock key ("Unlock Key", "Full Game Unlock", 解除キー), the key is downloaded with the game (keys whose own row has no RAP either are skipped: they would unlock nothing). The game's page names it.
- **Long names** scroll sideways on the selected item and on the details page instead of being cut off.
- **About pages:** Settings > About FPKGi+ has pages you flip with Left/Right: About, the update log (one page per release, from `assets/changelog.txt`) and Credits.
- **Two themes:** Modern and Retro arcade.

## Requirements

- A PS3 running HEN or CFW (Evilnat, Cobra or similar).
- A network connection for web content lists, downloads, cover art and game details.

## Installing

1. Download `UP0001-FPKP30000_00-FPKGIPLUSPS30000.pkg` from the [releases](https://github.com/jw-notes/FPKGiPLUS-PS3/releases), or build it (see [Building from source](#building-from-source)).
2. Copy it to a USB drive or to `/dev_hdd0/packages/` over FTP, and install it from **Game > Package Manager > Install Package Files**.
3. Start **FPKGi+** from the XMB's **Network** column, next to PKGi.

## Updating FPKGi+

In **Settings > Software update**, FPKGi+ checks for a newer release and can download it to `/dev_hdd0/packages/FPKGiPlus-update.pkg`. Its size and SHA-256 checksum are checked against the release. Close FPKGi+, then install the update from **Package Manager > Install Package Files**. FPKGi+ never installs its own update while it is running, and Send to XMB refuses an FPKGi+ package.

Releases come from [jw-notes/FPKGiPLUS-PS3](https://github.com/jw-notes/FPKGiPLUS-PS3/releases).

## Installing what you download

- **Send to XMB** (Cross on a finished download) moves the PKG into the console's internal package folder and adds an install task. The XMB then lists it as **★ Install "name"** under **Game > ★ Package Manager > ★ PlayStation™Network Content**. Install it from there; the title then appears under **Game**.
- Until it is installed, the package stays on the **Downloads** tab as **Waiting in XMB**. **Options > Delete PKG waiting in the XMB** removes it.
- A PKG on an NTFS or exFAT drive is first copied to `/dev_hdd0/packages/` (the XMB cannot read those drives). The copy on the drive stays.
- Installed titles are recognised by their folder in `/dev_hdd0/game/`, and get a tick in the catalogue. Installed PSN titles can be launched from FPKGi+ (CFW).
- Installed games are deleted from the XMB (select the game, **Triangle > Delete**): the XMB keeps its own record of what it installed, and only its Delete removes that record with the files. **Options > Delete installed game** in FPKGi+ explains this.

## Background downloads

**Download in background** (on a title's page) writes a download task for the PS3's own Download Manager, as PKGi's background mode does. It needs a list that gives the content ID (PKGi lists do) and an `http://` link.

- As with PKGi, the console only picks up new background downloads when it starts: **restart the PS3** after adding them.
- It then downloads them without FPKGi+ running, and lists each finished one with the other packages waiting to be installed (**Game > ★ Package Manager > ★ PlayStation™Network Content**).
- **Options > Remove from the XMB's downloads** cancels one that has not finished. FPKGi+ only removes its own tasks, never the console's.

## Licences

PSN content needs a licence: a RAP key, turned into a RIF for the account that plays it. FPKGi+ follows PKGi-PS3 here.

- A list's 32-digit hexadecimal RAP is saved as `/dev_hdd0/exdata/<content-id>.rap`, and a signed RIF is made in the first activated user's `/dev_hdd0/home/<user>/exdata/`, using that user's existing `act.dat` and the console's ID. This happens for ordinary and background downloads and when sending to the XMB.
- If no account on the console is activated, the RAP is kept and FPKGi+ says that the RIF was skipped.
- `NOT REQUIRED` in a list means the content needs no licence.
- **When the RAP is `MISSING` or empty**, FPKGi+ looks for a licence you already have, matching the exact content ID:
  - `.rap` files in `/dev_hdd0/exdata`, in the users' `exdata` folders, in `exdata` on USB drives and in `/dev_hdd0/game/PS3XPLOIT/USRDIR`;
  - `rap.bin` archives in those folders;
  - existing RIFs, read with the `act.dat` of the account that owns them;
  - a separate RAP link, if the list gives one.

  A licence found this way is used as if the list had supplied it, and recorded in `/dev_hdd0/exdata/FPKGi_Plus_PS3-recovery.json`. If none is found, the package still downloads and installs, with a warning that it may not run without its licence. The title's details show whether a licence is available.
- Malformed RAPs or content IDs are reported as errors. An existing licence that differs is never overwritten, and no activation or account files are created or changed.

## Adding content

FPKGi+ shows nothing until you give it **content lists**: files that list packages and where to download them. Use any one of these three ways.

### 1. You already use PKGi: nothing to do

The first time FPKGi+ starts, it copies PKGi-PS3's lists (`pkgi_games.txt`, `pkgi_dlcs.txt`, `pkgi_demos.txt`, `pkgi_themes.txt` and `pkgi_avatars.txt`) and the web addresses from PKGi's settings. PKGi itself is not changed.

This happens only once. If PKGi's lists change later, copy the new files over yourself (see [way 3](#3-copy-list-files-to-the-console)).

### 2. Download the lists from the web

1. Open **Settings > Content sources**.
2. Pick a tab and enter the address of its list. The **PS3** entry is the games list: its PS2, PS1 and PSP titles and demos go to their own tabs.
3. **Populate via web** turns on by itself. FPKGi+ then downloads the lists each time it starts, and uses the last copy when it is offline.

For example, the [pkgi-ps3-nopaystation](https://github.com/jy95/pkgi-ps3-nopaystation) lists:

| Content sources entry | Address |
| --- | --- |
| PS3 | `https://github.com/jy95/pkgi-ps3-nopaystation/releases/download/latest/pkgi_games.csv` |
| DLC | `https://github.com/jy95/pkgi-ps3-nopaystation/releases/download/latest/pkgi_dlcs.csv` |
| Demos | `https://github.com/jy95/pkgi-ps3-nopaystation/releases/download/latest/pkgi_demos.csv` |
| Themes | `https://github.com/jy95/pkgi-ps3-nopaystation/releases/download/latest/pkgi_themes.csv` |
| Avatars | `https://github.com/jy95/pkgi-ps3-nopaystation/releases/download/latest/pkgi_avatars.csv` |

### 3. Copy list files to the console

1. Connect to the PS3 over FTP (webMAN MOD's FTP server, for example) and open `/dev_hdd0/game/FPKP30000/USRDIR/data/ContentJSONs/`.
2. Copy your lists there, named like this:

   | File | Tab |
   | --- | --- |
   | `pkgi_games.txt` | PS3 (its PS2, PS1 and PSP titles and demos go to their own tabs) |
   | `pkgi_dlcs.txt` | DLC |
   | `pkgi_demos.txt` | Demos |
   | `pkgi_themes.txt` | Themes |
   | `pkgi_avatars.txt` | Avatars |

3. In FPKGi+, choose **Settings > Reload content lists**.

A tab only appears once its list has entries.

### Making your own lists

FPKGi+ reads three formats, and works out which one a file is from what is in it, not from its name:

- **PKGi's tab-separated format** (NoPayStation's files). The `RAP` column gives the licence, and a `RAP URL` or `Download .RAP file` column a separate RAP link.
- **PKGi-PS3's semicolon format** (content ID; flags; name; description; RAP; URL; size; checksum). The fifth field is the RAP.
- **FPKGi's content-list format** (`DATA` JSON). Each key in `DATA` is the PKG's download URL:

```json
{
  "DATA": {
    "https://example.com/files/MyGame.pkg": {
      "title_id": "NPUB30000",
      "content_id": "UP0000-NPUB30000_00-0000000000000000",
      "rap": "00112233445566778899AABBCCDDEEFF",
      "name": "My Game",
      "size": 12345678,
      "region": "USA",
      "release": "2026-01-01",
      "cover_url": "https://example.com/covers/NPUB30000.png"
    }
  }
}
```

`title_id`, `name` and `size` are required; entries without them, or without a download link, are skipped. `content_id`, `rap` and `rap_url` are optional and used for licences and background downloads. These optional detail fields are also read: `description`, `developer`, `publisher`, `genres`, `players`, `languages`, `rating` and `release_date` (`YYYY-MM-DD`, `YYYY-MM` or `YYYY`).

A list in FPKGi's JSON format can also be copied to the console under FPKGi's names: `GAMES.json`, `DLC.json`, `DEMOS.json`, `THEMES.json` or `AVATARS.json`, and `PS1.json`, `PS2.json` or `PSP.json` for a separate list of those. When a tab has both a `.json` and a `pkgi_*.txt` file, the `.json` file is used.

To add or correct a title's details without editing its list, create `metadata.json` in `/dev_hdd0/game/FPKP30000/USRDIR/data/`, keyed by title ID:

```json
{
  "NPUB30000": {
    "description": "A description of the game.",
    "release_date": "2010-05-04",
    "developer": "Developer name",
    "publisher": "Publisher name",
    "genres": ["Adventure", "Puzzle"],
    "players": "1 player"
  }
}
```

## Controls

| Where | Button | Action |
| --- | --- | --- |
| Everywhere | L1 / R1 | Previous / next tab |
| Catalogue | Cross | Open the title |
| | Start | Add to the download queue |
| | Square | Search |
| | Triangle | Sort and filter |
| | Circle | Quit |
| Title details | Cross | The selected button: Download, Download in background, Launch |
| | Start | Title options: find game info, delete the installed title, delete the downloaded PKG or the one waiting in the XMB |
| | Up / Down | Scroll the details |
| Downloads | Cross | Pause or resume the selected download; Send to XMB a finished one |
| | Square | Stop (the partial file is kept), or delete the file |
| | Triangle | Clear finished entries (their PKGs are kept) |
| | L2 / R2 | Move the selected waiting download up / down the queue |
| | Select | Back to the top |
| About | Left / Right (or L1 / R1) | Previous / next page |
| | Up / Down | Scroll the page |

## Settings

| Setting | What it does |
| --- | --- |
| Download destination | **Console** (`/dev_hdd0/packages/`) or **USB drive** (the drive's top folder). If several drives are connected, you choose one. |
| Connections per download | 1–8 parallel connections (default 4). |
| Content sources | The content-list URL for each category. Leave a URL empty to use local files. |
| Populate via web | Use the web URLs instead of local files. |
| Reload content lists | Reloads all lists. |
| Cache images & info | Downloads the details, covers and thumbnails of every tab or one tab in the background, with progress bars; select it again to stop. |
| Theme | Modern or Retro arcade. |
| Debug logging | Writes more detail to the log file (always on in pre-release builds). |
| Software update | Checks for a newer FPKGi+ and downloads it. See [Updating FPKGi+](#updating-fpkgi). |
| About FPKGi+ | Pages (Left / Right): about the app, the update log, credits. |

## USB drives

The PS3 reads only FAT32 drives itself. FPKGi+ also mounts **NTFS** drives (MBR or GPT) with [libntfs_ext](https://github.com/Estwald/libntfs_ext) and **exFAT** drives with [FatFs](https://elm-chan.org/fsw/ff/) as they are plugged in, and downloads to them like any other USB drive.

- NTFS writing is experimental in libntfs_ext. Quit FPKGi+ before unplugging an NTFS drive (FPKGi+ unmounts it cleanly when it closes), and check it with Windows' `chkdsk` now and then.
- A Windows drive left hibernated (Fast Startup) is only read, never written, so it is not offered for downloads. Shut Windows down fully, or turn Fast Startup off, before moving the drive.
- Drives up to 2 TB.

## Files on the console

Everything is kept in `/dev_hdd0/game/FPKP30000/USRDIR/data/`:

| Path | Contents |
| --- | --- |
| `config.json` | Settings and content-source URLs |
| `ContentJSONs/` | Local, imported and cached content lists |
| `Covers/` | Cached cover art, avatar and theme pictures |
| `metadata.json` | Your own title details (optional) |
| `Info/` | Cached game details and picture links, by content ID (256 zlib-compressed files) |
| `Screenshots/` | Cached pictures: thumbnails, and full-screen copies of pictures you opened |
| `OpenMedia/` | libretro-thumbnails name lists with their match keys (`.idx`, kept 30 days) |
| `download-queue.json` | The saved download queue |
| `pending-installs.json`, `cleared-downloads.json` | Downloads sent to the XMB, and finished entries you cleared |
| `fpkgi-plus.log`, `fpkgi-plus.prev.log` | Logs from this run and the previous one |
| `crash.log` | Written if the app crashes |

Downloads go to `/dev_hdd0/packages/` (or a USB drive's top folder); licences to `/dev_hdd0/exdata/` and the users' `exdata` folders. If you report a problem, please attach `fpkgi-plus.log` (and `crash.log` if there is one).

## Building from source

The PS3 build runs in a Docker image with the ps3dev toolchain (nightly-2026-07-26, PPU GCC 7.2.0), tagged `jellyfin-ps3-build:2026-07-26` on this machine. Set `PS3_IMAGE` to use another image name.

```sh
tools/build-ps3.sh          # dist/ps3/UP0001-FPKP30000_00-FPKGIPLUSPS30000.pkg
tools/build-ps3.sh clean
```

Add `JOBS=2` if Docker drops the container during the build. The version is set in `version.json` and `sfo.xml`.

The host build (`make host`) is a desktop build for development. Run it in Linux or WSL with mbedTLS development headers and library installed (`libmbedtls-dev` on Debian-derived systems; mbedTLS 2.28 or 3.6).

How downloads, installs, licences, game pages and connections work is in [docs/DETAILS.md](docs/DETAILS.md).

## Credits and licence

FPKGi+ is free software under the [GNU GPL v3](LICENSE), with additional attribution terms in [NOTICE](NOTICE).

- The PS3 port of [FPKGi+ for PS4](https://github.com/jw-notes/FPKGiPLUS-PS4), based on [Librarian](https://github.com/jw-notes/Librarian) by jw-notes.
- Inspired by [PKGi](https://github.com/bucanero/pkgi-ps3) by bucanero, the original package installer. Supports FPKGi's content-list format. XMB tasks and RAP/RIF support are adapted from PKGi-PS3, with licence conversion by flatz/PS3XploitTeam. RIF signing uses mbedTLS under Apache-2.0.
- The NPDRM (EDAT) decrypter for avatar and theme pictures is FPKGi+'s own, by jw-notes.
- NTFS drives: [libntfs_ext](https://github.com/Estwald/libntfs_ext) by Estwald, after NTFS-3G and libntfs-wii. exFAT drives: [FatFs](https://elm-chan.org/fsw/ff/) by ChaN.
- HTTPS: [libcurl](https://curl.se) with [mbedTLS](https://www.trustedfirmware.org/projects/mbed-tls/) and zlib from the toolchain's portlibs, as PKGi-PS3 uses.
- Built with [PSL1GHT](https://github.com/ps3dev/PSL1GHT) and the ps3dev toolchain.
- Game details from the PlayStation Store. Screenshots and box art from [libretro-thumbnails](https://github.com/libretro-thumbnails). Cover art from [GameTDB](https://www.gametdb.com).
- Third-party libraries, fonts and certificates are listed in [NOTICE](NOTICE); their licences ship in the package's `USRDIR/licenses/` folder.

FPKGi+ is not affiliated with or endorsed by Sony Interactive Entertainment. No games or PKGs are included or distributed with this app.
