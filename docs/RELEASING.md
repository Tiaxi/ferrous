# Releasing Ferrous

[Prepare](#prepare-a-release) · [Preview the notes](#preview-the-release-notes) ·
[Check the packages](#check-the-packages) · [Publish](#what-the-tag-publishes)

Run commands from the repository root. Pushing a version tag starts publication.
You can check the version and preview the release notes locally before tagging.

## Prepare a release

1. Run `./scripts/bump-version.sh X.Y.Z` with the new version. Review the changes
   to `Cargo.toml`, `Cargo.lock`, the [RPM spec](../packaging/rpm/ferrous.spec)
   and the newest [AppStream entry](../ui/io.github.tiaxi.ferrous.metainfo.xml).
2. In that entry, replace the self-closing `<release …/>` with a `<release>`
   element containing a `<description>`. Keep the version and date. Describe
   what listeners can do or what now works. Use paragraphs (`<p>`) and, if
   helpful, a list (`<ul>` with `<li>` items).
3. Run `./scripts/check-release-version.sh vX.Y.Z` with the intended tag.
   It checks the tag against Cargo, the RPM spec and the newest AppStream version.
4. [Preview the notes](#preview-the-release-notes), run [validation](DEVELOPMENT.md#validation)
   and commit the release changes before tagging.

The UI suite checks the AppStream version. Install `appstreamcli` and
`desktop-file-validate` before configuring the build to check the metadata
and desktop entry too.

When the player’s appearance or controls change, you can also run
`tools/ui-capture/shoot_round.sh --release-media`. Review the [demo and social
preview](../tools/ui-capture/README.md#release-media) in `dist/media/`.
These files stay local.

## Preview the release notes

Software centres and GitHub share the AppStream description. Keep entries newest
first. The [notes script](../scripts/release-notes.py) reads the first entry for
highlights and uses the next version for the changelog comparison. With only one
entry it links to the tag’s commit history.

To preview the Markdown before building packages, use empty files with the
expected release names in a temporary directory. This prints the highlights
and links without contacting GitHub.

```bash
(
  set -eu
  version="$(./scripts/cargo-package-version.sh)"
  assets="$(mktemp -d)"
  trap 'rm -rf -- "$assets"' EXIT
  touch "$assets/ferrous-$version-1.x86_64.rpm" "$assets/ferrous-$version.flatpak" "$assets/SHA256SUMS"
  python3 scripts/release-notes.py https://github.com/Tiaxi/ferrous "v$version" "$assets"
)
```

With collected packages, pass the actual asset directory instead.

```bash
python3 scripts/release-notes.py https://github.com/Tiaxi/ferrous \
  "v$(./scripts/cargo-package-version.sh)" release-assets
```

Check the download names, installation link and version comparison. Missing
highlights usually mean the newest entry has no description yet.

## Check the packages

### Fedora RPM

Follow the [local build instructions](INSTALL.md#local-package-builds).
`./scripts/install-rpm.sh` installs the newest local RPM on your machine.
`FERROUS_DNF_CMD` overrides the install command prefix.

To test in a fresh Fedora container instead, use Podman with network access.
`./scripts/smoke-test-rpm.sh` selects the newest local RPM and reads the Fedora
version from its `.fcNN` suffix. Release RPMs omit that suffix, so specify a
Fedora version and the package path explicitly.

```bash
./scripts/smoke-test-rpm.sh --fedora 44 "release-assets/ferrous-$(./scripts/cargo-package-version.sh)-1.x86_64.rpm"
```

The [installation check](../scripts/check-rpm-install.sh) verifies installed files,
desktop and AppStream metadata, linked libraries and an offscreen launch.

### Flatpak

When the dependencies in `Cargo.lock` change, run
`packaging/flatpak/update-cargo-sources.sh` and commit the updated
`packaging/flatpak/cargo-sources.json` alongside the lockfile. The offline
build needs those crates.

Follow the [Flatpak guide](../packaging/flatpak/README.md) to build, lint and
install. Run `packaging/flatpak/smoke-test.sh` to check playback, MPRIS,
file handoff from a second launch and shutdown in an isolated session.

## What the tag publishes

Pushing a `vX.Y.Z` tag starts the [release workflow](../.github/workflows/release.yml).
It checks the version and runs [CI](TESTING.md#continuous-integration) on that commit.
The release has three downloadable assets.

| Asset | How the workflow checks it |
| --- | --- |
| `ferrous-X.Y.Z-1.x86_64.rpm` | Each supported Fedora builds and runs the full UI suite in `%check`. The workflow installs and starts the oldest supported Fedora’s RPM on every supported version. |
| `ferrous-X.Y.Z.flatpak` | The [Flatpak workflow](../.github/workflows/flatpak.yml) builds, lints, installs and smoke-tests the bundle. |
| `SHA256SUMS` | The [collector](../scripts/collect-release-assets.sh) requires exactly one RPM and one Flatpak. It moves them into a new directory and checksums both by filename. |

## Fedora version changes

Keep the oldest supported Fedora as the build host for the published RPM.
This keeps the minimum Qt and glibc versions low enough for all supported systems.

- When adding a Fedora release, update the build and install matrices. An
  experimental build can fail without blocking publication.
- When the oldest version reaches end of life, move the published build to
  the next supported version.
- Use a new Ferrous version when switching from per-Fedora packages. At the
  same version RPM ranks `1.fc44` above `1`, so the existing installation
  would miss the upgrade.
