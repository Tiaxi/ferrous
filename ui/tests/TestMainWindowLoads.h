// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QtTest/QtTest>

// The budget of Main.qml loads a test process keeps (#994). Each load
// builds the whole window, every dialog and viewer, and is most of what a
// UI test costs: a fixture made for every row, or a window for every check,
// multiplies it. CTest gives each test its budget from
// ui/tests/main-window-loads.txt in FERROUS_TEST_MAIN_WINDOW_LOADS, and its
// name in FERROUS_TEST_NAME; run by hand, without the variable, a test has
// none.

class MainWindowLoads {
public:
    // The loads so far in this process.
    static int count() { return instance().m_count; }

    // Counts a load of Main.qml, about to be made at `file`:`line`, and
    // fails the test that makes the first load past the process's budget.
    // The load still goes ahead, and the test on, failed.
    static void count(const char *file, int line) {
        MainWindowLoads &loads = instance();
        ++loads.m_count;
        bool known = false;
        const int budget = qEnvironmentVariableIntValue("FERROUS_TEST_MAIN_WINDOW_LOADS", &known);
        if (!known || loads.m_count <= budget || loads.m_count > budget + 1) {
            return;
        }
        QTest::qFail(qPrintable(overBudget(loads.m_count, budget)), file, line);
    }

    // What the failure of load `load`, past `budget`, says to do.
    static QString overBudget(int load, int budget) {
        return QStringLiteral("Main.qml load %1 is over the budget of %2 loads that ui/tests/main-window-loads.txt "
                              "gives %3. A load costs about half a second: check more in a window the test has "
                              "loaded, as runInTurn does (TestMainWindow.h), rather than load one for each row or "
                              "check. If the test needs the loads, raise the budget there and say why in the commit.")
            .arg(load)
            .arg(budget)
            .arg(qEnvironmentVariable("FERROUS_TEST_NAME", QStringLiteral("this test")));
    }

    MainWindowLoads(const MainWindowLoads &) = delete;
    MainWindowLoads &operator=(const MainWindowLoads &) = delete;

private:
    MainWindowLoads() = default;
    // With FERROUS_TEST_MAIN_WINDOW_LOADS_LOG naming a file, adds
    // "<test> <loads>" to it as the process ends, for the budget's numbers.
    ~MainWindowLoads() {
        const QString log = qEnvironmentVariable("FERROUS_TEST_MAIN_WINDOW_LOADS_LOG");
        if (log.isEmpty()) {
            return;
        }
        QFile file(log);
        if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            // One write, so that tests running at once don't mix their lines.
            file.write(qEnvironmentVariable("FERROUS_TEST_NAME", QStringLiteral("unnamed")).toUtf8() + ' '
                       + QByteArray::number(m_count) + '\n');
        }
    }

    static MainWindowLoads &instance() {
        static MainWindowLoads loads;
        return loads;
    }

    int m_count = 0;
};
