#!/usr/bin/env python3
"""The chrome's heights in every capture, so a round that grows the menu bar, the transport band or the status bar
shows it in the facts (#787: the transport band grew from 48 to 80 px at 10 pt over two fixes, and nothing measured
it at rest).

The probe's layout walk records the main window's chrome items (`lcChrome` in shotprobe.cpp: CHROME_ITEMS, each
item's scene rect and whether it shows). From the walk of one whole-window shot at rest per session (REST: each
session's first line, which a focus capture of any scope also shoots, in the dark theme), this measures in logical
px the menu bar (0 while it is hidden: Plasma's Global Menu has the menus), the transport band, the seam under it,
the status bar and the height left for the panes (the main split view).

    chrome.py ROUND_DIR [--compare EARLIER_ROUND_DIR] [--since EPOCH_SECONDS]

writes one fact per session and theme (`chrome-<session>` in facts.jsonl, which pack.py puts in CORE-FACTS.md and in
each focus pack's FOCUS-FACTS.md) and `chrome.txt`, the lines shoot_round.sh prints in its summary. With --compare,
any height that changed by more than TOLERANCE px since the earlier round is flagged there and in the facts. With
--since (the run's start), a rest shot from before it (a partial run that did not shoot its session or theme) is
said to be from an earlier run.
"""
import argparse
import json
import os
import sys

# (objectName, what it is): the items lcChrome in shotprobe.cpp records
CHROME_ITEMS = (("mainMenuBar", "menu bar"), ("transportBar", "transport band"), ("transportSeam", "seam"),
                ("mainSplit", "panes"), ("statusBar", "status bar"))
# the heights a comparison reads, as named in a measurement
PARTS = (("menu", "menu bar"), ("transport", "transport band"), ("status", "status bar"), ("panes", "panes"))
# (session, label, window size, font pt, focus tile variant as focus_select.tile_matches reads it), as
# states.SESSIONS has them (test_chrome.py): default, narrow, 24 pt, least window
SESSIONS = (("main", "default", (1600, 1000), 10, ""), ("narrow", "narrow", (1000, 720), 10, "1000x720"),
            ("bigfont", "24 pt", (1600, 1000), 24, "1600x1000_font24"),
            ("narrow-bigfont", "least window", (1000, 720), 24, "1000x720_font24"))
REST = ("main", "library-idle")  # (area, state): each session's first line, the library loaded, nothing playing
THEME = "dark"  # (the theme a focus capture shoots them in; the heights do not depend on it)
TOLERANCE = 3  # px: a change of more is flagged
KEY = "chrome-"


def measure(window):
    """The chrome's heights from the main window of a layout walk (its `windows` entry with `main`): a dict of
    window (w, h), menu (0 when hidden), menu_shown, transport, seam, status, panes and other (the window's height
    the rest leaves: 0 unless something else, such as the backend's error message, takes room). ValueError when
    the walk has no chrome or an item other than the menu bar is not shown."""
    chrome = window.get("chrome")
    if chrome is None:
        raise ValueError("the layout walk has no chrome (a probe from before shotprobe.cpp's lcChrome)")

    def height(name):
        it = chrome.get(name)
        if not it or not it.get("visible"):
            raise ValueError(f"{name} is {'not shown' if it else 'missing'}")
        return int(it["rect"][3])

    menu = chrome.get("mainMenuBar")
    shown = bool(menu and menu.get("visible"))
    w, h = window["size"]
    out = dict(window=[int(w), int(h)], menu=int(menu["rect"][3]) if shown else 0, menu_shown=shown,
               transport=height("transportBar"), seam=height("transportSeam"), status=height("statusBar"),
               panes=height("mainSplit"))
    out["other"] = out["window"][1] - out["menu"] - out["transport"] - out["seam"] - out["status"] - out["panes"]
    return out


def describe(m):
    """One measurement as text, e.g. "menu bar 30, transport band 80, seam 1, status bar 28, panes 861 of 1000"."""
    menu = str(m["menu"]) if m["menu_shown"] else "0 (hidden)"
    text = (f"menu bar {menu}, transport band {m['transport']}, seam {m['seam']}, status bar {m['status']}, "
            f"panes {m['panes']} of {m['window'][1]}")
    return text + (f", other {m['other']}" if m["other"] else "")


def compare(now, before, tolerance=TOLERANCE):
    """The heights that changed by more than `tolerance` px: [(part label, before, now)], in PARTS order. A menu bar
    shown in one and hidden in the other counts by its height."""
    return [(label, before[part], now[part]) for part, label in PARTS
            if part in before and abs(now[part] - before[part]) > tolerance]


def change_text(changes):
    return ", ".join(f"{label} {a} -> {b} ({b - a:+d})" for label, a, b in changes)


def read_facts(rd):
    """The chrome facts of a round folder: {(session, theme): fact}, the last line of each winning. A focus-only
    capture writes its facts in <round>-focus/: read when the round's own folder has none."""
    out = {}
    for d in (rd, rd.rstrip("/") + "-focus"):
        p = os.path.join(d, "facts.jsonl")
        if not os.path.exists(p):
            continue
        with open(p, encoding="utf-8") as lines:
            for ln in lines:
                try:
                    f = json.loads(ln)
                except ValueError:
                    continue
                if str(f.get("key", "")).startswith(KEY) and f.get("heights"):
                    out[(f["session"], f["theme"])] = f
        if out:
            break
    return out


