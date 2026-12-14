// SPDX-License-Identifier: GPL-3.0-or-later

#include <QSignalSpy>
#include <QtTest/QtTest>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include "PlaybackClock.h"
#include "TestSessionIsolation.h"

namespace {

constexpr qint64 kMs = 1'000'000;
// Engine time stamps are large; start far from zero like a real system.
constexpr qint64 kStart = 5'000'000 * kMs;

PlaybackSample sample(double position, qint64 sampledAtNs, bool advancing,
                      quint64 token = 1, double duration = 600.0) {
    PlaybackSample out;
    out.positionSeconds = position;
    out.sampledAtNs = sampledAtNs;
    out.advancing = advancing;
    out.durationSeconds = duration;
    out.trackToken = token;
    return out;
}

double seconds(qint64 nanos) {
    return static_cast<double>(nanos) / 1e9;
}

} // namespace

class PlaybackClockTest : public QObject {
    Q_OBJECT

private:
    qint64 m_now{kStart};

    void attach(PlaybackClock &clock) {
        m_now = kStart;
        clock.setTimeSource([this]() { return m_now; });
    }

    // When the clock's timer is due, in the test's time.
    static qint64 tickDueAt(const PlaybackClock &clock) {
        return clock.nextTickNs().value_or(std::numeric_limits<qint64>::max());
    }

    // Whether the clock's timer is due in `ms`, rounded up to whole
    // milliseconds.
    static bool dueIn(const PlaybackClock &clock, int ms) {
        const int interval = clock.m_tickTimer.interval();
        return clock.m_tickTimer.isActive() && (interval == ms || interval == ms + 1);
    }

    // Fires the clock's timer at its time, as the event loop would.
    void tick(PlaybackClock &clock) {
        m_now = tickDueAt(clock);
        clock.tick();
    }

private slots:
    void monotonicClockIsTheSteadyClock();
    void unknownTimeIsWrittenWithEnDashes();
    void positionIsItsWholeSecondAndALengthIsRounded();
    void steadyPlaybackAdvancesInRealTime();
    void lateDeliveryDoesNotDelayThePosition();
    void scrubFollowsOutputTimeBetweenIrregularReports();
    void pauseHoldsAndResumeStartsFromTheNewSample();
    void seekHoldsTheTargetUntilTheEngineLands();
    void seekLandingElsewhereStartsOverFromTheLanding();
    void trackChangeStartsOverWithoutSmoothing();
    void positionJumpedSignalsEachStartOver();
    void gaplessSuccessorWaitsForItsStart();
    void repeatedSamplesKeepTheGaplessSuccessorsStart();
    void sampleBeforeAScheduledStartStillChangesState();
    void jitterNeverMovesThePositionBackwards();
    void quantizedSinkPositionsDoNotBiasTheClock();
    void stallOfThePipelineStartsOverFromItsSample();
    void positionStopsAtTheEndOfTheTrack();
    void framesTickOnlyWhileAdvancing();
    void framesStopWhileNoWindowShowsThem();
    void reachesAtFindsWhenThePositionArrives();
    void positionMovesByStepsAndTextBySeconds();
    void jumpsPausesAndStepChangesShowTheExactPosition();
    void ticksWaitForAGaplessSuccessorsStart();
    void ticksStopAtTheEndOfTheTrack();
    void shortTrackTicksNoFasterThanTheScreen();
    void unknownDurationTicksOnlyAtSeconds();
    void frameRateFollowsTheScreen();
    void samplesKeepAShortTracksPlayheadToItsFrames();
    void sparseStepsAfterASeekComeAtTheirBoundaries();
};

// A time that is not known, as the transport and the queue write it: en
// dashes, not hyphens.
void PlaybackClockTest::unknownTimeIsWrittenWithEnDashes() {
    const QString unknown = QStringLiteral("\u2013:\u2013\u2013");
    for (const auto format : {&PlaybackClock::formatPosition, &PlaybackClock::formatLength}) {
        QCOMPARE(format(-1.0), unknown);
        QCOMPARE(format(std::numeric_limits<double>::quiet_NaN()), unknown);
        QCOMPARE(format(std::numeric_limits<double>::infinity()), unknown);
    }
}

// A position reads the second it is in, as the playhead is drawn in it, and
// never the next before the playhead reaches it (#752); a length is rounded,
// as the queue's rows give it.
void PlaybackClockTest::positionIsItsWholeSecondAndALengthIsRounded() {
    QCOMPARE(PlaybackClock::formatPosition(0.0), QStringLiteral("00:00"));
    QCOMPARE(PlaybackClock::formatPosition(0.999), QStringLiteral("00:00"));
    QCOMPARE(PlaybackClock::formatPosition(1.0), QStringLiteral("00:01"));
    QCOMPARE(PlaybackClock::formatPosition(80.5), QStringLiteral("01:20"));
    QCOMPARE(PlaybackClock::formatPosition(160.64), QStringLiteral("02:40"));
    QCOMPARE(PlaybackClock::formatPosition(3599.9), QStringLiteral("59:59"));
    QCOMPARE(PlaybackClock::formatPosition(3600.0), QStringLiteral("1:00:00"));
    QCOMPARE(PlaybackClock::wholeSecond(160.64), 160);
    QCOMPARE(PlaybackClock::wholeSecond(-1.0), 0);
    QCOMPARE(PlaybackClock::formatLength(200.4), QStringLiteral("03:20"));
    QCOMPARE(PlaybackClock::formatLength(200.6), QStringLiteral("03:21"));
    QCOMPARE(PlaybackClock::formatLength(3599.6), QStringLiteral("1:00:00"));

    // The clock's text of a seek's target.
    PlaybackClock clock;
    attach(clock);
    clock.holdAt(160.64);
    QCOMPARE(clock.positionText(), QStringLiteral("02:40"));
    QCOMPARE(clock.positionSecond(), 160);
    clock.applySample(sample(80.5, m_now, true), true);
    QCOMPARE(clock.positionText(), QStringLiteral("01:20"));
    QCOMPARE(clock.positionSecond(), 80);
}

