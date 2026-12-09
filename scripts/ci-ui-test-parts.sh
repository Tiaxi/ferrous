#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Splits the UI tests between CI's parallel jobs by what each test took in
# earlier runs, so that the parts take about as long, and records those times.
#
#   ci-ui-test-parts.sh times <ctest-junit> <run> <costs> <out>
#                             [<name>=<seconds>...]
#       Writes each test's seconds from CTest's JUnit file (ctest
#       --output-junit), and the extra entries given, to <out>, marked as
#       run <run>, a number that grows with each run, such as GitHub's run ID.
#       The seconds are scaled to the times in <costs>, which the part was
#       planned with: CI's runners differ in speed, a part's by half again
#       from the other's in one run, and a slow runner's times would make
#       its tests look slow to the next runs' plans.
#   ci-ui-test-parts.sh merge <out> [<times>...]
#       Writes every test's seconds from the times files to <out>; for a test
#       in more than one, those of the latest run. Missing files are skipped.
#   ci-ui-test-parts.sh plan <costs> <build-dir> <part> <parts> <tests-out>
#                            <cost-data-out> [<part>=<name>...]
#       Writes the names of the build's tests that part <part> of <parts>
#       runs to <tests-out>, for ctest --tests-from-file, and every test's
#       expected seconds to <cost-data-out> in CTest's format, so that the
#       part starts its longest tests first. Each <part>=<name> adds the
#       seconds of the costs' entry <name>, such as a step that runs after
#       CTest, to that part.
#
# The parts are made the same way in each job, so that between them they run
# every test once: the longest test goes first, each to the part with the
# least seconds so far. A test without a time of its own is given its
# shards' or its unsharded test's, as when its shard count changes, or else
# the median test's.

set -euo pipefail
# Numbers with a decimal point, and file names sorted alike, in any locale.
export LC_ALL=C

usage() {
    sed -n '4,25p' "$0" | sed 's/^# \{0,1\}//' >&2
    exit 2
}

