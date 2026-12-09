#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Checks QTest's JUnit reports against a time budget for each test function,
# so that no test grows slow unnoticed (#994): a row (one data tag) may take
# up to the budget's row seconds, and a function, all its rows together in
# every process that ran them, its function seconds; a row that ran more
# than once counts once, at its longest. A function the budget file names is
# exempt.
#
#   check-test-time-budget.sh [--warn] <budget> <report>...
#
# The budget file has the lines
#   row <seconds>
#   function <seconds>
#   allow <Class>::<function> <reason>
# and comments that start with #. Prints the longest functions, and fails
# for a function over the budget; with --warn, it only warns. With
# GITHUB_ACTIONS set, each function over the budget is also an error (or a
# warning) annotation.

set -euo pipefail
# Numbers with a decimal point, and file names sorted alike, in any locale.
export LC_ALL=C

warn_only=""
if [[ "${1:-}" == --warn ]]; then
    warn_only=1
    shift
fi
if [[ $# -lt 1 ]]; then
    echo "usage: $(basename "$0") [--warn] <budget> <report>..." >&2
    exit 2
fi
budget="$1"
shift
if [[ $# -eq 0 ]]; then
    echo "check-test-time-budget: no reports to check." >&2
    exit 1
fi

# "<class>::<function> <row tag or -> <seconds>" for each test case: a
# function with data has a line for each row.
cases="$(awk '
    function unescape(text,    out, code, i, hex) {
        out = ""
        while (match(text, /&#x[0-9A-Fa-f]+;|&(amp|lt|gt|quot|apos);/)) {
            out = out substr(text, 1, RSTART - 1)
            code = substr(text, RSTART, RLENGTH)
            text = substr(text, RSTART + RLENGTH)
            if (code == "&amp;") out = out "\\&"
            else if (code == "&lt;") out = out "<"
            else if (code == "&gt;") out = out ">"
            else if (code == "&quot;") out = out "\""
            else if (code == "&apos;") out = out "'"'"'"
            else {
                hex = tolower(substr(code, 4, length(code) - 4))
                value = 0
                for (i = 1; i <= length(hex); i++) value = value * 16 + index("0123456789abcdef", substr(hex, i, 1)) - 1
                out = out (value >= 32 && value < 127 ? sprintf("%c", value) : "?")
            }
        }
        return out text
    }
    /<testcase / {
        if (!match($0, / name="[^"]*"/)) next
        name = unescape(substr($0, RSTART + 7, RLENGTH - 8))
        if (!match($0, / classname="[^"]*"/)) next
        class = unescape(substr($0, RSTART + 12, RLENGTH - 13))
        if (!match($0, / time="[^"]*"/)) next
        time = substr($0, RSTART + 7, RLENGTH - 8) + 0
        function_name = name
        tag = "-"
        if (match(name, /\(/)) {
            function_name = substr(name, 1, RSTART - 1)
            tag = substr(name, RSTART + 1, length(name) - RSTART - 1)
            gsub(/[ \t]/, "_", tag)
        }
        printf "%s::%s %s %.3f\n", class, function_name, tag, time
    }
' "$@")"

if [[ -z "${cases}" ]]; then
    echo "check-test-time-budget: the reports have no test cases." >&2
    exit 1
fi

awk -v budget="${budget}" -v annotate="${GITHUB_ACTIONS:-}" -v warn_only="${warn_only}" '
    BEGIN {
        row_limit = function_limit = -1
        while ((getline line < budget) > 0) {
            if (line ~ /^[ \t]*(#|$)/) continue
            split(line, field, /[ \t]+/)
            if (field[1] == "row") row_limit = field[2] + 0
            else if (field[1] == "function") function_limit = field[2] + 0
            else if (field[1] == "allow" && field[2] ~ /::/ && line ~ /^allow[ \t]+[^ \t]+[ \t]+[^ \t]/) allowed[field[2]] = 1
            else { print "check-test-time-budget: " budget ": cannot read \"" line "\"" > "/dev/stderr"; bad = 1 }
        }
        if (row_limit < 0 || function_limit < 0) {
            print "check-test-time-budget: " budget " needs a row and a function line." > "/dev/stderr"
            bad = 1
        }
        if (bad) exit 2
    }
    # A row that ran more than once, as under another scale factor, counts
    # once, at its longest.
    {
        key = $1 SUBSEP $2
        if (!(key in row) || $3 > row[key]) row[key] = $3
    }
    END {
        if (bad) exit 2
        for (key in row) {
            split(key, part, SUBSEP)
            f = part[1]
            total[f] += row[key]
            if (row[key] > longest[f]) { longest[f] = row[key]; longest_tag[f] = part[2] }
            rows[f]++
        }
        for (f in total) {
            order[++count] = f
        }
        for (i = 2; i <= count; i++) {
            f = order[i]
            for (j = i - 1; j >= 1 && total[order[j]] < total[f]; j--) order[j + 1] = order[j]
            order[j + 1] = f
        }
        printf "The longest of %d test functions (budget: %g s a row, %g s a function):\n", count, row_limit, function_limit
        for (i = 1; i <= count && i <= 15; i++) {
            f = order[i]
            printf "  %7.2f s  %s (%d rows, longest %.2f s)%s\n", total[f], f, rows[f], longest[f], (f in allowed ? ", allowed" : "")
        }
        for (i = 1; i <= count; i++) {
            f = order[i]
            if (f in allowed) { used[f] = 1; continue }
            over = ""
            if (total[f] > function_limit) over = sprintf("%.2f s in all, over the %g s a function may take", total[f], function_limit)
            else if (longest[f] > row_limit) over = sprintf("its row %s took %.2f s, over the %g s a row may take", longest_tag[f], longest[f], row_limit)
            if (over == "") continue
            failed++
            message = f ": " over ". Make it faster, or add it to the budget with the reason it needs the time."
            if (annotate != "") printf "::%s title=Test time budget::%s\n", (warn_only ? "warning" : "error"), message
            else print message > "/dev/stderr"
        }
        for (f in allowed) if (!(f in used) && !(f in total)) unused = unused " " f
        if (unused != "") print "Not run in these reports, though the budget allows them:" unused
        exit failed && !warn_only ? 1 : 0
    }
' <<<"${cases}"
