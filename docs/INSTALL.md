# Installing Ferrous

[Packages](#prebuilt-packages) · [First listen](#first-listen) · [Build from source](#run-from-source) ·
[Formats](#formats) · [Data locations](#data-locations)

## Prebuilt packages

Choose a download on the [latest release](https://github.com/Tiaxi/ferrous/releases/latest).
Both packages are for x86_64. The **Assets** section lists the `.rpm`, the `.flatpak`
and their checksums.

| Package | Where it runs | Last.fm scrobbling |
| --- | --- | --- |
| [Fedora RPM](#fedora-rpm) | One RPM for all supported Fedora releases | Included |
| [Flatpak](#flatpak) | Distributions with Flatpak, including Debian, Kubuntu, KDE neon and openSUSE | Unavailable |

Run the commands below in your download folder. Replace `X.Y.Z` with the version you downloaded.

To verify your download, save `SHA256SUMS` from the same release alongside the package.
Check that the command prints `OK` next to your package name before you install it.

```bash
sha256sum --check --ignore-missing SHA256SUMS
```

### Fedora RPM

```bash
sudo dnf install ./ferrous-X.Y.Z-1.x86_64.rpm
```

Launch Ferrous from the application menu to [play your first track](#first-listen).
To update, download the new RPM and run the same command with its file name.

### Flatpak

The Ferrous bundle comes from GitHub. Flatpak gets the KDE runtime from Flathub.
Add Flathub once, then install and launch Ferrous.

```bash
flatpak remote-add --if-not-exists --user flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user ./ferrous-X.Y.Z.flatpak
flatpak run io.github.tiaxi.ferrous
```

If your tracks are in your Music folder, you’re ready for a [first listen](#first-listen).

#### Other library folders

The Flatpak can read and write your Music folder. To grant access to another folder,
quit Ferrous and run this command with the folder’s full path in place of `/path/to/music`.

```bash
flatpak override --user --filesystem="/path/to/music" io.github.tiaxi.ferrous
```

Reopen Ferrous and choose **File › Add Library Folder…**.

#### Updating Ferrous

Download the new bundle and repeat the install command. `flatpak update` keeps the KDE runtime current,
but Ferrous itself needs a new bundle.
Your settings, library and caches stay in `~/.var/app/io.github.tiaxi.ferrous/`, separate from the RPM.

## First listen

To try a single track, choose **File › Open Files…** and select it. To browse your
collection, choose **File › Add Library Folder…**, then double-click an album to play it.

To see both channels of a stereo track as in the [README](../README.md),
open **Settings › Configure Ferrous… › Visualization**.
Set **Channels** to **Per channel** and **Scrolling** to **Centered**.

See [the feature guide](FEATURES.md), [search examples](SEARCH.md#phrases-and-filters)
and [keyboard and mouse controls](SHORTCUTS.md) for more.

## Run from source

Install the [Fedora packages](#fedora-packages) or check the [build dependencies](#build-dependencies) for your distribution.
For Last.fm scrobbling, set up [build credentials](DEVELOPMENT.md#build-and-run) in `build.env` after cloning and before running the launcher.

```bash
git clone https://github.com/Tiaxi/ferrous.git
cd ferrous
./scripts/run-ui.sh
```

The launcher configures CMake, builds the Rust library and the app, then starts Ferrous.
Use `./scripts/run-ui.sh --no-run` to build without launching.

## Build dependencies

### Build and run the app

- Rust (`cargo`, `rustc`), Bash, Ninja, pkg-config and a C++20 compiler.
- CMake 3.29 or newer for the default configuration, which enables tests.
  A [manual build](#manual-build-and-install) with `-DBUILD_TESTING=OFF` needs CMake 3.24 or newer.
- Qt 6.8 or newer with Core, DBus, Gui, Qml, Quick, QuickControls2, Network, Widgets and Concurrent.
- KDE Frameworks 6 Kirigami development files and QML modules, plus KI18n 6.8 or newer.
- The KDE desktop controls style (`kf6-qqc2-desktop-style`) and KDeclarative’s
  `org.kde.kquickcontrols` module (`kf6-kdeclarative`). Ferrous needs both to start.
- GLib/GIO, libdbus and GStreamer 1.26 or newer development libraries, including app, audio and pbutils.
- GStreamer base plugins 1.26 or newer for channel mixing and the plugins for the [formats](#formats) you play.

### Tests and translations

- Qt Test and QuickTest, the Breeze icon theme and Noto Sans.
- Python 3 for the release notes test. It uses only the standard library.
- GNU gettext (`xgettext`, `msgen`, `msgfilter`, `msgfmt`) and the `en_US.UTF-8` locale.
- `flock` from util-linux, `dbus-daemon`, `dbus-run-session`, `dbus-send` and fontconfig’s `fc-match`.
- GStreamer’s good, bad-free and libav plugins. The Rust suite also needs the
  ASF demuxer from ugly-free for WMA.

See [validation](DEVELOPMENT.md#validation) for Rust tools and test commands.
The [CI workflow](../.github/workflows/ci.yml) lists the reference distributions and Rust toolchain.

### Fedora packages

```bash
sudo dnf install git rust cargo cmake ninja-build gcc-c++ \
  pkgconf-pkg-config dbus-devel glib2-devel gstreamer1-devel \
  gstreamer1-plugins-base-devel gstreamer1-plugins-good \
  gstreamer1-plugins-bad-free qt6-qtbase-devel \
  qt6-qtdeclarative-devel qt6-qtquickcontrols2-devel kf6-kirigami-devel \
  kf6-ki18n-devel kf6-qqc2-desktop-style kf6-kdeclarative breeze-icon-theme \
  google-noto-sans-vf-fonts gettext glibc-langpack-en util-linux-core \
  dbus-daemon dbus-tools fontconfig python3
```

Two more plugins enable [additional audio formats](FEATURES.md#supported-formats).
Install both to run the full test suite.

```bash
sudo dnf install gstreamer1-plugins-ugly-free gstreamer1-plugin-libav
```

You can now [run Ferrous from source](#run-from-source).
See [continuous integration](DEVELOPMENT.md#continuous-integration) for the codecs used in CI.

### Optional developer tools

The menu window tests run under KWin (`kwin` on Fedora) when a render node is available.
See [validation](DEVELOPMENT.md#validation) for details.

For screenshots and motion reports, follow the [UI capture setup](../tools/ui-capture/README.md#setup).
The harness has its own dependencies, including GStreamer’s `fakeaudiosink`.
The [release media generator](../tools/ui-capture/README.md#release-media) also uses Inkscape
and Inter. Video export needs FFmpeg with `libx264` and AAC.

## Manual build and install

CMake builds the Rust static library with the `gst` feature automatically.

```bash
cmake -S ui -B ui/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build ui/build
./ui/build/ferrous
```

This installs the executable, desktop entry, AppStream metadata and icons under `~/.local`.

```bash
cmake --install ui/build --prefix "$HOME/.local"
```

Manual CMake and Cargo commands do not load `build.env`. Export any build credentials
in your shell first. The desktop app needs CMake even if you have Cargo installed.

## Local package builds

For Flatpak builds, follow the [packaging guide](../packaging/flatpak/README.md).

On Fedora, install the packaging tools and build dependencies before running the RPM helper.

```bash
sudo dnf install rpm-build appstream desktop-file-utils
sudo dnf builddep packaging/rpm/ferrous.spec
./scripts/build-rpm.sh
```

Use `./scripts/build-rpm.sh --install` to install the package after building it.

The helper packages the current working tree, vendors the crates listed in `Cargo.lock`,
checks the desktop entry and AppStream metadata, and runs package tests.
Look for the RPMs in `dist/rpm/RPMS/`. Fetching crates may need network access.
The package build itself runs offline and allows compiler warnings.

### Choose the Rust toolchain

Release builds use Fedora’s Rust toolchain. A local build requires Fedora’s `rust` and
`cargo` packages, but CMake uses `$CARGO` or the first `cargo` on your path.
If it finds none, it also checks Cargo’s own bin directory.

If rustup comes first on your path, you can select the Fedora toolchain explicitly.

```bash
rustup toolchain link fedora /usr
RUSTUP_TOOLCHAIN=fedora ./scripts/build-rpm.sh
```

## Formats

The Flatpak includes its own codecs. The RPM and source builds use your system’s
GStreamer plugins. See [supported formats](FEATURES.md#supported-formats) for
codec requirements and limits on tag editing. The Good plugins
(`gstreamer1-plugins-good`) read Matroska, WebM, MP4, MOV and AVI containers.
You need a decoder for the audio track you choose. No video decoder is required.

## Data locations

The RPM and source builds use the directories below when you haven’t set the XDG
variables. The Flatpak keeps its own copies in `~/.var/app/io.github.tiaxi.ferrous/`,
under `data`, `config` and `cache`.

| Folder | Files |
| --- | --- |
| `$XDG_DATA_HOME/ferrous` (usually `~/.local/share/ferrous`) | `library.sqlite3` holds the library and waveform cache. `diagnostics.log` records activity and errors. |
| `$XDG_CONFIG_HOME/ferrous` (usually `~/.config/ferrous`) | `settings.txt` holds preferences, window layout and shortcuts. `session.json` holds the queue, library view and playback state. `lastfm_queue.json` holds pending scrobbles. |
| `$XDG_CACHE_HOME/ferrous` (usually `~/.cache/ferrous`) | `embedded_covers` holds extracted artwork. `mpris_art` holds links to covers for desktop media controls. |

Last.fm session keys live in the system keyring.

- **Recovery.** A damaged database is kept in `library.sqlite3.damaged-<UTC time>/`.
  An unreadable scrobble queue is kept as `lastfm_queue.json.corrupt`.
  SQLite’s `-wal` and `-shm` files are normal while Ferrous runs.
- **Cover cache.** Scans remove unreferenced embedded pictures from the cache.
  Ferrous keeps the four newest media control links. Removing older links leaves the original images intact.
