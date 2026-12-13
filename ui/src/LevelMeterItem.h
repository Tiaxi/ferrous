// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QColor>
#include <QPointer>
#include <QQuickItem>
#include <QTimer>
#include <QVariantMap>
#include <atomic>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include "PlaybackClock.h"
#include "WaveformReaderLease.h"

// The level meter of the visualization: a column at the right end of each
// lane, with a 1 px seam on its left and beside it, on the meter's side, a
// 3 px keyline the trough's height, then the track out to the pane's edge:
// the keyline sets the meter off the plot, in the plot's floor (with the
// seam alone, the waveform's tips and the kHz ticks ran into it; as a line
// of its own colour the lane's height it stood beside the seam as a double
// rule, 3 px proud of each trough at the lanes' seams; 1 px wide, the lit
// ladder looked attached to a waveform at its centreline in the same hue,
// 3 px from it). Each column
// is a vertical meter from -60 to 0 dBFS, with its listed levels evenly
// spaced (-6, -12, -24 and -48 dB at 4/5 to 1/5 of the height): a 12 px
// track the lane's height, and on it the meter's three readings, each of
// its own shape (when they shared one, a line across the track, the
// marks and the held peak took a second look to tell apart). The body, a
// 6 px bar with the track 1 px left of it, holds the level, the clip lamp
// at its top and the held peak; the marks are 1 px ticks in a column of
// their own, 1 px of the track right of the body, out to the column's edge.
// The same in either
// visualization mode; only the colours differ (the waveform's meter had a
// frame of its own, and the two read as two instruments). The body is
// framed by the track, so a bar in a waveform's colour reads as an
// instrument and not as the waveform's tail. The fill is a ladder from the
// bottom, 3 px rungs on a 4 px pitch from the scale's foot, the track
// showing between them, so it reads as an instrument rather than a solid
// bar (a solid bar was louder than the data, and in the view's colours
// read as the thumb of the queue's scrollbar above the pane, whose right
// edge it shares; 2 px rungs on a 3 px pitch read as a hatch), and a 3 px
// clip lamp at the top, with a 1 px gap under it. Above the level is the
// track alone: an unlit ladder over it competed with the lit one (2.4:1
// apart in the dark waveform) and the live level took a second look. The
// meter's marks, at -6, -12 and -24 dB (only -6 and -24 in a lane under
// 64 px), are 1 px ticks at their levels in their column, at 4:1 on the
// trough, which no rung is beside; -6 dB is 4 px long, the others 3 px, so
// the column has one anchor to read without figures (as gaps in the ladder
// with 4 x 2 px ticks beside them the references read as notches in it),
// and -12 and -24 dB read as a scale's ticks at 1:1 (at 2 px, beside a
// 3 px -6 dB, they read as texture and comparing a lane's peak with them
// took a second look).
// The rungs are of one colour, fillColor: on the
// spectrogram the app icon's harmonic magenta, at 3:1 on the trough. The
// held peak is a 2 px line across the body, at full brightness, with a
// 1 px gap under it where it is on the fill. At rest, without a track or
// stopped, it is the track with its marks' ticks
// alone (an empty track read as a scrollbar's). A `topSeamColor` that is
// not transparent draws a 1 px line across the column's top, which sets it
// apart from what is above it, as the queue's scrollbar lane over the
// waveform's meter (in the view's greys the bar read as a piece of that
// scrollbar).
class LevelMeterItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(quint32 audioTrack READ audioTrack WRITE setAudioTrack NOTIFY audioTrackChanged)
    Q_PROPERTY(QString sourcePath READ sourcePath WRITE setSourcePath NOTIFY sourcePathChanged)
    // The lanes of the visualization, each with its column: one per channel,
    // or one for all of them, which shows the loudest.
    Q_PROPERTY(int laneCount READ laneCount WRITE setLaneCount NOTIFY laneCountChanged)
    // Whether the meter reads levels: otherwise the columns are troughs
    // with the marks' ticks, and no fill, peak or lamp.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    // The plot's colours (UiPalette's PlotColors).
    Q_PROPERTY(QColor backgroundColor MEMBER m_backgroundColor WRITE setBackgroundColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor seamColor MEMBER m_seamColor WRITE setSeamColor NOTIFY colorsChanged)
    // The scale's gaps across the track, and the one under the lamp.
    Q_PROPERTY(QColor gapColor MEMBER m_gapColor WRITE setGapColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor troughColor MEMBER m_troughColor WRITE setTroughColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor fillColor MEMBER m_fillColor WRITE setFillColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor peakColor MEMBER m_peakColor WRITE setPeakColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor clipOffColor MEMBER m_clipOffColor WRITE setClipOffColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor clipColor MEMBER m_clipColor WRITE setClipColor NOTIFY colorsChanged)
    // The marks' ticks beside the body.
    Q_PROPERTY(QColor tickColor MEMBER m_tickColor WRITE setTickColor NOTIFY colorsChanged)
    // The meter's edge beside the seam.
    Q_PROPERTY(QColor keylineColor MEMBER m_keylineColor WRITE setKeylineColor NOTIFY colorsChanged)
    // The line across the column's top; none while transparent.
    Q_PROPERTY(QColor topSeamColor MEMBER m_topSeamColor WRITE setTopSeamColor NOTIFY colorsChanged)
    // Whether something reads the levels, such as a tooltip: then
    // readoutChanged() tells it of new ones, a few times a second. It also
    // does while an assistive technology is active.
    Q_PROPERTY(bool readoutWanted READ readoutWanted WRITE setReadoutWanted NOTIFY readoutWantedChanged)
    // Counts readoutChanged(), for bindings that read laneReadout().
    Q_PROPERTY(int readoutRevision READ readoutRevision NOTIFY readoutChanged)
    // Where playback is; the meter shows the levels at its position.
    Q_PROPERTY(PlaybackClock *clock READ clock WRITE setClock NOTIFY clockChanged)
    Q_PROPERTY(double durationSeconds READ durationSeconds WRITE setDurationSeconds NOTIFY durationSecondsChanged)
    Q_PROPERTY(bool playing READ playing WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(int channelCountHint READ channelCountHint WRITE setChannelCountHint NOTIFY channelCountHintChanged)

public:
    // The ballistics: the fill rises at once and falls at 20 dB/s; the peak
    // holds for 1.5 s, then falls at 20 dB/s; the clip lamp holds for 2 s.
    static constexpr double kFloorDb = -60.0;
    static constexpr double kReleaseDbPerSecond = 20.0;
    static constexpr double kPeakReleaseDbPerSecond = 20.0;
    static constexpr double kPeakHoldSeconds = 1.5;
    static constexpr double kClipHoldSeconds = 2.0;
    // A bin at full scale clips; its level is rounded to 0.001 of a dB.
    static constexpr double kClipDb = -0.001;
    // The column: a 1 px seam, the meter's 3 px keyline and the track out
    // to its right edge.
    static constexpr double kColumnWidth = 16.0;
    static constexpr double kKeylineLeft = 1.0;
    static constexpr double kKeylineWidth = 3.0;
    static constexpr double kTrackLeft = kKeylineLeft + kKeylineWidth;
    static constexpr double kTrackWidth = kColumnWidth - kTrackLeft;
    // The body on the track, 1 px in from its left: the fill, the lamp
    // and the held peak.
    static constexpr double kBodyLeft = kTrackLeft + 1.0;
    static constexpr double kBodyWidth = 6.0;
    // The marks' column, 1 px of the track right of the body, out to the
    // column's edge: each mark a 1 px tick at its level, -6 dB's the
    // column's width and the others' shorter, from the column's edge in.
    static constexpr double kMarkLeft = kBodyLeft + kBodyWidth + 1.0;
    static constexpr double kMarkWidth = kColumnWidth - kMarkLeft;
    static constexpr double kMinorMarkWidth = kMarkWidth - 1.0;
    static constexpr double kMarkHeight = 1.0;
    // The meter keeps 3 px clear above and below in its lane; its top 3 px
    // are the clip lamp, with a 1 px gap under it.
    static constexpr double kInset = 3.0;
    static constexpr double kLampHeight = 3.0;
    // Lanes under this height have only the -6 and -24 dB marks.
    static constexpr double kFullScaleLaneHeight = 64.0;
    // The fill's rungs: kRungHeight lit pixels in every kRungPitch, from
    // the scale's foot.
    static constexpr double kRungHeight = 3.0;
    static constexpr double kRungPitch = 4.0;
    // The marks, in dB, as a lane of `laneHeight` shows them.
    static std::vector<double> marksDb(double laneHeight);
    // The marks of a scale `scaleHeight` logical pixels tall, in dB order
    // from the lowest up: each tick's row, in whole logical pixels up from
    // the scale's foot (the row its level is in).
    static std::vector<int> markRows(double scaleHeight);
    // Whether the logical pixel `fromFoot` up the foot of a scale is on a
    // rung rather than between two.
    static bool isRung(double fromFoot);

    explicit LevelMeterItem(QQuickItem *parent = nullptr);
    ~LevelMeterItem() override;

    // Where `db` is on a meter `height` pixels tall, from its bottom.
    static double meterPosition(double db, double height);
    // The logical rows [top, bottom) of `lane` of `count` in `height`, with
    // a 1 px seam between lanes, as the plots lay them out.
    static std::pair<double, double> laneRows(int lane, int count, double height);

    // The levels of `lane` as shown now: "level" and "peak" in dBFS (-inf
    // below the floor) and whether it "clipping".
    Q_INVOKABLE QVariantMap laneReadout(int lane) const;

    int laneCount() const { return m_laneCount; }
    void setLaneCount(int value);
    bool active() const { return m_active; }
    void setActive(bool value);
    bool readoutWanted() const { return m_readoutWanted; }
    int readoutRevision() const { return m_readoutRevision; }
    void setReadoutWanted(bool value);
    void setBackgroundColor(const QColor &value) { setColor(m_backgroundColor, value); }
    void setSeamColor(const QColor &value) { setColor(m_seamColor, value); }
    void setGapColor(const QColor &value) { setColor(m_gapColor, value); }
    void setTopSeamColor(const QColor &value) { setColor(m_topSeamColor, value); }
    void setTroughColor(const QColor &value) { setColor(m_troughColor, value); }
    void setFillColor(const QColor &value) { setColor(m_fillColor, value); }
    void setPeakColor(const QColor &value) { setColor(m_peakColor, value); }
    void setClipOffColor(const QColor &value) { setColor(m_clipOffColor, value); }
    void setClipColor(const QColor &value) { setColor(m_clipColor, value); }
    void setTickColor(const QColor &value) { setColor(m_tickColor, value); }
    void setKeylineColor(const QColor &value) { setColor(m_keylineColor, value); }

    QString sourcePath() const { return m_sourcePath; }
    PlaybackClock *clock() const { return m_clock; }
    double durationSeconds() const { return m_durationSeconds; }
    bool playing() const { return m_playing; }
    int channelCountHint() const { return m_channelCountHint; }
    quint32 audioTrack() const { return m_audioTrack; }
    void setAudioTrack(quint32 value);
    void setSourcePath(const QString &value);
    void setClock(PlaybackClock *value);
    void setDurationSeconds(double value);
    void setPlaying(bool value);
    void setChannelCountHint(int value);

signals:
    void audioTrackChanged();
    void sourcePathChanged();
    void clockChanged();
    void durationSecondsChanged();
    void playingChanged();
    void channelCountHintChanged();
    void laneCountChanged();
    void activeChanged();
    void colorsChanged();
    void readoutWantedChanged();
    // The levels laneReadout() gives changed.
    void readoutChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData &value) override;