# Prints "name seconds" for each test case in CTest's JUnit file.
junit_times() {
    awk '
        /<testcase / {
            name = ""; time = ""
            if (match($0, / name="[^"]*"/)) name = substr($0, RSTART + 7, RLENGTH - 8)
            if (match($0, / time="[^"]*"/)) time = substr($0, RSTART + 7, RLENGTH - 8)
            if (name != "" && name !~ /[ \t]/ && time ~ /^[0-9.eE+-]+$/)
                printf "%s %.2f\n", name, time
        }
    ' "$1"
}

command_times() {
    [[ $# -ge 4 ]] || usage
    local junit="$1" run="$2" costs="$3" out="$4"
    shift 4
    [[ "${run}" =~ ^[0-9]+$ ]] || { echo "ci-ui-test-parts: the run must be a number, not '${run}'." >&2; exit 2; }
    [[ -f "${costs}" ]] || costs=/dev/null
    local measured entry
    measured="$(
        junit_times "${junit}"
        for entry in "$@"; do
            [[ "${entry}" =~ ^[^=[:space:]]+=[0-9]+([.][0-9]+)?$ ]] \
                || { echo "ci-ui-test-parts: '${entry}' is not <name>=<seconds>." >&2; exit 2; }
            echo "${entry%%=*} ${entry#*=}"
        done
    )"
    # The runner's speed: the measured seconds of the tests over 1 s in the
    # costs, over their costs, when those add up to a minute or more.
    awk -v costs="${costs}" -v run="${run}" '
        BEGIN {
            while ((getline line < costs) > 0) {
                if (line ~ /^#/ || split(line, field, " ") != 2) continue
                known[field[1]] = field[2] + 0
            }
        }
        { name[++count] = $1; seconds[count] = $2 + 0 }
        END {
            for (i = 1; i <= count; i++) {
                if (known[name[i]] > 1) { planned += known[name[i]]; measured += seconds[i] }
            }
            scale = planned >= 60 ? measured / planned : 1
            printf "The runner took %.2f times the planned seconds.\n", scale > "/dev/stderr"
            print "# run " run
            for (i = 1; i <= count; i++) printf "%s %.2f\n", name[i], seconds[i] / scale
        }
    ' <<<"${measured}" >"${out}"
}

command_merge() {
    [[ $# -ge 1 ]] || usage
    local out="$1"
    shift
    local files=() file
    for file in "$@"; do
        [[ -f "${file}" ]] && files+=("${file}")
    done
    # Into a file of its own first, as <out> may be one of the files.
    local merged
    merged="$(mktemp)"
    if [[ ${#files[@]} -gt 0 ]]; then
        # Each line as "run name seconds", sorted by run, so the latest run's
        # seconds for a test are the last read; marked as that latest run.
        awk '
            FNR == 1 { run = 0 }
            /^# run [0-9]+$/ { run = $3; next }
            /^#/ || NF != 2 { next }
            { print run, $1, $2 }
        ' "${files[@]}" | sort -s -n -k1,1 | awk '
            { seconds[$2] = $3; latest = $1 }
            END {
                if (latest != "") print "# run " latest
                for (name in seconds) print name, seconds[name]
            }
        ' | LC_ALL=C sort >"${merged}"
    fi
    mv -f -- "${merged}" "${out}"
}

command_plan() {
    [[ $# -ge 6 ]] || usage
    local costs="$1" build="$2" part="$3" parts="$4" tests_out="$5" cost_data_out="$6"
    shift 6
    [[ "${parts}" =~ ^[1-9][0-9]*$ && "${part}" =~ ^[1-9][0-9]*$ && "${part}" -le "${parts}" ]] \
        || { echo "ci-ui-test-parts: part ${part} of ${parts} does not exist." >&2; exit 2; }
    local preload entry
    preload=""
    for entry in "$@"; do
        [[ "${entry}" =~ ^[1-9][0-9]*=[^[:space:]]+$ ]] \
            || { echo "ci-ui-test-parts: '${entry}' is not <part>=<name>." >&2; exit 2; }
        preload+="${entry} "
    done
    local tests
    tests="$(ctest --test-dir "${build}" -N | awk '
        /^ *Test +#[0-9]+: / { sub(/^ *Test +#[0-9]+: /, ""); print }
    ')"
    if [[ -z "${tests}" ]]; then
        echo "ci-ui-test-parts: ${build} has no tests." >&2
        exit 1
    fi
    [[ -f "${costs}" ]] || costs=/dev/null
    # The plan, as "part seconds name" lines.
    local plan
    plan="$(awk -v costs="${costs}" -v parts="${parts}" -v preload="${preload}" '
        function shard_base(name) {
            if (match(name, /_shard_[0-9]+_of_[0-9]+$/)) return substr(name, 1, RSTART - 1)
            return ""
        }
        function shard_count(name) {
            match(name, /_of_[0-9]+$/)
            return substr(name, RSTART + 4) + 0
        }
        BEGIN {
            while ((getline line < costs) > 0) {
                if (line ~ /^#/ || split(line, field, " ") != 2) continue
                known[field[1]] = field[2] + 0
                base = shard_base(field[1])
                if (base != "") shards_total[base] += field[2]
            }
        }
        { tests[++count] = $0 }
        END {
            # The median of the known times of the build'"'"'s tests.
            n = 0
            for (i = 1; i <= count; i++) if (tests[i] in known) values[++n] = known[tests[i]]
            for (i = 2; i <= n; i++) {
                v = values[i]
                for (j = i - 1; j >= 1 && values[j] > v; j--) values[j + 1] = values[j]
                values[j + 1] = v
            }
            median = n == 0 ? 1 : (n % 2 ? values[(n + 1) / 2] : (values[n / 2] + values[n / 2 + 1]) / 2)
            for (i = 1; i <= count; i++) {
                name = tests[i]
                base = shard_base(name)
                if (name in known) cost[name] = known[name]
                else if (base != "" && base in shards_total) cost[name] = shards_total[base] / shard_count(name)
                else if (base != "" && base in known) cost[name] = known[base] / shard_count(name)
                else if (name in shards_total) cost[name] = shards_total[name]
                else cost[name] = median
            }
            for (p = 1; p <= parts; p++) load[p] = 0
            split(preload, entries, " ")
            for (e in entries) {
                split(entries[e], kv, "=")
                if (kv[1] <= parts && kv[2] in known) load[kv[1]] += known[kv[2]]
            }
            # Longest first; equal ones by name, so that each job makes the
            # same parts.
            for (i = 1; i <= count; i++) order[i] = tests[i]
            for (i = 2; i <= count; i++) {
                t = order[i]
                for (j = i - 1; j >= 1 && (cost[order[j]] < cost[t] || (cost[order[j]] == cost[t] && order[j] > t)); j--)
                    order[j + 1] = order[j]
                order[j + 1] = t
            }
            for (i = 1; i <= count; i++) {
                best = 1
                for (p = 2; p <= parts; p++) if (load[p] < load[best]) best = p
                load[best] += cost[order[i]]
                printf "%d %.2f %s\n", best, cost[order[i]], order[i]
            }
            for (p = 1; p <= parts; p++) printf "part %d: %.0f s\n", p, load[p] > "/dev/stderr"
        }
    ' <<<"${tests}")"
    awk -v part="${part}" '$1 == part { print $3 }' <<<"${plan}" >"${tests_out}"
    {
        awk '{ print $3, 1, $2 }' <<<"${plan}"
        echo "---"
    } >"${cost_data_out}"
}

[[ $# -ge 1 ]] || usage
command="$1"
shift
case "${command}" in
    times) command_times "$@" ;;
    merge) command_merge "$@" ;;
    plan) command_plan "$@" ;;
    *) usage ;;
esac