def facts_line(facts):
    """The one line of FOCUS-FACTS.md and CORE-FACTS.md: every session's heights in one theme (dark when shot),
    and the theme that differs, if one does. `facts`: facts.jsonl's lines (any keys)."""
    by = {(f["session"], f["theme"]): f for f in facts if str(f.get("key", "")).startswith(KEY) and f.get("session")}
    parts = []
    for session, label, *_ in SESSIONS:
        themes = sorted({t for s, t in by if s == session}, key=lambda t: t != THEME)
        if not themes:
            parts.append(f"{label}: not shot in this run")
            continue
        f = by[(session, themes[0])]
        parts.append(f"{label} ({f.get('where', session)}): {f['summary']}")
        for t in themes[1:]:
            if by[(session, t)]["summary"] != f["summary"]:
                parts.append(f"{label}, {t}: {by[(session, t)]['summary']}")
    return ("The chrome's heights at rest (logical px, `main/library-idle`, from the layout walk; chrome.py): "
            + "; ".join(parts) + ".")


def rest_shots(rd):
    """The round's index entries of the rest shots: {(session, theme): entry}, the last entry of each winning (a
    partial run's index lists its own states after the earlier ones)."""
    out = {}
    entries = []
    idx = os.path.join(rd, "index")
    for name in sorted(os.listdir(idx)) if os.path.isdir(idx) else []:
        if name.endswith(".json"):
            with open(os.path.join(idx, name), encoding="utf-8") as f:
                entries += json.load(f)
    for e in entries:
        if (e.get("area"), e.get("state")) != REST or e.get("scale", 1) != 1 or e.get("window", "main") != "main":
            continue
        for session, _label, (w, h), pt, _variant in SESSIONS:
            if e.get("size") == f"{w}x{h}" and ("_font24" in e["file"]) == (pt == 24):
                out[(session, e["theme"])] = e
    return out


def run(rd, baseline=None, since=None):
    """Measures the rest shot of every session in the round `rd` that has one; returns (fact dicts, summary
    lines). `baseline`: an earlier round's folder to compare with; `since`: the run's start (epoch seconds)."""
    shots = rest_shots(rd)
    before = read_facts(baseline) if baseline else {}
    name = os.path.basename(baseline.rstrip("/")) if baseline else ""
    facts, lines = [], []
    for session, label, (w, h), pt, _variant in SESSIONS:
        where = f"{w}x{h}, {pt} pt"
        mine = []
        for theme in (THEME, "light" if THEME == "dark" else "dark"):
            e = shots.get((session, theme))
            if not e:
                continue
            suffix = e["file"][len(f"{REST[0]}_{REST[1]}_"):-len(".png")]
            fact = dict(key=f"{KEY}{session}", theme=theme, suffix=suffix, session=session, label=label, where=where)
            try:
                if not e.get("layout"):
                    raise ValueError("the shot has no layout walk")
                with open(os.path.join(rd, e["layout"]), encoding="utf-8") as f_:
                    win = next(w_ for w_ in json.load(f_)["windows"] if w_.get("main"))
                m = measure(win)
            except (OSError, ValueError, KeyError, StopIteration) as ex:
                fact.update(heights=None, summary=f"not measured ({ex})")
            else:
                fact.update(heights=m, summary=describe(m))
                old = before.get((session, theme)) or before.get((session, THEME))
                if baseline and old:
                    fact["changes"] = compare(m, old["heights"])
                    if fact["changes"]:
                        fact["summary"] += f"; CHANGED since {name}: {change_text(fact['changes'])}"
                if since is not None and os.path.getmtime(os.path.join(rd, e["layout"])) < since:
                    fact["earlier"] = True
                    fact["summary"] += " (shot in an earlier run of this round)"
            fact["text"] = f"Chrome, {label} ({where}, {theme}): {fact['summary']}"
            mine.append(fact)
        if not mine:
            lines.append(f"    {label}: not shot in this run")
        for i, f_ in enumerate(mine):
            if i == 0 or f_["summary"] != mine[0]["summary"]:  # (the other theme only where it differs)
                bad = f_["heights"] is None or f_.get("changes")
                lines.append(f"{'!!!' if bad else '   '} {label} ({where}{', ' + f_['theme'] if i else ''}): {f_['summary']}")
        facts += mine
    if baseline and not before:
        lines.append(f"    (no chrome heights in {baseline} to compare with)")
    head = "chrome heights at rest (logical px, main/library-idle" + (
        f"; compared with {name}, over {TOLERANCE} px flagged" if baseline else "") + "):"
    return facts, [head] + lines


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("round_dir")
    ap.add_argument("--compare", default="", help="an earlier round's folder, whose chrome heights to compare with")
    ap.add_argument("--since", type=float, default=None, help="the run's start: older rest shots are an earlier run's")
    o = ap.parse_args()
    if o.compare and not os.path.isdir(o.compare) and not os.path.isdir(o.compare.rstrip("/") + "-focus"):
        sys.exit(f"chrome.py: no round folder {o.compare} to compare with")
    facts, lines = run(o.round_dir, o.compare or None, o.since)
    with open(os.path.join(o.round_dir, "facts.jsonl"), "a", encoding="utf-8") as f:
        for f_ in facts:
            f.write(json.dumps(f_) + "\n")
    tmp = os.path.join(o.round_dir, "chrome.txt.tmp")
    with open(tmp, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    os.replace(tmp, os.path.join(o.round_dir, "chrome.txt"))
    print("\n".join(lines))


if __name__ == "__main__":
    main()
