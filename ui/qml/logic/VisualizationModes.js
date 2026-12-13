.pragma library
.import FerrousUi 1.0 as FerrousUi

// The visualization's modes, by index, for its mode switches: the plot's
// plate and the fullscreen viewer's title strip. The spectrogram's glyph is
// a note's traces stepping up over a beat's pulses, which says frequency
// over time (Breeze's bar chart said statistics; the app icon's glide and
// harmonic were the app's mark); the waveform's is its partner on the same
// grid and stroke, five mirrored strokes (Breeze's read as an arrow with a
// diamond beside it).
// Each is drawn for 16 px (`iconSource`), and with room around it for 22 px
// and larger (`largeIconSource`), its ink 14 px of a 22 px slot.
// `assetsUrl` is the app's assets folder, as the caller resolves it.
function modes(assetsUrl) {
    return [
        { name: FerrousUi.I18n.i18nc("@option:radio visualization mode", "Spectrogram"),
          iconName: "", iconSource: assetsUrl + "spectrogram-symbolic.svg",
          largeIconSource: assetsUrl + "spectrogram-large-symbolic.svg" },
        { name: FerrousUi.I18n.i18nc("@option:radio visualization mode", "Waveform"),
          iconName: "", iconSource: assetsUrl + "waveform-symbolic.svg",
          largeIconSource: assetsUrl + "waveform-large-symbolic.svg" },
        { name: FerrousUi.I18n.i18nc("@option:radio visualization mode", "Spectral Pan"),
          iconName: "", iconSource: assetsUrl + "spectral-pan-symbolic.svg",
          largeIconSource: assetsUrl + "spectral-pan-symbolic.svg" },
        { name: FerrousUi.I18n.i18nc("@option:radio visualization mode", "Spectral Phase"),
          iconName: "", iconSource: assetsUrl + "spectral-phase-symbolic.svg",
          largeIconSource: assetsUrl + "spectral-phase-symbolic.svg" }
    ]
}
