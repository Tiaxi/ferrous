// SPDX-License-Identifier: GPL-3.0-or-later

#include <QtTest/QtTest>

#include "TestMainWindowLoads.h"

// The budget of Main.qml loads (#994) fails the first load past it, and only
// that one, without loading a window: the counter is all the guard is.
class MainWindowLoadsTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        // This process's counts are no test's loads.
        qunsetenv("FERROUS_TEST_MAIN_WINDOW_LOADS_LOG");
    }

    // First, while this process has made no loads.
    void countsWithoutABudgetWhenNoneIsSet() {
        qunsetenv("FERROUS_TEST_MAIN_WINDOW_LOADS");
        QCOMPARE(MainWindowLoads::count(), 0);
        MainWindowLoads::count(__FILE__, __LINE__);
        QCOMPARE(MainWindowLoads::count(), 1);
    }

    void failsTheFirstLoadPastTheBudget() {
        const int before = MainWindowLoads::count();
        qputenv("FERROUS_TEST_MAIN_WINDOW_LOADS", QByteArray::number(before + 1));
        qputenv("FERROUS_TEST_NAME", "the_probe");

        MainWindowLoads::count(__FILE__, __LINE__);
        QCOMPARE(MainWindowLoads::count(), before + 1);

        // An expected failure passes only if the load fails: without one,
        // the comparison after it passes unexpectedly, which fails this test.
        QEXPECT_FAIL("", "the load is over the budget", Continue);
        MainWindowLoads::count(__FILE__, __LINE__);
        QCOMPARE(MainWindowLoads::count(), before + 2);

        // The test that made it has failed; later loads add no failures.
        MainWindowLoads::count(__FILE__, __LINE__);
        QCOMPARE(MainWindowLoads::count(), before + 3);
    }

    void failureNamesTheTestAndWhereItsBudgetIs() {
        qputenv("FERROUS_TEST_NAME", "the_probe");
        const QString message = MainWindowLoads::overBudget(4, 3);
        QVERIFY2(message.startsWith(QStringLiteral("Main.qml load 4 is over the budget of 3 loads")),
                 qPrintable(message));
        QVERIFY2(message.contains(QStringLiteral("ui/tests/main-window-loads.txt gives the_probe")),
                 qPrintable(message));
    }
};

QTEST_GUILESS_MAIN(MainWindowLoadsTest)
#include "tst_main_window_loads.moc"
