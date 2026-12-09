# SPDX-License-Identifier: GPL-3.0-or-later
# Fails unless the tests' QML disk cache, which every test run shares
# (QML_DISK_CACHE_PATH, set where the tests are added), is in BUILD_DIR, and
# never stands in for a QML file that has changed since it was compiled: an
# edited file, or one whose type a file it uses has changed. Each load is a
# process of its own, QML, Qt's qml runtime, as the tests' are, so that
# nothing a process holds of an earlier load takes part. WORK is a
# directory of the check's own.
foreach(variable IN ITEMS QML BUILD_DIR WORK)
    if(NOT ${variable})
        message(FATAL_ERROR "Set ${variable}.")
    endif()
endforeach()

set(cache "$ENV{QML_DISK_CACHE_PATH}")
if(cache STREQUAL "")
    message(FATAL_ERROR "The tests run without a QML disk cache of the build's own.")
endif()
cmake_path(IS_PREFIX BUILD_DIR "${cache}" NORMALIZE in_build)
if(NOT in_build)
    message(FATAL_ERROR "The tests' QML disk cache, ${cache}, is not in the build directory ${BUILD_DIR}.")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}" "${WORK}/home" "${WORK}/config" "${WORK}/data" "${WORK}/cache")
set(probe "${WORK}/Probe.qml")
set(part "${WORK}/Part.qml")
# Qt names a file's compiled unit after the SHA-1 of its path.
string(SHA1 probe_hash "${probe}")
string(SHA1 part_hash "${part}")
set(probe_unit "${cache}/${probe_hash}.qmlc")
set(part_unit "${cache}/${part_hash}.qmlc")
file(REMOVE "${probe_unit}" "${part_unit}")

# Probe.qml says the value of the Part it makes, and quits.
file(WRITE "${probe}" "import QtQml\n\nPart {\n    Component.onCompleted: {\n        console.warn(\"value \" + value)\n        Qt.quit()\n    }\n}\n")

function(write_part declaration)
    file(WRITE "${part}" "import QtQml\n\nQtObject {\n    ${declaration}\n}\n")
endfunction()

# Loads the probe, and fails unless it says `expected`: with user
# directories of the check's own and no desktop's platform theme, as the
# tests have (CTest's launcher does not run a script). Without a terminal,
# Qt logs to the journal where it can.
function(expect_value expected when)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env --unset=XDG_CURRENT_DESKTOP --unset=QT_QPA_PLATFORMTHEME
            "HOME=${WORK}/home" "XDG_CONFIG_HOME=${WORK}/config" "XDG_DATA_HOME=${WORK}/data"
            "XDG_CACHE_HOME=${WORK}/cache" QT_QPA_PLATFORM=offscreen QT_FORCE_STDERR_LOGGING=1
            "${QML}" "${probe}"
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output
        RESULT_VARIABLE result
        TIMEOUT 60
    )
    if(NOT result EQUAL 0 OR NOT output MATCHES "value ${expected}\n")
        message(FATAL_ERROR "${when}: the probe did not say \"value ${expected}\" (exit ${result}):\n${output}")
    endif()
endfunction()

write_part("property int value: 1")
expect_value(1 "First load")
if(NOT EXISTS "${probe_unit}")
    message(FATAL_ERROR "The first load left no compiled unit at ${probe_unit}: check how Qt names them.")
endif()

# The part's value changes; the probe says the new one.
write_part("property int value: 2")
expect_value(2 "After an edit of the part")

# The part's value changes type: the probe's unit was compiled against an
# int, and gives way. Its text would say the string as well, so the unit
# itself must be new.
file(SHA256 "${probe_unit}" int_unit)
write_part("property string value: \"three\"")
expect_value(three "After the part's value changed type")
file(SHA256 "${probe_unit}" string_unit)
if(string_unit STREQUAL int_unit)
    message(FATAL_ERROR "The probe's compiled unit was not rebuilt after its part's value changed type.")
endif()

# The probe itself changes.
file(READ "${probe}" source)
string(REPLACE "\"value \" + value" "\"value \" + value + \" edited\"" source "${source}")
file(WRITE "${probe}" "${source}")
expect_value("three edited" "After an edit of the probe")
file(SHA256 "${probe_unit}" edited_unit)
if(edited_unit STREQUAL string_unit)
    message(FATAL_ERROR "The probe's compiled unit was not rebuilt after its edit.")
endif()

file(REMOVE "${probe_unit}" "${part_unit}")
file(REMOVE_RECURSE "${WORK}")
