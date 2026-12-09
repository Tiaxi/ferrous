# SPDX-License-Identifier: GPL-3.0-or-later
# Fails unless the tests' font configuration (FONTCONFIG_FILE, set where the
# tests are added; tests/fonts.conf.in) gives the families the app uses, in
# every weight and slant it draws them in, the faces the system's own
# configuration gives them. FC_MATCH is fontconfig's fc-match; WORK is a
# directory of the check's own, an empty home and XDG directories for the
# system's configuration, so that no user configuration or font counts.
foreach(variable IN ITEMS FC_MATCH WORK)
    if(NOT ${variable})
        message(FATAL_ERROR "Set ${variable}.")
    endif()
endforeach()

set(test_config "$ENV{FONTCONFIG_FILE}")
if(test_config STREQUAL "" OR NOT EXISTS "${test_config}")
    message(FATAL_ERROR "The tests run without a font configuration of their own (FONTCONFIG_FILE '${test_config}').")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/home" "${WORK}/config" "${WORK}/data" "${WORK}/cache")

function(match out pattern config)
    if(config)
        set(environment "FONTCONFIG_FILE=${config}")
    else()
        set(environment --unset=FONTCONFIG_FILE --unset=FONTCONFIG_PATH)
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env ${environment}
            "HOME=${WORK}/home" "XDG_CONFIG_HOME=${WORK}/config" "XDG_DATA_HOME=${WORK}/data"
            "XDG_CACHE_HOME=${WORK}/cache"
            "${FC_MATCH}" --format "%{family[0]}:%{style[0]}:%{file}:%{index}" "${pattern}"
        OUTPUT_VARIABLE matched
        ERROR_VARIABLE errors
        RESULT_VARIABLE result
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "fc-match '${pattern}' failed: ${errors}")
    endif()
    set(${out} "${matched}" PARENT_SCOPE)
endfunction()

set(failures "")
# Qt's default family, the generic ones, and Noto Sans as the app draws it.
foreach(family IN ITEMS "Sans Serif" "sans-serif" "monospace" "Noto Sans")
    foreach(style IN ITEMS "" ":demibold" ":bold" ":italic" ":bold:italic")
        match(system "${family}${style}" "")
        match(tests "${family}${style}" "${test_config}")
        if(NOT system STREQUAL tests)
            string(APPEND failures "\n  ${family}${style}: the system's ${system}, the tests' ${tests}")
        endif()
    endforeach()
endforeach()
file(REMOVE_RECURSE "${WORK}")
if(failures)
    message(FATAL_ERROR "The tests' fonts are not the system's:${failures}")
endif()
