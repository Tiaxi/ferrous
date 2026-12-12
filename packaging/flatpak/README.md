# Flatpak

`io.github.tiaxi.ferrous.yml` builds Ferrous as a Flatpak on KDE's runtime, from the checkout it is in. The
[Flatpak workflow](../../.github/workflows/flatpak.yml) builds, lints and smoke-tests it, and the
[release workflow](../../.github/workflows/release.yml) runs that workflow on the tagged commit and attaches its
bundle, `ferrous-X.Y.Z.flatpak`, to the release. [INSTALL.md](../../docs/INSTALL.md#flatpak) says how to install it.

| File | What it is |
| --- | --- |
| `io.github.tiaxi.ferrous.yml` | The manifest. It builds the checkout it is in. |
| `cargo-sources.json` | The crates that `Cargo.lock` lists, which the build vendors offline. Generated. |
| `update-cargo-sources.sh` | Regenerates `cargo-sources.json`. |
| `lint-exceptions.json` | The `flatpak-builder-lint` checks that do not apply outside Flathub. |
| `smoke-test.sh` | Starts the installed Flatpak headless on a private bus and checks that it plays, exports MPRIS and quits. |

## Building

As your user, add the `flathub` remote, which has KDE's runtime and SDK, and install the Flatpak builder, which
brings `flatpak-builder-lint`:

```bash
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user flathub org.flatpak.Builder
```

From the repository root, build, install for your user and run it:

```bash
flatpak run org.flatpak.Builder --user --install --install-deps-from=flathub --force-clean \
    --state-dir="$HOME/.cache/ferrous-flatpak/state" "$HOME/.cache/ferrous-flatpak/build" \
    packaging/flatpak/io.github.tiaxi.ferrous.yml
flatpak run io.github.tiaxi.ferrous
```

The builder runs in a sandbox of its own that sees your home folder but not `/tmp` or `/var/tmp`, so keep its
folders under your home folder. Leave them outside the checkout: the manifest copies the checkout into the build,
apart from `.git`, `target`, `ui/build`, `dist`, `build.env` and the build folders of the Flatpak workflow.

To lint the manifest and the built app as the workflow does, build into a repository and lint both:

```bash
flatpak run org.flatpak.Builder --force-clean \
    --state-dir="$HOME/.cache/ferrous-flatpak/state" --repo="$HOME/.cache/ferrous-flatpak/repo" \
    "$HOME/.cache/ferrous-flatpak/build" packaging/flatpak/io.github.tiaxi.ferrous.yml
lint() {
    flatpak run --command=flatpak-builder-lint org.flatpak.Builder \
        --exceptions --user-exceptions packaging/flatpak/lint-exceptions.json "$@"
}
lint manifest packaging/flatpak/io.github.tiaxi.ferrous.yml
lint repo "$HOME/.cache/ferrous-flatpak/repo"
```

`flatpak-builder-lint` is Flathub's linter, but most of what it checks matters for any Flatpak: the AppStream
metadata and desktop entry that software centers show, the exported icons, and permissions broader than the app
needs. `lint-exceptions.json` skips the two checks that want the screenshots mirrored to Flathub's media server,
which Flathub's builds do. Ferrous is not on Flathub, so its metadata keeps the screenshots' own URLs. A bundle of that repository, which installs like a release's:

```bash
flatpak build-bundle --runtime-repo=https://dl.flathub.org/repo/flathub.flatpakrepo \
    "$HOME/.cache/ferrous-flatpak/repo" ferrous.flatpak io.github.tiaxi.ferrous
```

## Maintenance

### After a change to Cargo.lock

Regenerate the crate list, and commit it with the change:

```bash
packaging/flatpak/update-cargo-sources.sh
```

The script downloads a pinned commit of `flatpak-cargo-generator` from
[flatpak-builder-tools](https://github.com/flatpak/flatpak-builder-tools), checks it against its SHA-256 and runs it
under [uv](https://docs.astral.sh/uv/), or under `python3` with `aiohttp`, `tomlkit` and `PyYAML` installed. A
build with a stale list fails: Cargo builds offline and finds a crate missing. To move the generator to a newer
commit, change `GENERATOR_COMMIT` and `GENERATOR_SHA256` in the script together.

### Moving to a newer KDE runtime

KDE's runtime has a branch per Qt minor version, `6.11` now. When Flathub has a newer one:

1. Change `runtime-version` in the manifest and the builder image's tag, `flatpak-github-actions:kde-6.11`, in the
   [Flatpak workflow](../../.github/workflows/flatpak.yml) together.
2. Build, lint and run the smoke test, locally or in the workflow. The Rust SDK extension and the codecs extension
   follow the runtime's freedesktop base by themselves.
3. Check that the codecs are still there, with the app installed:

   ```bash
   flatpak run --command=gst-inspect-1.0 io.github.tiaxi.ferrous avdec_ac3
   ```

The weekly run of the workflow catches an update within the runtime's branch that breaks the build. The build
also fails when the metainfo's Last.fm wording changes under the manifest's edit of it; change both together.

## What the Flatpak can do

The runtime is KDE's, `org.kde.Platform` 6.11: Qt 6.11, KDE Frameworks with the Breeze style, and GStreamer with
the base, good and bad plugins and the ASF demuxer for WMA. Flatpak installs the
`org.freedesktop.Platform.codecs-extra` extension with the runtime. It adds the libav plugin with full FFmpeg
for AC-3, DTS, AAC, Monkey’s Audio and WMA. See [supported formats](../../docs/FEATURES.md#supported-formats).

The manifest says why it grants each permission. Beyond them:

- **The music library.** The Flatpak reads and writes the Music folder (`xdg-music`): tags, renames and changes
  that the library follows. For a library folder anywhere else, grant it first:

  ```bash
  flatpak override --user --filesystem=/path/to/music io.github.tiaxi.ferrous
  ```

  The folder dialogs can also open a folder Ferrous has no access to, through the desktop's document portal, but
  Ferrous then sees it at a path under `/run/user/`, and does not see the changes other programs make there.
- **Last.fm.** The Flatpak is built without the Last.fm API credentials, shows Last.fm as not available in this
  build, and has no keyring permission. Ferrous stores the Last.fm session key with a keyring store that caches it
  in the kernel keyring, whose calls Flatpak's sandbox refuses. Turning Last.fm on would take a store that does
  not use the kernel keyring, `--talk-name=org.freedesktop.secrets` for the Secret Service, and the credentials
  passed into the release's build, as the RPM's build has them.
- **Global Menu.** The runtime already lets apps reach the Global Menu's registrar
  (`com.canonical.AppMenu.Registrar`).
- **Opening the file manager.** Show in File Manager goes through the desktop's portal, which needs no permission.
- **D-Bus names.** The app owns `org.mpris.MediaPlayer2.ferrous` and `org.ferrous.Application`, the same names as
  the RPM's. Run one of them at a time: a second Ferrous, from either package, hands its files to the running one.
- **Data.** Settings, the library database, caches and the diagnostics log are in `~/.var/app/io.github.tiaxi.ferrous/`,
  under `config`, `data` and `cache`, not where the RPM keeps them. The Flatpak starts with no library, queue or
  settings.

## Why it is not on Flathub

Flathub's [generative AI policy](https://docs.flathub.org/docs/for-app-authors/requirements#generative-ai-policy)
does not accept manifests written with AI assistance, as this one was, nor submissions opened by AI tools, and lets
reviewers reject an app for the extent of its AI-generated code, which in Ferrous is large. So each release
attaches its own bundle instead. A Flatpak repository of Ferrous's own, which `flatpak update` would follow, can
come later.
