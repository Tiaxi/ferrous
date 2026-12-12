<h1 align="center">
  <img src="ui/assets/icons/hicolor/128x128/apps/ferrous.svg" width="96" height="96" alt=""><br>
  Ferrous
</h1>

<p align="center">A local music player for KDE Plasma with a live spectrogram.</p>

<p align="center">
  <a href="docs/INSTALL.md#prebuilt-packages"><strong>Install the Fedora RPM or Flatpak</strong></a>
  &nbsp;·&nbsp; <a href="https://github.com/Tiaxi/ferrous/releases/latest">Latest release</a>
</p>

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/screenshots/main-light.png">
  <img src="docs/assets/screenshots/main-dark.png" alt="Ferrous playing an album, with the music library on the left and a stereo spectrogram below the queue.">
</picture>

## Spectrogram and waveform

The [live spectrogram](docs/assets/screenshots/spectrogram-fullscreen-dark.png) lets you look
ahead or revisit a passage while the music plays on. You can listen to each channel separately
and zoom the [waveform](docs/assets/screenshots/waveform-dark.png) down to individual samples.

## Albums and shuffle

With shuffle on, an album you mark to [play next](docs/FEATURES.md#play-next) still plays
in order, without gaps. [ReplayGain Auto](docs/FEATURES.md#replaygain) preserves the differences
in loudness across the album, then levels individual tracks when shuffle resumes.

## Your music library

Copy an album into your music folder in Dolphin and it appears in Ferrous.
[Search](docs/SEARCH.md) can find a recording by its conductor or a song by a line of lyrics.
You can [edit tags](docs/FEATURES.md#tag-editor) across a whole album and compare
[cover art](docs/FEATURES.md#album-art) before replacing it.

## Built for Plasma

Ferrous follows Plasma’s colour scheme and animation settings. It works with the Global Menu,
your media keys and the lock screen.

---

[Explore Ferrous](docs/FEATURES.md) · [Keyboard shortcuts](docs/SHORTCUTS.md) ·
[Build from source](docs/INSTALL.md#run-from-source) · [Contribute](CONTRIBUTING.md) · [License](LICENSE)
