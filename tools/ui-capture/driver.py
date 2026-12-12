#!/usr/bin/env python3
"""Drives a Ferrous build offscreen with shotprobe.so for screenshots.

Isolation: own HOME/XDG_* dirs and TMPDIR under <work>/run/<name>, a short private XDG_RUNTIME_DIR
(session_runtime_dir), a private session bus (dbus-run-session), no display variables, fakeaudiosink. The app
falls back to autoaudiosink (a real device) when it cannot create the sink it is given, so no app starts unless
fakeaudiosink can be created (require_fake_sink). No network: every app runs behind a proxy that refuses
every request (REFUSING_PROXY; offline_env, App.block_network), so a state that starts a real request (the
iTunes dialog's search) fails at once and nothing leaves the machine.

Environment:
  SHOT_APP   the ferrous binary to run (required)
  SHOT_OUT   where grab() writes PNGs (default <work>/shots)
  SHOT_WORK  the work folder: fixtures/, run/ and probe/ (the built probes);
             default $XDG_CACHE_HOME/ferrous-ui-capture
  SHOT_PROBE_DIR  where build_probes.sh put shotprobe.so and iconprobe (default <work>/probe); PROBE_DIR
             below is the one place the harness's Python resolves it
"""
import os
import shutil
import signal
import subprocess
import tempfile
import time
import weakref



def default_work():
    cache = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    return os.path.join(cache, "ferrous-ui-capture")


# Resolved: no symlink in the app's paths (a path the app compares with another must not differ by one).
WORK = os.path.realpath(os.environ.get("SHOT_WORK") or default_work())
# The probes are built into the real work folder (build_probes.sh, which shoot_round.sh gives SHOT_PROBE_DIR);
# LD_PRELOAD and the icon lookup (states.py) take them from there.
PROBE_DIR = os.path.realpath(os.environ.get("SHOT_PROBE_DIR") or os.path.join(WORK, "probe"))
PROBE = os.path.join(PROBE_DIR, "shotprobe.so")
ICONPROBE = os.path.join(PROBE_DIR, "iconprobe")
# Under neutral_ns.sh the same folder at a neutral path (/mnt/ferrous): the app is given only those paths.
WORK = os.environ.get("SHOT_NEUTRAL_WORK") or WORK
APP = os.environ["SHOT_APP"]
LIB = os.path.join(WORK, "fixtures", "library")
SHOTS = os.environ.get("SHOT_OUT", os.path.join(WORK, "shots"))

SETTINGS = """volume_cubic=1.0000
volume=0.500000
fft_size=2048
spectrogram_view_mode=per_channel
spectrogram_display_mode=centered
viewer_fullscreen_mode=whole_screen
db_range=120.00
log_scale=0
show_fps=0
show_level_meter=0
prevent_display_sleep_in_fullscreen=0
show_spectrogram_crosshair=1
show_spectrogram_scale=0
channel_buttons_visibility=1
spectrogram_zoom_enabled=1
system_media_controls_enabled=1
library_sort_mode=0
library_watch_enabled=0
window_geometry=0,0,{w},{h}
window_maximized=0
visualization_mode=0
follow_current_track=1
"""


_FAKE_SINK_OK = False


def require_fake_sink():
    """Raises unless GStreamer can create and run fakeaudiosink, the sink every app is given. The app falls back
    to autoaudiosink, a real audio device, when its sink cannot be created, so a missing plugin would play the
    fixtures aloud: fail closed instead. Checked once per process, with a GStreamer registry in the work folder
    (never the user's cache)."""
    global _FAKE_SINK_OK
    if _FAKE_SINK_OK:
        return
    os.makedirs(os.path.join(WORK, "run"), exist_ok=True)
    env = dict(os.environ, GST_REGISTRY=os.path.join(WORK, "run", "gst-registry-sinkcheck.bin"))
    try:
        r = subprocess.run(["gst-launch-1.0", "-q", "audiotestsrc", "num-buffers=1", "!", "fakeaudiosink"],
                           env=env, capture_output=True, text=True, timeout=60)
        ok, why = r.returncode == 0, (r.stderr or r.stdout).strip()[-300:]
    except (OSError, subprocess.TimeoutExpired) as e:
        ok, why = False, str(e)
    if not ok:
        raise RuntimeError("GStreamer cannot create fakeaudiosink, and the app would fall back to a real audio "
                           "device: install gstreamer1-plugins-bad-free (Fedora) and gst-launch-1.0 (gstreamer1). "
                           + why)
    _FAKE_SINK_OK = True