private:
    using Clock = std::chrono::steady_clock;
    using Cancellation = std::shared_ptr<std::atomic_bool>;
    struct Channel {
        double level{-60.0};
        double peak{-60.0};
        double hold{0.0};
        // How much longer the clip lamp stays lit.
        double clip{0.0};
        void decay(double seconds);
        void observe(double db, double ageSeconds);
    };
    // What a lane's column draws, in device pixels from the bottom of its
    // scale: the fill, the peak tick (-1 while hidden) and the clip lamp.
    struct Painted {
        int fill{0};
        int peak{-1};
        bool clip{false};
        bool operator==(const Painted &) const = default;
    };
    struct Window {
        double start{0.0};
        double end{0.0};
        double step{0.0};
        int channels{0};
        std::vector<float> peaksDb;
    };

    static Window decodeWindow(const QString &path, quint32 audioTrack, double start, double end,
                               const Cancellation &cancelled);
    static Window parseWindow(const QByteArray &bytes);
    void reset();
    void cancelRequest();
    void bindWindow(QQuickWindow *window);
    void visibilityChanged();
    bool visibleForPlayback() const;
    // Tells the detail service which file the meter reads: its source
    // while it is visible for playback, none otherwise.
    void updateReaderLease();
    void scheduleTick();
    void tick();
    // Runs the ballistics up to `now`; returns the playback position there.
    double advanceTo(Clock::time_point now);
    void showCurrent();
    void setColor(QColor &member, const QColor &value);
    // The channel `lane` shows: one channel, or the loudest of all.
    Channel laneChannel(const std::vector<Channel> &channels, int lane) const;
    // The device pixels of the scale of `lane`.
    double scalePixels(int lane) const;
    std::vector<Painted> painted(const std::vector<Channel> &channels) const;
    bool showsPainted(const std::vector<Channel> &channels) const;
    void noteReadout();
    void scheduleWake(Clock::time_point now, double position);
    void requestWindow(double position);
    void advance(double position, double elapsed);
    double currentPosition(Clock::time_point now) const;
    void clockStateChanged();

    void resetSource();
    quint32 m_audioTrack{0};
    QString m_sourcePath;
    QPointer<PlaybackClock> m_clock;
    // The clock's epoch the meter last followed; a new one is a jump.
    quint64 m_clockEpoch{0};
    double m_durationSeconds{0.0};
    bool m_playing{false};
    int m_channelCountHint{2};
    // The meter's time; tests drive it by hand.
    std::function<Clock::time_point()> m_now{&Clock::now};
    Clock::time_point m_frameAt{Clock::now()};
    Clock::time_point m_retryAt{};
    double m_readPosition{0.0};
    std::vector<Channel> m_channels{2};
    // The channels as drawn. While playback consumes bins, they stay at the
    // end of the newest bin heard (m_shownAt, in track seconds), so a steady
    // signal shows steady bars; otherwise they are m_channels (m_shownAt NaN).
    std::vector<Channel> m_shown{2};
    double m_shownAt{std::numeric_limits<double>::quiet_NaN()};
    double m_shownStep{0.0};
    // What each lane's column drew in the last frame.
    std::vector<Painted> m_painted;
    int m_laneCount{1};
    bool m_active{false};
    bool m_readoutWanted{false};
    int m_readoutRevision{0};
    void announceReadout();
    QColor m_backgroundColor{QStringLiteral("#000000")};
    QColor m_seamColor{QStringLiteral("#1a1a1a")};
    QColor m_gapColor{QStringLiteral("#000000")};
    QColor m_troughColor{QStringLiteral("#2a2a2a")};
    QColor m_fillColor{QStringLiteral("#a3a3a3")};
    QColor m_peakColor{QStringLiteral("#f4f4f6")};
    QColor m_clipOffColor{QColor::fromRgbF(1, 1, 1, 0.2)};
    QColor m_clipColor{QStringLiteral("#ed5a6a")};
    QColor m_tickColor{QColor::fromRgbF(1, 1, 1, 0.4)};
    QColor m_keylineColor{QStringLiteral("#5a5a5a")};
    QColor m_topSeamColor{Qt::transparent};
    // Tells readers of the levels of new ones, at most every 250 ms.
    QTimer m_readoutTimer;
    // Wakes the meter when the drawn levels next change, while no frame is due.
    QTimer m_wakeTimer;
    Window m_window;
    Window m_stagedWindow;
    quint64 m_generation{0};
    bool m_requestActive{false};
    bool m_tickQueued{false};
    Cancellation m_cancelled;
    QMetaObject::Connection m_frameConnection;
    QMetaObject::Connection m_visibilityConnection;
    QMetaObject::Connection m_clockConnection;
    WaveformReaderLease m_readerLease{WaveformReaderLease::Kind::Meter};
    std::function<Window(const QString &, quint32, double, double, const Cancellation &)> m_decodeWindow{decodeWindow};
};