void PlaybackClockTest::monotonicClockIsTheSteadyClock() {
    // The engine stamps samples with CLOCK_MONOTONIC; render code converts
    // steady_clock time points. Both must read the same clock.
    const qint64 before = monotonicNowNs();
    const qint64 steady = monotonicNs(std::chrono::steady_clock::now());
    const qint64 after = monotonicNowNs();
    QVERIFY2(steady >= before && steady <= after,
             qPrintable(QStringLiteral("steady %1 outside [%2, %3]")
                            .arg(steady).arg(before).arg(after)));
}

void PlaybackClockTest::steadyPlaybackAdvancesInRealTime() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(12.0, kStart, true), true);
    for (int tick = 1; tick <= 50; ++tick) {
        const qint64 sampledAt = kStart + tick * 40 * kMs;
        m_now = sampledAt + 3 * kMs;
        clock.applySample(sample(12.0 + tick * 0.040, sampledAt, true), false);
        QCOMPARE(clock.state().rate, 1.0);
        QVERIFY(std::abs(clock.positionAt(m_now) - (12.0 + seconds(m_now - kStart))) < 1e-9);
    }
    // Between samples, the position follows real time.
    m_now += 25 * kMs;
    clock.refresh();
    QVERIFY(std::abs(clock.positionSeconds() - (12.0 + seconds(m_now - kStart))) < 1e-9);
    QCOMPARE(clock.state().epoch, quint64{1});
}

void PlaybackClockTest::lateDeliveryDoesNotDelayThePosition() {
    // The bridge delivers samples late and irregularly; the time stamp tells
    // how old each one is.
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(30.0, kStart, true), true);
    // Delivered in order, so the arrival times do not go back.
    const qint64 delays[] = {2, 45, 30, 80, 50, 45, 120, 90};
    qint64 sampledAt = kStart;
    for (const qint64 delay : delays) {
        sampledAt += 40 * kMs;
        m_now = sampledAt + delay * kMs;
        clock.applySample(sample(30.0 + seconds(sampledAt - kStart), sampledAt, true), false);
        QVERIFY(std::abs(clock.positionAt(m_now) - (30.0 + seconds(m_now - kStart))) < 1e-9);
        QCOMPARE(clock.state().rate, 1.0);
    }
}

void PlaybackClockTest::scrubFollowsOutputTimeBetweenIrregularReports() {
    PlaybackClock clock;
    attach(clock);
    clock.setPositionStepSeconds(0.001);
    for (double rate : {1.0, -1.0, 0.2, -0.2}) {
        const qint64 start = m_now;
        PlaybackSample report = sample(10.0, start, false);
        report.scrubbing = true;
        report.scrubRate = rate;
        clock.applySample(report, true);
        QVERIFY(!clock.advancing());
        QVERIFY(clock.nextTickNs().has_value());
        double previous = clock.currentPositionSeconds();
        for (int frame = 1; frame <= 24; ++frame) {
            m_now += 8 * kMs;
            if (frame % 3 == 0) {
                // A late sample, with a little output clock quantization.
                report.sampledAtNs = m_now - (frame % 5 + 2) * kMs;
                report.positionSeconds = 10.0 + rate * seconds(report.sampledAtNs - start)
                    + (frame % 2 == 0 ? 0.001 : -0.001);
                clock.applySample(report, false);
            }
            const double at = clock.currentPositionSeconds();
            QVERIFY(std::abs(at - previous - 0.008 * rate) < 0.0001);
            previous = at;
        }
        report.positionSeconds = previous;
        report.sampledAtNs = m_now;
        report.scrubRate = 0.0;
        clock.applySample(report, false);
        m_now += 100 * kMs;
        QCOMPARE(clock.currentPositionSeconds(), previous);
        QVERIFY(!clock.nextTickNs().has_value());
    }
}

void PlaybackClockTest::pauseHoldsAndResumeStartsFromTheNewSample() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(10.0, kStart, true), true);
    m_now = kStart + 500 * kMs;
    QVERIFY(std::abs(clock.positionAt(m_now) - 10.5) < 1e-9);

    // Paused where the engine says, slightly before the extrapolation.
    clock.applySample(sample(10.48, kStart + 480 * kMs, false), false);
    QVERIFY(!clock.advancing());
    QVERIFY(std::abs(clock.positionAt(m_now) - 10.48) < 1e-9);
    m_now += 5'000 * kMs;
    QVERIFY(std::abs(clock.positionAt(m_now) - 10.48) < 1e-9);

    // Resumed: playback is still at 10.48 until the pipeline plays again.
    const qint64 resumedAt = m_now + 30 * kMs;
    clock.applySample(sample(10.48, resumedAt, true), false);
    QVERIFY(clock.advancing());
    QCOMPARE(clock.state().rate, 1.0);
    QVERIFY(std::abs(clock.positionAt(m_now) - 10.48) < 1e-9);
    m_now = resumedAt + 100 * kMs;
    QVERIFY(std::abs(clock.positionAt(m_now) - 10.58) < 1e-9);
    QCOMPARE(clock.state().epoch, quint64{1});
}

void PlaybackClockTest::seekHoldsTheTargetUntilTheEngineLands() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(10.0, kStart, true), true);
    m_now = kStart + 200 * kMs;
    clock.holdAt(95.0);
    QCOMPARE(clock.state().epoch, quint64{2});
    QVERIFY(!clock.advancing());
    m_now += 150 * kMs;
    QCOMPARE(clock.positionAt(m_now), 95.0);

    // The engine landed on the target, and plays from there.
    clock.applySample(sample(95.0, m_now - 10 * kMs, false), true);
    QCOMPARE(clock.positionAt(m_now), 95.0);
    QCOMPARE(clock.state().epoch, quint64{2});
    const qint64 playingAt = m_now + 20 * kMs;
    m_now = playingAt + 5 * kMs;
    clock.applySample(sample(95.0, playingAt, true), false);
    QVERIFY(std::abs(clock.positionAt(m_now) - 95.005) < 1e-9);
    QCOMPARE(clock.state().epoch, quint64{2});
}

void PlaybackClockTest::seekLandingElsewhereStartsOverFromTheLanding() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(10.0, kStart, true), true);
    clock.holdAt(60.0);
    m_now += 100 * kMs;
    // Landed on a key frame before the target, already playing.
    clock.applySample(sample(58.5, m_now - 20 * kMs, true), true);
    QCOMPARE(clock.state().epoch, quint64{3});
    QVERIFY(std::abs(clock.positionAt(m_now) - 58.52) < 1e-9);
    QCOMPARE(clock.state().rate, 1.0);
}

