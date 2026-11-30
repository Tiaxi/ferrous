# Flatpak

`io.github.tiaxi.ferrous.yml` builds Ferrous as a Flatpak on KDE's runtime, as Flathub would, for this repository's
CI and local builds. Ferrous is not on Flathub yet; [submitting it](#submitting-to-flathub) is below.

| File | What it is |
| --- | --- |
| `io.github.tiaxi.ferrous.yml` | The manifest. It builds the checkout it is in, for local builds and CI. |
| `cargo-sources.json` | The crates that `Cargo.lock` lists, which the build vendors offline. Generated. |
| `update-cargo-sources.sh` | Regenerates `cargo-sources.json`. |

## Building

As your user, add the `flathub` remote and install the Flatpak builder, which brings `flatpak-builder-lint`:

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

To check the manifest and the built app as Flathub does, build into a repository with Flathub's screenshot
mirror and full media URLs, then lint both:

```bash
flatpak run org.flatpak.Builder --force-clean \
    --mirror-screenshots-url=https://dl.flathub.org/media/ --compose-url-policy=full \
    --state-dir="$HOME/.cache/ferrous-flatpak/state" --repo="$HOME/.cache/ferrous-flatpak/repo" \
    "$HOME/.cache/ferrous-flatpak/build" packaging/flatpak/io.github.tiaxi.ferrous.yml
flatpak run --command=flatpak-builder-lint org.flatpak.Builder manifest packaging/flatpak/io.github.tiaxi.ferrous.yml
flatpak run --command=flatpak-builder-lint org.flatpak.Builder repo "$HOME/.cache/ferrous-flatpak/repo"
```

The [Flatpak workflow](../../.github/workflows/flatpak.yml) builds and lints the same way.

### After a change to Cargo.lock

Regenerate the crate list, and commit it with the change:

```bash
packaging/flatpak/update-cargo-sources.sh
```

The script downloads a pinned commit of `flatpak-cargo-generator` from
[flatpak-builder-tools](https://github.com/flatpak/flatpak-builder-tools), checks it against its SHA-256 and runs it
under [uv](https://docs.astral.sh/uv/), or under `python3` with `aiohttp`, `tomlkit` and `PyYAML` installed. A
build with a stale list fails: Cargo builds offline and finds a crate missing.

## What the Flatpak can do

The runtime is KDE's, `org.kde.Platform` 6.11: Qt 6.11, KDE Frameworks with the Breeze style, and GStreamer with
the base, good and bad plugins. Its `org.freedesktop.Platform.codecs-extra` extension, which Flatpak installs with
the runtime, adds the libav plugin with full FFmpeg, for AC-3, DTS and AAC. Every format in the
[format list](../../docs/FEATURES.md#supported-formats) plays.

The manifest says why it grants each permission. Beyond them:

- **The music library.** The Flatpak reads and writes the Music folder (`xdg-music`): tags, renames and changes
  that the library follows. For a library folder anywhere else, grant it first:

  ```bash
  flatpak override --user --filesystem=/path/to/music io.github.tiaxi.ferrous
  ```

  The folder dialogs can also open a folder Ferrous has no access to, through the desktop's document portal, but
  Ferrous then sees it at a path under `/run/user/`, and does not see the changes other programs make there.
- **Last.fm.** Flathub builds the app in public, so the Last.fm API key and shared secret, which Ferrous takes at
  compile time from the build's environment, are not in the manifest. The Flatpak shows Last.fm as not available
  in this build, and has no keyring permission. Turning it on would take the credentials in the manifest,
  `--talk-name=org.freedesktop.secrets` for the Secret Service, and a change to how Ferrous stores the session key:
  its keyring store caches keys in the kernel keyring, whose calls Flatpak's sandbox refuses.
- **Global Menu.** The runtime already lets apps reach the Global Menu's registrar
  (`com.canonical.AppMenu.Registrar`).
- **Opening the file manager.** Show in File Manager goes through the desktop's portal, which needs no permission.
- **D-Bus names.** The app owns `org.mpris.MediaPlayer2.ferrous` and `org.ferrous.Application`, the same names as
  the RPM's. Run one of them at a time: a second Ferrous, from either package, hands its files to the running one.
- **Data.** Settings, the library database, caches and the diagnostics log are in `~/.var/app/io.github.tiaxi.ferrous/`,
  under `config`, `data` and `cache`, not where the RPM keeps them. The Flatpak starts with no library, queue or
  settings.

## Submitting to Flathub

**Read Flathub's [generative AI policy](https://docs.flathub.org/docs/for-app-authors/requirements#generative-ai-policy)
first.** It decides how, and whether, Ferrous can be submitted:

- A Flathub manifest must not contain AI-generated or AI-assisted content, and disclosing it does not exempt it. The
  manifest and the scripts in this folder were written with an AI agent, so they serve this repository's CI and
  local builds; the submitted manifest has to be one you write yourself.
- The submission must disclose AI-generated code, documentation and other material in the app, naming the parts and
  their rough extent. Ferrous's history credits an AI co-author on much of its code, and reviewers may reject a
  submission for the extent or role of generated material.
- AI tools must not open the submission pull request or write its description, commit messages or replies.

Within that policy, Flathub's [submission guide](https://docs.flathub.org/docs/for-app-authors/submission) is the
procedure. The steps it takes for Ferrous:

1. Tag a release whose metainfo lists it (`scripts/bump-version.sh`): the submitted manifest builds a tag.
2. Fork [flathub/flathub](https://github.com/flathub/flathub) with all its branches (untick "Copy the master branch
   only"), clone the `new-pr` branch and branch from it.
3. Write `io.github.tiaxi.ferrous.yml` at the fork's root, building the release with a `git` source that names its
   `tag` and full `commit`, and generate `cargo-sources.json` beside it with `flatpak-cargo-generator` from that
   release's `Cargo.lock`. From the fork's root, build and lint it as in [Building](#building), with
   `io.github.tiaxi.ferrous.yml` in place of `packaging/flatpak/io.github.tiaxi.ferrous.yml`.
4. Open the pull request against `new-pr`, titled `Add io.github.tiaxi.ferrous`, with its template filled in and the
   AI disclosure.
5. Reviewers build it with `bot, build`. Once it is merged, Flathub creates `flathub/io.github.tiaxi.ferrous`, where
   later releases go as pull requests that update the tag, the commit and `cargo-sources.json`.
6. Verify the app ID: sign in to [flathub.org](https://flathub.org) with the GitHub account that owns
   `github.com/Tiaxi` and verify the app in its developer settings. An `io.github.<user>` ID is verified by that
   login, with no file to host.

Until then, [INSTALL.md](../../docs/INSTALL.md#flathub) says Flathub is coming; change it when the app is listed. The
[Flatpak workflow](../../.github/workflows/flatpak.yml) keeps each build's bundle, `ferrous.flatpak`, as an artifact,
which installs with `flatpak install --user ferrous.flatpak` on a system with the `flathub` remote.