def kdeglobals(scheme, pt=10, anim_off=False):
    src = f"/usr/share/color-schemes/{scheme}.colors"
    with open(src, encoding="utf-8") as f:
        text = f.read()
    icon = "breeze-dark" if "Dark" in scheme else "breeze"
    return (text + f"\n[General]\nColorScheme={scheme}\nfont=Noto Sans,{pt},-1,5,400,0,0,0,0,0,0,0,0,0,0,1\n"
            f"fixed=Hack,{pt},-1,5,400,0,0,0,0,0,0,0,0,0,0,1\n"
            f"smallestReadableFont=Noto Sans,{max(8, pt - 2)},-1,5,400,0,0,0,0,0,0,0,0,0,0,1\n"
            f"[Icons]\nTheme={icon}\n[KDE]\nwidgetStyle=Breeze\n"
            + ("AnimationDurationFactor=0\n" if anim_off else ""))


# Every environment variable through which Qt scales a program by itself. Under KWin the app is scaled by the
# output's scale alone, as on Plasma: with QT_SCALE_FACTOR, QtWayland opens a menu window at half its offset from
# its window (#665).
QT_SCALE_VARS = ("QT_SCALE_FACTOR", "QT_SCREEN_SCALE_FACTORS", "QT_ENABLE_HIGHDPI_SCALING",
                 "QT_AUTO_SCREEN_SCALE_FACTOR", "QT_SCALE_FACTOR_ROUNDING_POLICY", "QT_USE_PHYSICAL_DPI")
# The output `kwin_wayland --virtual` makes, by the name its output configuration matches it by.
KWIN_OUTPUT = "Virtual-0"


def kwin_output_size(size):
    """The virtual KWin output's size (logical px) for a main window of `size`: room for menus and dialogs."""
    return size[0] + 400, size[1] + 400


def kwin_output_config(size, scale):
    """kwinoutputconfig.json for the virtual output: logical `size` at `scale`, so its mode is size * scale
    device px. KWin's --scale only sizes the virtual output's mode; its output configuration (generated with
    scale 1 for an output without a physical size) sets the scale, as System Settings does on Plasma."""
    import json
    w, h = (int(round(v * scale)) for v in size)
    return json.dumps([
        {"name": "outputs", "data": [{"connectorName": KWIN_OUTPUT, "scale": scale,
                                      "mode": {"basic": {"width": w, "height": h, "refreshRate": 60000}, "flags": 1}}]},
        {"name": "setups", "data": [{"lidClosed": False, "outputs": [
            {"enabled": True, "outputIndex": 0, "position": {"x": 0, "y": 0}, "priority": 0}]}]},
    ], indent=1) + "\n"


def kwin_session(iso, size, scale, script):
    """The command that runs `script` (which execs the app) under a nested, headless KWin whose output has
    `scale`, with the files it reads in the session folder `iso`: KWin's output configuration (in the session's
    XDG_CONFIG_HOME, iso/config) and the app's launcher, which sets no Qt scale variable, so the app takes its
    device pixel ratio from the output, as on Plasma."""
    ow, oh = kwin_output_size(size)
    os.makedirs(os.path.join(iso, "config"), exist_ok=True)
    with open(os.path.join(iso, "config", "kwinoutputconfig.json"), "w") as f:
        f.write(kwin_output_config((ow, oh), scale))
    launcher = os.path.join(iso, "launch.sh")
    with open(launcher, "w") as f:
        f.write("#!/bin/bash\nexport QT_QPA_PLATFORM=wayland WAYLAND_DISPLAY=shotwl\n"
                f"export LD_PRELOAD={PROBE}\n"
                f"unset {' '.join(QT_SCALE_VARS)}\n" + script + "\n")
    os.chmod(launcher, 0o755)
    return ["kwin_wayland", "--virtual", "--socket", "shotwl", "--width", str(ow), "--height", str(oh),
            "--scale", f"{scale:g}", "--no-lockscreen", "--no-global-shortcuts", "--no-kactivities",
            "--inputmethod", "/bin/true", "--exit-with-session", launcher]