// positionJumped() tells what counts from the position, such as where a
// play scrobbles, to count again: at a seek, a track change, a replay and
// a sample far from the position, and not while playback advances, pauses
// or resumes.
void PlaybackClockTest::positionJumpedSignalsEachStartOver() {
    PlaybackClock clock;
    attach(clock);
    QSignalSpy jumps(&clock, &PlaybackClock::positionJumped);
    clock.applySample(sample(10.0, kStart, true), true);
    QCOMPARE(jumps.count(), 1);

    // Steady playback, a pause and a resume.
    for (int tick = 1; tick <= 10; ++tick) {
        const qint64 sampledAt = kStart + tick * 40 * kMs;
        m_now = sampledAt + 3 * kMs;
        clock.applySample(sample(10.0 + tick * 0.040, sampledAt, true), false);
    }
    m_now += 100 * kMs;
    clock.applySample(sample(10.45, m_now, false), false);
    m_now += 2'000 * kMs;
    clock.applySample(sample(10.45, m_now, true), false);
    QCOMPARE(jumps.count(), 1);

    // A seek: when it is asked for, and not again when it lands there.
    clock.holdAt(90.0);
    QCOMPARE(jumps.count(), 2);
    m_now += 100 * kMs;
    clock.applySample(sample(90.0, m_now, true), true);
    QCOMPARE(jumps.count(), 2);

    // A paused seek of a second lands elsewhere than the clock showed.
    m_now += 100 * kMs;
    clock.applySample(sample(90.1, m_now, false), false);
    m_now += 2'000 * kMs;
    const int beforePausedSeek = jumps.count();
    QCOMPARE(beforePausedSeek, 2);
    clock.applySample(sample(91.1, m_now, false), true);
    QCOMPARE(jumps.count(), beforePausedSeek + 1);

    // A new track, and a replay of the same one as Repeat One plays it.
    m_now += 100 * kMs;
    clock.applySample(sample(0.0, m_now, true, 2), false);
    QCOMPARE(jumps.count(), beforePausedSeek + 2);
    m_now += 3'000 * kMs;
    clock.applySample(sample(0.0, m_now, true, 3), false);
    QCOMPARE(jumps.count(), beforePausedSeek + 3);

    // A sample far from the position shown, unmarked.
    m_now += 40 * kMs;
    clock.applySample(sample(40.0, m_now, true, 3), false);
    QCOMPARE(jumps.count(), beforePausedSeek + 4);
}

void PlaybackClockTest::trackChangeStartsOverWithoutSmoothing() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(170.0, kStart, true, 4), true);
    m_now = kStart + 40 * kMs;
    // A new track starts near zero; no slewing across the jump, even
    // though the engine did not mark it.
    clock.applySample(sample(0.01, m_now - 2 * kMs, true, 5, 200.0), false);
    QCOMPARE(clock.state().trackToken, quint64{5});
    QCOMPARE(clock.state().durationSeconds, 200.0);
    QCOMPARE(clock.state().epoch, quint64{2});
    QCOMPARE(clock.state().rate, 1.0);
    QVERIFY(std::abs(clock.positionAt(m_now) - 0.012) < 1e-9);

    // A replay of the same file is a new track as well.
    m_now += 3'000 * kMs;
    clock.applySample(sample(0.0, m_now, true, 6, 200.0), false);
    QCOMPARE(clock.state().epoch, quint64{3});
    QCOMPARE(clock.positionAt(m_now), 0.0);
}

void PlaybackClockTest::gaplessSuccessorWaitsForItsStart() {
    // The engine stamps a gapless successor with the time the previous
    // track ends, which can be after the sample arrives.
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(3.8, kStart, true, 1, 4.0), true);
    m_now = kStart + 20 * kMs;
    const qint64 startsAt = kStart + 200 * kMs;
    clock.applySample(sample(0.0, startsAt, true, 2, 4.5), false);
    QCOMPARE(clock.positionAt(m_now), 0.0);
    m_now = startsAt - kMs;
    QCOMPARE(clock.positionAt(m_now), 0.0);
    m_now = startsAt + 50 * kMs;
    QVERIFY(std::abs(clock.positionAt(m_now) - 0.05) < 1e-9);
    // The next sample agrees.
    clock.applySample(sample(0.045, startsAt + 45 * kMs, true, 2, 4.5), false);
    QVERIFY(std::abs(clock.positionAt(m_now) - 0.05) < 1e-9);
    QCOMPARE(clock.state().rate, 1.0);
}

void PlaybackClockTest::repeatedSamplesKeepTheGaplessSuccessorsStart() {
    // Metadata or analysis can send the snapshot again before the
    // successor starts; the position must still wait for the start.
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(3.8, kStart, true, 1, 4.0), true);
    m_now = kStart + 20 * kMs;
    const qint64 startsAt = kStart + 200 * kMs;
    clock.applySample(sample(0.0, startsAt, true, 2, 4.5), false);
    const quint64 epoch = clock.state().epoch;
    for (const qint64 at : {60 * kMs, 61 * kMs, 150 * kMs, 199 * kMs}) {
        m_now = kStart + at;
        clock.applySample(sample(0.0, startsAt, true, 2, 4.5), false);
        QCOMPARE(clock.positionAt(m_now), 0.0);
        QCOMPARE(clock.positionSeconds(), 0.0);
    }
    // A read of the successor at its start, before it starts, is no news.
    clock.applySample(sample(0.0, m_now, true, 2, 4.5), false);
    QCOMPARE(clock.state().epoch, epoch);
    QCOMPARE(clock.positionAt(startsAt), 0.0);
    m_now = startsAt + 100 * kMs;
    QVERIFY(std::abs(clock.positionAt(m_now) - 0.1) < 1e-9);
    QCOMPARE(clock.state().rate, 1.0);
}