# A proxy nothing listens on (port 9, discard): every request through it is refused at once, on this machine.
REFUSING_PROXY = ("127.0.0.1", 9)
HTTP_PROXY_TYPE = 3  # QNetworkProxy::HttpProxy, as the probe's netproxy reply gives the type
PROXY_VARS = ("http_proxy", "https_proxy", "all_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY")
NO_PROXY_VARS = ("no_proxy", "NO_PROXY")


def offline_env(env):
    """`env` with every request the app's Rust side makes (reqwest, which reads these variables: Last.fm) sent to
    REFUSING_PROXY, and no host exempt. Qt's own requests get the same proxy from App.block_network."""
    env = {k: v for k, v in env.items() if k not in NO_PROXY_VARS}
    url = "http://%s:%d" % REFUSING_PROXY
    env.update({k: url for k in PROXY_VARS})
    return env


def write_text(path, text):
    with open(path, "w") as f:
        f.write(text)


def app_caches():
    """The app's GStreamer registry and shader cache: one of each per worker (SHOT_CACHE_SLOT), so parallel apps
    never share them, and the same from round to round (one run at a time per work folder), so a run's workers
    don't all rebuild both as they start together: that saturated every CPU for the first states of each."""
    slot = os.environ.get("SHOT_CACHE_SLOT") or os.environ.get("SHOT_RUN_PREFIX", "run")
    return dict(GST_REGISTRY=os.path.join(WORK, "run", f"gst-registry-{slot}.bin"),
                MESA_SHADER_CACHE_DIR=os.path.join(WORK, "run", f"mesa-cache-{slot}"))


def session_runtime_dir():
    """A new XDG_RUNTIME_DIR for one session, private (mkdtemp makes it 700) and short: KWin's Wayland socket and
    the session bus's socket go in it, and a Unix socket's path has room for 107 bytes. Under <work>/run/<name>, a
    long work folder or round name put KWin's socket past that, and KWin could not start (#1012; #913 in
    run_under_kwin.sh). In the user's runtime folder where there is one, else in /tmp; a fresh name each, so
    parallel sessions never share one."""
    base = f"/run/user/{os.getuid()}"
    if not (os.path.isdir(base) and os.access(base, os.W_OK | os.X_OK)):
        base = "/tmp"
    return tempfile.mkdtemp(prefix="ferrous-shot-", dir=base)