void PlaybackClockTest::sampleBeforeAScheduledStartStillChangesState() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(3.8, kStart, true, 1, 4.0), true);
    m_now = kStart + 20 * kMs;
    const qint64 startsAt = kStart + 200 * kMs;
    clock.applySample(sample(0.0, startsAt, true, 2, 4.5), false);

    // A pause before the start holds where the sample says.
    m_now = kStart + 60 * kMs;
    clock.applySample(sample(0.0, m_now, false, 2, 4.5), false);
    QVERIFY(!clock.advancing());
    m_now = startsAt + 100 * kMs;
    QCOMPARE(clock.positionAt(m_now), 0.0);

    // A successor that turns out to play earlier is followed.
    clock.applySample(sample(0.0, startsAt, true, 2, 4.5), false);
    m_now = kStart + 100 * kMs;
    clock.applySample(sample(0.02, m_now, true, 2, 4.5), false);
    QVERIFY(clock.positionAt(m_now + 10 * kMs) > 0.0);

    // A seek before the start lands where it lands.
    clock.applySample(sample(0.0, startsAt, true, 2, 4.5), true);
    m_now = kStart + 120 * kMs;
    clock.applySample(sample(2.0, m_now, true, 2, 4.5), true);
    QCOMPARE(clock.positionAt(m_now), 2.0);

    // Another track starts over.
    clock.applySample(sample(0.0, startsAt, true, 3, 4.5), false);
    QCOMPARE(clock.state().trackToken, quint64{3});
    QCOMPARE(clock.positionAt(m_now), 0.0);
}

void PlaybackClockTest::jitterNeverMovesThePositionBackwards() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(20.0, kStart, true), true);
    // Samples that scatter around the true position by up to 15 ms, and
    // frames between them.
    const int jitterMs[] = {0, 12, -9, 15, -15, 3, -12, 14, -2, 9, -14, 0, 11, -8};
    double previous = clock.positionAt(m_now);
    double maximumError = 0.0;
    for (int tick = 1; tick <= 200; ++tick) {
        const qint64 sampledAt = kStart + tick * 40 * kMs;
        const double truth = 20.0 + seconds(sampledAt - kStart);
        const int jitter = jitterMs[tick % (sizeof(jitterMs) / sizeof(jitterMs[0]))];
        for (qint64 frame = sampledAt - 40 * kMs; frame < sampledAt; frame += 8 * kMs) {
            m_now = frame;
            const double position = clock.positionAt(m_now);
            QVERIFY2(position >= previous,
                     qPrintable(QStringLiteral("went back from %1 to %2")
                                    .arg(previous, 0, 'f', 6).arg(position, 0, 'f', 6)));
            previous = position;
        }
        m_now = sampledAt;
        clock.applySample(sample(truth + jitter / 1000.0, sampledAt, true), false);
        const double position = clock.positionAt(m_now);
        QVERIFY(position >= previous);
        previous = position;
        QVERIFY(clock.state().rate >= 1.0 - PlaybackClock::kMaxRateOffset);
        maximumError = std::max(maximumError, std::abs(position - truth));
    }
    QCOMPARE(clock.state().epoch, quint64{1});
    QVERIFY2(maximumError < 0.03,
             qPrintable(QStringLiteral("strayed %1 s from playback").arg(maximumError)));
}

void PlaybackClockTest::quantizedSinkPositionsDoNotBiasTheClock() {
    // A 100 ms cadence sees four or five 1024-frame buffers at 44.1 kHz.
    // The media clock advances at exactly 1x; only the reported position
    // is quantized to the last buffer edge.
    PlaybackClock clock;
    attach(clock);
    constexpr std::int64_t kRate = 44'100;
    constexpr std::int64_t kBufferFrames = 1'024;
    clock.applySample(sample(0.0, kStart, true), true);
    for (std::int64_t tick = 1; tick <= 200; ++tick) {
        const std::int64_t elapsedNanos = tick * 100'000'000;
        const std::int64_t frames = elapsedNanos * kRate / 1'000'000'000;
        const std::int64_t reported = frames / kBufferFrames * kBufferFrames;
        m_now = kStart + elapsedNanos;
        clock.applySample(
            sample(static_cast<double>(reported) / static_cast<double>(kRate), m_now, true), false);
    }
    const double lag = 20.0 - clock.positionAt(m_now);
    QVERIFY2(std::abs(lag) < 0.025, qPrintable(QStringLiteral("lag %1 s").arg(lag)));
    QCOMPARE(clock.state().epoch, quint64{1});
}

void PlaybackClockTest::stallOfThePipelineStartsOverFromItsSample() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(50.0, kStart, true), true);
    // The pipeline held its position for a second.
    m_now = kStart + 1'000 * kMs;
    clock.applySample(sample(50.0, m_now, true), false);
    QCOMPARE(clock.state().epoch, quint64{2});
    QCOMPARE(clock.positionAt(m_now), 50.0);
}

void PlaybackClockTest::positionStopsAtTheEndOfTheTrack() {
    PlaybackClock clock;
    attach(clock);
    clock.applySample(sample(3.9, kStart, true, 1, 4.0), true);
    m_now = kStart + 500 * kMs;
    QCOMPARE(clock.positionAt(m_now), 4.0);
    clock.setDurationSeconds(10.0);
    QVERIFY(std::abs(clock.positionAt(m_now) - 4.4) < 1e-9);
}

void PlaybackClockTest::framesTickOnlyWhileAdvancing() {
    PlaybackClock clock;
    QSignalSpy position(&clock, &PlaybackClock::positionChanged);
    QSignalSpy text(&clock, &PlaybackClock::positionTextChanged);
    const qint64 now = monotonicNowNs();
    clock.applySample(sample(61.0, now, false), true);
    QCOMPARE(clock.positionSeconds(), 61.0);
    QCOMPARE(clock.positionText(), QStringLiteral("01:01"));
    QCOMPARE(text.count(), 1);
    // Paused: no frames.
    QVERIFY(!clock.m_tickTimer.isActive());
    position.clear();
    clock.applySample(sample(61.0, monotonicNowNs(), true), false);
    QVERIFY(clock.m_tickTimer.isActive());
    QTRY_VERIFY(position.count() >= 2);
    QVERIFY(clock.positionSeconds() > 61.0);
}

void PlaybackClockTest::framesStopWhileNoWindowShowsThem() {
    PlaybackClock clock;
    // The test's time, which it moves on instead of waiting for it, so a
    // loaded machine moves nothing.
    attach(clock);
    QSignalSpy position(&clock, &PlaybackClock::positionChanged);
    QSignalSpy enabled(&clock, &PlaybackClock::frameUpdatesEnabledChanged);
    clock.applySample(sample(10.0, m_now, true), true);
    QVERIFY(clock.frameUpdatesEnabled());
    QVERIFY(clock.m_tickTimer.isActive());

    // A hidden or minimized window: playback goes on without frames.
    clock.setFrameUpdatesEnabled(false);
    QCOMPARE(enabled.count(), 1);
    QVERIFY(!clock.m_tickTimer.isActive());
    QVERIFY(!clock.nextTickNs().has_value());
    position.clear();
    m_now += 100 * kMs;
    QCOMPARE(position.count(), 0);
    // The engine's samples still move it, such as a seek's.
    clock.applySample(sample(20.0, m_now, true), true);
    QVERIFY(!clock.m_tickTimer.isActive());
    QCOMPARE(clock.positionSeconds(), 20.0);

    // Shown again: it catches up at once, then goes on frame by frame.
    m_now += 100 * kMs;
    position.clear();
    clock.setFrameUpdatesEnabled(true);
    QCOMPARE(enabled.count(), 2);
    QVERIFY(clock.m_tickTimer.isActive());
    QCOMPARE(position.count(), 1);
    QVERIFY(std::abs(clock.positionSeconds() - 20.1) < 1e-9);
    tick(clock);
    tick(clock);
    QCOMPARE(position.count(), 3);
    QVERIFY(clock.positionSeconds() > 20.1);

    // Without frames, paused playback stays paused when shown.
    clock.setFrameUpdatesEnabled(false);
    clock.applySample(sample(30.0, m_now, false), true);
    clock.setFrameUpdatesEnabled(true);
    QVERIFY(!clock.m_tickTimer.isActive());
    QCOMPARE(clock.positionSeconds(), 30.0);
}