class App:
    def __init__(self, name, scheme="BreezeLight", scale=1, size=(1600, 1000), fresh=True,
                 db_from=None, extra_env=None, font_pt=10, settings_extra="", anim_off=False, app_defaults=False,
                 bus_config=None):
        require_fake_sink()  # before anything starts: never an app that could play aloud
        self.name = name
        self.iso = os.path.join(WORK, "run", name)
        if fresh and os.path.isdir(self.iso):
            shutil.rmtree(self.iso)
        for d in ("home", "config/ferrous", "data/ferrous", "cache", "tmp", "probe"):
            os.makedirs(os.path.join(self.iso, d), exist_ok=True)
        write_text(os.path.join(self.iso, "config", "kdeglobals"), kdeglobals(scheme, font_pt, anim_off))
        # Lets this harness's Python call KWin's restricted org.kde.KWin.ScreenShot2 (window captures with
        # their decoration) and send input through its fake-input protocol (kwin_input.py) inside this isolated
        # session only: KWin allows callers whose executable a .desktop file declares with
        # X-KDE-DBUS-Restricted-Interfaces and X-KDE-Wayland-Interfaces.
        apps = os.path.join(self.iso, "data", "applications")
        os.makedirs(apps, exist_ok=True)
        import sys as _sys
        write_text(os.path.join(apps, "ferrous-shot-capture.desktop"),
            "[Desktop Entry]\nType=Application\nName=Ferrous shot capture\nNoDisplay=true\n"
            f"Exec={os.path.realpath(_sys.executable)}\n"
            "X-KDE-DBUS-Restricted-Interfaces=org.kde.KWin.ScreenShot2\n"
            "X-KDE-Wayland-Interfaces=org_kde_kwin_fake_input\n")
        settings = os.path.join(self.iso, "config", "ferrous", "settings.txt")
        if fresh or not os.path.exists(settings):
            # app_defaults: only the window's size and place, so the app starts with its own defaults (a new
            # install); every other session gets the harness's fixed settings
            text = (f"window_geometry=0,0,{size[0]},{size[1]}\nwindow_maximized=0\n" if app_defaults
                    else SETTINGS.format(w=size[0], h=size[1]))
            write_text(settings, text + settings_extra)
        if db_from:
            for suffix in ("", "-wal", "-shm"):
                p = db_from + suffix
                if os.path.exists(p):
                    shutil.copy(p, os.path.join(self.iso, "data", "ferrous", "library.sqlite3" + suffix))
        self.pdir = os.path.join(self.iso, "probe")
        fifo = os.path.join(self.pdir, "cmd")
        if os.path.exists(fifo):
            os.remove(fifo)
        os.mkfifo(fifo)
        self.replies = os.path.join(self.pdir, "reply.log")
        open(self.replies, "w").close()
        # Removed by quit(), which a failed start calls too; past that, at best once the App is collected or Python
        # exits normally (not when a signal kills it).
        self.runtime = session_runtime_dir()
        self._remove_runtime = weakref.finalize(self, shutil.rmtree, self.runtime, ignore_errors=True)
        env = {k: v for k, v in os.environ.items()
               if k not in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS",
                            "XDG_ACTIVATION_TOKEN", "DESKTOP_STARTUP_ID", "SESSION_MANAGER")}
        env.update({
            "HOME": os.path.join(self.iso, "home"),
            # the real home folder, which the probe's layout walk flags texts by (the app's own HOME is isolated)
            "SHOT_PRIVATE_HOME": os.path.expanduser("~"),
            "XDG_CONFIG_HOME": os.path.join(self.iso, "config"),
            "XDG_DATA_HOME": os.path.join(self.iso, "data"),
            "XDG_CACHE_HOME": os.path.join(self.iso, "cache"),
            "XDG_RUNTIME_DIR": self.runtime,
            "TMPDIR": os.path.join(self.iso, "tmp"),
            "QT_QPA_PLATFORM": "offscreen",
            "QT_QPA_PLATFORMTHEME": "kde",
            "QT_SCALE_FACTOR": str(scale),
            "QT_QUICK_BACKEND": "software" if os.environ.get("SHOT_SOFTWARE") else "",
            "FERROUS_GST_OUTPUT_SINK": "fakeaudiosink",
            **app_caches(),
            "LD_PRELOAD": PROBE,
            "SHOTPROBE_DIR": self.pdir,
            "LANG": "en_US.UTF-8",
            "LC_ALL": "en_US.UTF-8",
        })
        if not env["QT_QUICK_BACKEND"]:
            del env["QT_QUICK_BACKEND"]
        env.update(extra_env or {})
        env = offline_env(env)  # (after extra_env: nothing turns it off)
        self.log = open(os.path.join(self.iso, "app.log"), "w")
        # Inside the private bus: record the bus, then exec the app.
        script = ('busctl --user list --no-legend > "$SHOTPROBE_DIR/bus-before.txt" 2>&1; '
                  'echo "$DBUS_SESSION_BUS_ADDRESS" > "$SHOTPROBE_DIR/bus-address.txt"; '
                  f'exec "{APP}"')
        if bus_config is None:
            bus_config = os.path.join(self.iso, "session-bus.conf")
            sock = os.path.join(self.runtime, "bus")
            write_text(bus_config,
                '<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" '
                '"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">\n'
                '<busconfig><type>session</type>'
                f'<listen>unix:path={sock}</listen>'
                '<auth>EXTERNAL</auth>'
                '<policy context="default"><allow send_destination="*" eavesdrop="true"/>'
                '<allow eavesdrop="true"/><allow own="*"/></policy></busconfig>\n')
        screens = os.path.join(self.iso, "screens.json")
        sw, sh = max(size[0], 1600) + 400, max(size[1], 1000) + 400
        write_text(screens,
            '{"screens": [{"name": "Shot", "x": 0, "y": 0, '
            f'"width": {sw * scale}, "height": {sh * scale}, '
            f'"logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1}}]}}')
        env["QT_SCREEN_SCALE_FACTORS"] = f"Shot={scale}"
        env["QT_QPA_PLATFORM"] = f"offscreen:configfile={screens}"
        del env["QT_SCALE_FACTOR"]
        argv = ["bash", "-c", script]
        if os.environ.get("SHOT_KWIN"):
            argv = kwin_session(self.iso, size, scale, script)
            env.pop("LD_PRELOAD", None)  # (the launcher gives it to the app, not to KWin)
            for k in QT_SCALE_VARS:  # KWin is a Qt program too: it runs unscaled, its output is scaled
                env.pop(k, None)
            env["QT_QPA_PLATFORM"] = "offscreen"
        self.proc = subprocess.Popen(["dbus-run-session", f"--config-file={bus_config}", "--"] + argv,
                                     env=env, stdout=self.log, stderr=subprocess.STDOUT,
                                     start_new_session=True)
        self.n = 0
        self.fifo = None
        try:
            self.fifo = os.fdopen(os.open(fifo, os.O_RDWR), "w")
            self.wait_reply("0", 30)
            self.block_network()
        except Exception:
            self.quit()  # (an app that never answered is stopped too, and its runtime folder removed)
            raise

    def block_network(self):
        """Qt's application proxy (every QNetworkAccessManager's default, the iTunes search's among them) set to
        REFUSING_PROXY, as the probe's first command: the probe reads commands once the app's event loop runs,
        before any step. Loud when the app reports another proxy: then a state could reach the network."""
        host, port = REFUSING_PROXY
        got = str(self.cmd(f"netproxy {host} {port}")).split()
        if got != [str(HTTP_PROXY_TYPE), host, str(port)]:
            raise RuntimeError(f"the app's proxy is not {host}:{port} ({got}): its requests could leave the machine")

    def wait_reply(self, rid, timeout=20):
        # Only complete (newline-terminated) lines count: the probe may still be writing the last one,
        # and a reply read half-written is wrong data, e.g. "0 975 16" for "0 975 1600 25".
        end = time.time() + timeout
        prefix = f"R {rid} "
        if not hasattr(self, "_rbuf"):
            self._rbuf, self._rpos, self._got = b"", 0, {}
        polls = 0
        while time.time() < end:
            with open(self.replies, "rb") as f:
                f.seek(self._rpos)
                chunk = f.read()
            self._rpos += len(chunk)
            self._rbuf += chunk
            *lines, self._rbuf = self._rbuf.split(b"\n")
            for raw in lines:
                line = raw.decode("utf-8", errors="replace")
                if line.startswith("R "):
                    k, _, rest = line[2:].partition(" ")
                    self._got[k] = rest
            if rid in self._got:
                return self._got.pop(rid)
            if self.proc.poll() is not None:
                raise RuntimeError(f"app exited ({self.proc.returncode}); see {self.log.name}")
            # most replies come within a frame: poll fast first (1, 2, 4, 8, 16 ms), then every 20 ms
            time.sleep(min(0.02, 0.001 * (2 ** min(polls, 5))))
            polls += 1
        raise TimeoutError(f"no reply {rid}")

    def cmd(self, text, timeout=20):
        self.n += 1
        rid = str(self.n)
        self.fifo.write(f"{rid} {text}\n")
        self.fifo.flush()
        return self.wait_reply(rid, timeout)

    def ev(self, js, win=""):
        r = self.cmd(f"eval{('@' + win) if win else ''} {js}")
        if r.startswith("ERROR"):
            raise RuntimeError(f"{js}: {r}")
        import json
        return json.loads(r)[0]

    def ev_soft(self, js, win=""):
        try:
            return self.ev(js, win)
        except RuntimeError as e:
            print("  eval failed:", e)
            return None

    def wait_for(self, js, timeout=30, interval=0.25):
        end = time.time() + timeout
        while time.time() < end:
            if self.ev_soft(js):
                return True
            time.sleep(interval)
        print(f"  timeout waiting for {js}")
        return False

    def grab(self, name, win=""):
        os.makedirs(SHOTS, exist_ok=True)
        path = os.path.join(SHOTS, name + ".png")
        r = self.cmd(f"grab{('@' + win) if win else ''} {path}", timeout=30)
        print(f"  {name}: {r}")
        return path

    def quit(self):
        try:
            try:
                self.cmd("quit", timeout=5)
            except Exception:
                pass
            try:
                self.proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                os.killpg(self.proc.pid, signal.SIGTERM)  # own session: dbus-run-session + app only
                self.proc.wait(timeout=10)
            if self.fifo:
                self.fifo.close()
            self.log.close()
        finally:
            self._remove_runtime()