void PlaybackClockTest::reachesAtFindsWhenThePositionArrives() {
    PlaybackClockState state;
    state.anchorSeconds = 10.0;
    state.anchorNs = kStart;
    state.rate = 1.0;
    state.durationSeconds = 60.0;
    constexpr qint64 kAlways = std::numeric_limits<qint64>::min();
    QCOMPARE(state.reachesAt(12.5), std::optional<qint64>(kStart + 2500 * kMs));
    QCOMPARE(state.reachesAt(10.0), std::optional<qint64>(kAlways));
    QCOMPARE(state.reachesAt(4.0), std::optional<qint64>(kAlways));
    // Playback stops at the end of the track.
    QCOMPARE(state.reachesAt(60.0), std::optional<qint64>(kStart + 50'000 * kMs));
    QVERIFY(!state.reachesAt(60.5));
    // A clock making up a difference runs faster than real time.
    state.rate = 1.05;
    const qint64 corrected = *state.reachesAt(12.1);
    QVERIFY(std::abs(corrected - (kStart + 2000 * kMs)) <= 1);
    QVERIFY(std::abs(state.positionAt(corrected) - 12.1) < 1e-9);
    // Paused, it never gets further.
    state.rate = 0.0;
    QVERIFY(!state.reachesAt(10.5));
    QCOMPARE(state.reachesAt(10.0), std::optional<qint64>(kAlways));
    // A gapless successor's position stays at its start until it plays.
    state.anchorSeconds = 0.0;
    state.anchorNs = kStart + 1000 * kMs;
    state.rate = 1.0;
    QCOMPARE(state.reachesAt(0.5), std::optional<qint64>(kStart + 1500 * kMs));
    QCOMPARE(state.reachesAt(0.0), std::optional<qint64>(kAlways));
}

void PlaybackClockTest::positionMovesByStepsAndTextBySeconds() {
    // A seek bar 2000 device pixels wide for a 200 s track.
    constexpr double kStep = 0.1;
    const auto stepOf = [](double position) { return std::floor(position / kStep + 0.5); };
    PlaybackClock clock;
    attach(clock);
    clock.setPositionStepSeconds(kStep);
    clock.applySample(sample(10.02, kStart, true), true);
    QCOMPARE(clock.positionSeconds(), 10.02);
    QList<double> shown;
    connect(&clock, &PlaybackClock::positionChanged, &clock,
            [&]() { shown.push_back(clock.positionSeconds()); });
    QSignalSpy text(&clock, &PlaybackClock::positionTextChanged);

    // Three seconds, with the engine's samples every 40 ms, each a little
    // off, as a sink quantizes them.
    int ticks = 0;
    qint64 nextSampleAt = kStart + 40 * kMs;
    for (int sampleIndex = 1; m_now < kStart + 3000 * kMs;) {
        QVERIFY(clock.m_tickTimer.isActive());
        QVERIFY(clock.m_tickTimer.isSingleShot());
        if (nextSampleAt <= tickDueAt(clock)) {
            m_now = nextSampleAt;
            const double offset = sampleIndex % 2 == 0 ? 0.0 : -0.003;
            clock.applySample(
                sample(10.02 + seconds(nextSampleAt - 2 * kMs - kStart) + offset,
                       nextSampleAt - 2 * kMs, true),
                false);
            nextSampleAt += 40 * kMs;
            ++sampleIndex;
            continue;
        }
        tick(clock);
        ++ticks;
        // Between its steps, the exact position is there on demand.
        QCOMPARE(clock.currentPositionSeconds(), clock.positionAt(m_now));
        QVERIFY(std::abs(clock.currentPositionSeconds() - clock.positionSeconds()) <= kStep);
    }

    // positionSeconds took every step once, each at most a millisecond
    // after the position reached it, and never between steps.
    const double finalPosition = clock.positionAt(m_now);
    QCOMPARE(shown.size(), static_cast<qsizetype>(stepOf(finalPosition) - stepOf(10.02)));
    for (qsizetype i = 0; i < shown.size(); ++i) {
        const double step = stepOf(10.02) + static_cast<double>(i) + 1.0;
        QCOMPARE(stepOf(shown[i]), step);
        const double late = shown[i] - (step - 0.5) * kStep;
        QVERIFY2(late >= 0.0 && late <= 0.0012, qPrintable(QString::number(late)));
    }
    // The text changed at 11, 12 and 13 s.
    QCOMPARE(text.count(), 3);
    QCOMPARE(clock.positionText(), QStringLiteral("00:13"));
    // The clock woke only for those changes, not frame by frame.
    QVERIFY2(ticks <= shown.size() + text.count(),
             qPrintable(QStringLiteral("%1 ticks for %2 steps").arg(ticks).arg(shown.size())));
}

void PlaybackClockTest::jumpsPausesAndStepChangesShowTheExactPosition() {
    PlaybackClock clock;
    attach(clock);
    clock.setPositionStepSeconds(1.0);
    clock.applySample(sample(10.2, kStart, true), true);
    QSignalSpy position(&clock, &PlaybackClock::positionChanged);
    m_now += 100 * kMs;
    clock.refresh();
    QCOMPARE(position.count(), 1);
    QVERIFY(std::abs(clock.positionSeconds() - 10.3) < 1e-9);

    // A seek within the step shows its target.
    clock.holdAt(10.4);
    QCOMPARE(position.count(), 2);
    QCOMPARE(clock.positionSeconds(), 10.4);
    QVERIFY(!clock.m_tickTimer.isActive());

    // Resumed and paused, also within the step.
    clock.applySample(sample(10.4, m_now, true), true);
    m_now += 200 * kMs;
    clock.applySample(sample(10.6, m_now, false), false);
    QCOMPARE(position.count(), 3);
    QCOMPARE(clock.positionSeconds(), 10.6);
    QVERIFY(!clock.m_tickTimer.isActive());

    // A finer step shows where the position is.
    clock.applySample(sample(10.6, m_now, true), false);
    m_now += 150 * kMs;
    clock.update(false);
    QCOMPARE(clock.positionSeconds(), 10.6);
    position.clear();
    clock.setPositionStepSeconds(0.05);
    QCOMPARE(position.count(), 1);
    QVERIFY(std::abs(clock.positionSeconds() - 10.75) < 1e-9);
    // The next boundary of the finer step is 25 ms away.
    QVERIFY(dueIn(clock, 25));
    // A step of 0 goes back to frames.
    clock.setPositionStepSeconds(0.0);
    QVERIFY(dueIn(clock, 16));
}

void PlaybackClockTest::ticksWaitForAGaplessSuccessorsStart() {
    PlaybackClock clock;
    attach(clock);
    clock.setPositionStepSeconds(0.1);
    clock.applySample(sample(3.8, kStart, true, 1, 4.0), true);
    m_now = kStart + 20 * kMs;
    // The successor starts 180 ms from now; its first step is at 0.05 s.
    const qint64 startsAt = kStart + 200 * kMs;
    clock.applySample(sample(0.0, startsAt, true, 2, 4.5), false);
    QCOMPARE(clock.positionSeconds(), 0.0);
    QVERIFY(dueIn(clock, 230));
    tick(clock);
    QVERIFY(clock.positionSeconds() > 0.05 && clock.positionSeconds() < 0.0511);
    // Repeat-One: the same file again is another track and starts over.
    m_now += 4'000 * kMs;
    clock.applySample(sample(0.0, m_now, true, 3, 4.5), false);
    QCOMPARE(clock.positionSeconds(), 0.0);
    QVERIFY(dueIn(clock, 50));
}

void PlaybackClockTest::ticksStopAtTheEndOfTheTrack() {
    PlaybackClock clock;
    attach(clock);
    clock.setPositionStepSeconds(0.1);
    clock.applySample(sample(3.9, kStart, true, 1, 4.0), true);
    QCOMPARE(clock.positionText(), QStringLiteral("00:03"));
    // The step at 3.95 s is the last before the position stops at 4.0 s,
    // where the text turns to its last second.
    QVERIFY(dueIn(clock, 50));
    tick(clock);
    QVERIFY(clock.positionSeconds() > 3.95);
    QCOMPARE(clock.positionText(), QStringLiteral("00:03"));
    QVERIFY(dueIn(clock, 50));
    tick(clock);
    QCOMPARE(clock.positionText(), QStringLiteral("00:04"));
    QCOMPARE(clock.positionSecond(), 4);
    QVERIFY(clock.advancing());
    QVERIFY(!clock.m_tickTimer.isActive());

    // A track that ends within a second reads that second from its start,
    // and the ticks stop before its end.
    clock.applySample(sample(3.62, m_now, true, 2, 4.5), true);
    QCOMPARE(clock.positionText(), QStringLiteral("00:03"));
    for (int ticks = 0; clock.nextTickNs().has_value(); ++ticks) {
        QVERIFY(ticks < 20);
        tick(clock);
    }
    QVERIFY(clock.positionAt(m_now) >= 4.0);
    QCOMPARE(clock.positionText(), QStringLiteral("00:04"));
}

void PlaybackClockTest::shortTrackTicksNoFasterThanTheScreen() {
    // A 1 s clip on a seek bar 1598 device pixels wide: a step of 0.63 ms,
    // far shorter than a frame of a 60 Hz screen.
    constexpr double kDuration = 1.0;
    constexpr double kStep = kDuration / 1598.0;
    constexpr qint64 kFrameNs = 16'666'667;
    PlaybackClock clock;
    attach(clock);
    clock.setFrameRate(60.0);
    QCOMPARE(clock.frameIntervalNs(), kFrameNs);
    clock.setPositionStepSeconds(kStep);
    clock.applySample(sample(0.0, kStart, true, 1, kDuration), true);
    QCOMPARE(clock.positionText(), QStringLiteral("00:00"));
    QSignalSpy text(&clock, &PlaybackClock::positionTextChanged);
    qint64 textChangedAt = 0;
    connect(&clock, &PlaybackClock::positionTextChanged, &clock,
            [&]() { textChangedAt = m_now; });
    QSignalSpy moves(&clock, &PlaybackClock::positionChanged);

    int ticks = 0;
    qint64 playedNs = 0;
    // Plays until `until`, as the event loop fires the clock's timer.
    const auto playUntil = [&](qint64 until) {
        const qint64 from = m_now;
        // Each part starts after an exact change, which starts the steps
        // over.
        std::optional<qint64> steppedAt;
        while (clock.nextTickNs().has_value() && *clock.nextTickNs() <= until) {
            const qsizetype movesBefore = moves.count();
            const qsizetype textsBefore = text.count();
            tick(clock);
            ++ticks;
            const double position = clock.positionAt(m_now);
            QCOMPARE(clock.positionText(), PlaybackClock::formatPosition(position));
            if (moves.count() == movesBefore) {
                // Only the text's change, once a second, comes between the
                // frames; the playhead follows at its frame.
                QCOMPARE(text.count(), textsBefore + 1);
                QVERIFY(std::abs(clock.positionSeconds() - position) <= seconds(kFrameNs));
                continue;
            }
            // The playhead moves a frame or more after it last moved,
            // however many steps it moves by, to where the position is.
            if (steppedAt.has_value()) {
                QVERIFY2(m_now - *steppedAt >= kFrameNs,
                         qPrintable(QStringLiteral("%1 ns apart").arg(m_now - *steppedAt)));
            }
            steppedAt = m_now;
            QVERIFY(std::abs(clock.positionSeconds() - position) <= kStep);
        }
        m_now = until;
        playedNs += until - from;
    };
    // At most one move a frame, and the playhead still moves every frame or
    // so: 600 ms is 36 frames, and the text took a tick of its own.
    playUntil(kStart + 600 * kMs);
    QVERIFY2(ticks <= 36 + text.count() && ticks >= 30, qPrintable(QString::number(ticks)));
    // The text stays 00:00 until the position reaches 1 s.
    QCOMPARE(text.count(), 0);
    QCOMPARE(clock.positionText(), QStringLiteral("00:00"));

    // Paused: the exact position, and no ticks.
    clock.applySample(sample(0.6, m_now, false, 1, kDuration), false);
    QCOMPARE(clock.positionSeconds(), 0.6);
    QVERIFY(!clock.m_tickTimer.isActive());
    m_now += 500 * kMs;
    // Resumed: the position goes on from the pause, frame by frame.
    clock.applySample(sample(0.6, m_now, true, 1, kDuration), false);
    QCOMPARE(clock.positionSeconds(), 0.6);
    QVERIFY(clock.nextTickNs().has_value());
    QVERIFY(*clock.nextTickNs() - m_now <= kFrameNs);
    const int ticksBeforeResume = ticks;
    playUntil(m_now + 200 * kMs);
    QVERIFY(ticks - ticksBeforeResume <= 12);
    QVERIFY(std::abs(clock.positionSeconds() - 0.8) <= 0.02);

    // A seek back to 0.1 s shows its target at once, then plays from it.
    clock.holdAt(0.1);
    QCOMPARE(clock.positionSeconds(), 0.1);
    QCOMPARE(clock.positionText(), QStringLiteral("00:00"));
    QVERIFY(!clock.m_tickTimer.isActive());
    m_now += 30 * kMs;
    clock.applySample(sample(0.1, m_now, true, 1, kDuration), true);
    QCOMPARE(clock.positionSeconds(), 0.1);
    const qint64 endsAt = m_now + 900 * kMs;
    playUntil(m_now + 1'000 * kMs);

    // Bounded by the screen's rate over all the playback, with the text's
    // ticks, and stopped at the end of the clip, which the playhead reached.
    const double playedSeconds = seconds(playedNs);
    QCOMPARE(text.count(), 1);
    QVERIFY2(ticks <= std::ceil(playedSeconds * 60.0) + text.count(),
             qPrintable(QStringLiteral("%1 ticks in %2 s").arg(ticks).arg(playedSeconds)));
    QVERIFY(!clock.m_tickTimer.isActive());
    QVERIFY(std::abs(clock.positionSeconds() - kDuration) <= kStep);
    // The text turned to 00:01 when the position reached the end, 1 s.
    QCOMPARE(clock.positionText(), QStringLiteral("00:01"));
    QVERIFY(textChangedAt >= endsAt && textChangedAt <= endsAt + kMs);
    QCOMPARE(clock.currentPositionSeconds(), kDuration);
}

void PlaybackClockTest::unknownDurationTicksOnlyAtSeconds() {
    // Before the duration is known, the seek bar's range is 1 s, so its
    // step is as short as a 1 s clip's.
    constexpr double kStep = 1.0 / 1598.0;
    PlaybackClock clock;
    attach(clock);
    clock.setPositionStepSeconds(kStep);
    clock.applySample(sample(0.2, kStart, true, 1, 0.0), true);
    QSignalSpy text(&clock, &PlaybackClock::positionTextChanged);
    // The first tick is when the text turns to 00:01.
    QVERIFY(dueIn(clock, 800));

    // Three seconds: a tick at 1, 2 and 3 s of the position, each for the
    // text.
    QList<qint64> tickTimes;
    while (clock.nextTickNs().has_value() && *clock.nextTickNs() <= kStart + 3000 * kMs) {
        tick(clock);
        tickTimes.push_back(m_now - kStart);
        QCOMPARE(clock.positionText(), PlaybackClock::formatPosition(clock.positionAt(m_now)));
    }
    QCOMPARE(tickTimes.size(), 3);
    for (qsizetype i = 0; i < tickTimes.size(); ++i) {
        const qint64 due = (800 + 1000 * i) * kMs;
        QVERIFY(tickTimes[i] >= due && tickTimes[i] <= due + kMs);
    }
    QCOMPARE(text.count(), 3);
    QCOMPARE(clock.positionText(), QStringLiteral("00:03"));
    m_now = kStart + 3000 * kMs;
    QVERIFY(std::abs(clock.currentPositionSeconds() - 3.2) < 1e-9);

    // A seek still shows its target at once, and the ticks wait for the
    // next second of the text.
    clock.holdAt(10.0);
    QCOMPARE(clock.positionSeconds(), 10.0);
    QCOMPARE(clock.positionText(), QStringLiteral("00:10"));
    clock.applySample(sample(10.0, m_now, true, 1, 0.0), true);
    QVERIFY(dueIn(clock, 1000));
    // Paused and resumed, the same.
    m_now += 100 * kMs;
    clock.applySample(sample(10.1, m_now, false, 1, 0.0), false);
    QVERIFY(!clock.m_tickTimer.isActive());
    QCOMPARE(clock.positionSeconds(), 10.1);
    m_now += 1000 * kMs;
    clock.applySample(sample(10.1, m_now, true, 1, 0.0), false);
    QVERIFY(dueIn(clock, 900));

    // Once the duration is known, the playhead moves again, frame by frame.
    clock.setDurationSeconds(200.0);
    QVERIFY(clock.nextTickNs().has_value());
    QVERIFY(*clock.nextTickNs() - m_now <= clock.frameIntervalNs());
}

void PlaybackClockTest::samplesKeepAShortTracksPlayheadToItsFrames() {
    // The 1 s clip again, with the engine's samples every 20 to 50 ms, each
    // a little off, as a sink quantizes them: each corrects the position,
    // and may cross pixels between the clock's ticks.
    constexpr double kDuration = 1.0;
    constexpr double kStep = kDuration / 1598.0;
    constexpr qint64 kFrameNs = 16'666'667;
    constexpr std::array<int, 7> kSampleGapsMs{20, 33, 47, 25, 41, 50, 28};
    constexpr std::array<double, 4> kSampleOffsets{0.0, -0.003, 0.002, -0.001};
    PlaybackClock clock;
    attach(clock);
    clock.setFrameRate(60.0);
    clock.setPositionStepSeconds(kStep);
    clock.applySample(sample(0.0, kStart, true, 1, kDuration), true);
    QList<qint64> movedAt;
    connect(&clock, &PlaybackClock::positionChanged, &clock, [&]() { movedAt.push_back(m_now); });
    QSignalSpy text(&clock, &PlaybackClock::positionTextChanged);
    QSignalSpy jumped(&clock, &PlaybackClock::positionJumped);

    int ticks = 0;
    int samples = 0;
    const qint64 end = kStart + 900 * kMs;
    qint64 nextSampleAt = kStart + kSampleGapsMs[0] * kMs;
    while (m_now < end) {
        if (nextSampleAt <= end && nextSampleAt <= tickDueAt(clock)) {
            m_now = nextSampleAt;
            const qint64 sampledAt = nextSampleAt - 2 * kMs;
            clock.applySample(
                sample(seconds(sampledAt - kStart) + kSampleOffsets[samples % kSampleOffsets.size()],
                       sampledAt, true, 1, kDuration),
                false);
            ++samples;
            nextSampleAt += kSampleGapsMs[samples % kSampleGapsMs.size()] * kMs;
        } else if (tickDueAt(clock) <= end) {
            tick(clock);
            ++ticks;
        } else {
            m_now = end;
        }
        // The playhead is at most a frame behind the position.
        QVERIFY(std::abs(clock.positionSeconds() - clock.positionAt(m_now)) <= 0.02);
    }
    QVERIFY(samples >= 20);
    // No sample started over.
    QCOMPARE(jumped.count(), 0);

    // Each move of the playhead, by a tick or by a sample, a frame or more
    // after the last; it still moved about every frame.
    for (qsizetype i = 1; i < movedAt.size(); ++i) {
        QVERIFY2(movedAt[i] - movedAt[i - 1] >= kFrameNs,
                 qPrintable(QStringLiteral("moves %1 ns apart at %2 ms")
                                .arg(movedAt[i] - movedAt[i - 1])
                                .arg((movedAt[i] - kStart) / kMs)));
    }
    QVERIFY2(movedAt.size() <= 54 && movedAt.size() >= 45, qPrintable(QString::number(movedAt.size())));
    QVERIFY2(ticks <= 54 + text.count(), qPrintable(QString::number(ticks)));
    // The clip's first second, which the text names throughout.
    QCOMPARE(text.count(), 0);
    QCOMPARE(clock.positionText(), PlaybackClock::formatPosition(clock.positionAt(m_now)));
}

void PlaybackClockTest::sparseStepsAfterASeekComeAtTheirBoundaries() {
    // A step of 100 ms, longer than a frame.
    PlaybackClock clock;
    attach(clock);
    clock.setFrameRate(60.0);
    clock.setPositionStepSeconds(0.1);
    clock.applySample(sample(10.0, kStart, true), true);
    QVERIFY(dueIn(clock, 50));
    tick(clock);
    QVERIFY(clock.positionSeconds() >= 10.05 && clock.positionSeconds() <= 10.051);
    // A seek 5 ms after that step, to 1 ms before a boundary: the playhead
    // takes the boundary when it comes, though it moved less than a frame
    // ago.
    m_now += 5 * kMs;
    clock.holdAt(10.149);
    QCOMPARE(clock.positionSeconds(), 10.149);
    clock.applySample(sample(10.149, m_now, true), true);
    QVERIFY(dueIn(clock, 1));
    tick(clock);
    QVERIFY(clock.positionSeconds() >= 10.15 && clock.positionSeconds() <= 10.151);
    // And the boundaries after it, each at most a millisecond late; the
    // text's tick at 11 s comes between them.
    for (int i = 0; i < 9; ++i) {
        const double boundary = 10.25 + 0.1 * i;
        tick(clock);
        if (clock.positionSeconds() < boundary - 0.05) {
            QCOMPARE(clock.positionText(), QStringLiteral("00:11"));
            tick(clock);
        }
        QVERIFY2(clock.positionSeconds() >= boundary && clock.positionSeconds() <= boundary + 0.0011,
                 qPrintable(QString::number(clock.positionSeconds(), 'f', 6)));
    }
}

void PlaybackClockTest::frameRateFollowsTheScreen() {
    PlaybackClock clock;
    attach(clock);
    QSignalSpy changed(&clock, &PlaybackClock::frameRateChanged);
    QCOMPARE(clock.frameRate(), PlaybackClock::kDefaultFrameRate);
    // A screen that reports no rate keeps the default.
    clock.setFrameRate(0.0);
    clock.setFrameRate(std::numeric_limits<double>::quiet_NaN());
    QCOMPARE(changed.count(), 0);
    QCOMPARE(clock.frameRate(), PlaybackClock::kDefaultFrameRate);

    // A 144 Hz screen: ticks 7 ms apart for a step of 1 ms.
    clock.setPositionStepSeconds(0.001);
    clock.applySample(sample(10.0, kStart, true), true);
    clock.setFrameRate(144.0);
    QCOMPARE(changed.count(), 1);
    QCOMPARE(clock.frameIntervalNs(), qint64{6'944'445});
    tick(clock);
    QVERIFY(dueIn(clock, 7));
    // Back to 60 Hz, the next tick waits for a frame of it.
    clock.setFrameRate(60.0);
    QCOMPARE(changed.count(), 2);
    QVERIFY(dueIn(clock, 17));
    clock.setFrameRate(-1.0);
    QCOMPARE(clock.frameRate(), PlaybackClock::kDefaultFrameRate);
    QCOMPARE(changed.count(), 2);
}

int main(int argc, char **argv) {
    // No desktop session's platform theme; TestSessionIsolation.h.
    isolateFromDesktopSession();
    QCoreApplication app(argc, argv);
    PlaybackClockTest test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}
#include "tst_playback_clock.moc"
