#!/usr/bin/env python3
"""Draws both screens of the Nokia 2660 Flip and handles its keys.

  flipd.py --preview DIR        render every screen to PNG with live data
  flipd.py --link SECONDS       wait for the phone in download mode, load the app, keep the USB link
  flipd.py --push               start the newest flip.bin on the phone over the running link
  flipd.py --ui                 draw the screens and handle keys; can be restarted while the link runs

The lists on the phone come from workdir/status.json (see status.example.json). It is only read.
"""
import argparse, json, os, pty, re, signal, struct, subprocess, sys, textwrap, threading, time
from datetime import datetime, timezone
from pathlib import Path

N = Path(__file__).resolve().parent.parent
WORK = N / "workdir"
APP = N / "tools/fpdoom/flip/flip.bin"
STATUS = WORK / "status.json"
CONF = N / "mac/flip.json"
EVENTS = WORK / "events.log"
WORK.mkdir(exist_ok=True)
from PIL import Image, ImageDraw, ImageFont

BLACK, WHITE, GREY, DIM, AMBER, RED = (0, 0, 0), (255, 255, 255), (170, 170, 170), (60, 60, 60), (255, 190, 0), (255, 95, 80)
KEYS = {0x01: "green", 0x04: "up", 0x05: "down", 0x06: "left", 0x07: "right", 0x08: "lsoft", 0x09: "rsoft",
        0x0d: "ok", 0x0e: "camera", 0x23: "#", 0x24: "volup", 0x25: "voldown", 0x2a: "*", 0xff: "red",
        **{0x30 + i: str(i) for i in range(10)}}

# Number-key console: from the home screen, each digit jumps straight to a mode.
CONSOLE = {"1": "note", "2": "home", "3": "jobs", "4": "claude"}

_fonts = {}
def font(size, weight="Regular"):
    if (size, weight) not in _fonts:
        f = ImageFont.truetype("/System/Library/Fonts/SFNS.ttf", size)
        f.set_variation_by_name(weight)
        _fonts[size, weight] = f
    return _fonts[size, weight]


def fit(d, text, f, width):
    text = " ".join(str(text).split())
    if d.textlength(text, font=f) <= width:
        return text
    while text and d.textlength(text + "…", font=f) > width:
        text = text[:-1]
    return text.rstrip() + "…"


def wrap(d, text, f, width):
    out = []
    for para in str(text).splitlines():
        line = ""
        for word in para.split():
            while d.textlength(word, font=f) > width:
                cut = len(word)
                while cut > 1 and d.textlength(word[:cut], font=f) > width:
                    cut -= 1
                if line:
                    out.append(line); line = ""
                out.append(word[:cut]); word = word[cut:]
            trial = (line + " " + word).strip()
            if d.textlength(trial, font=f) <= width:
                line = trial
            else:
                out.append(line); line = word
        if line:
            out.append(line)
    return out


def span(seconds):
    m = int(max(0, seconds) // 60)
    return "just now" if m < 1 else f"{m} min" if m < 60 else f"{m // 60} h {m % 60} min" if m < 1440 else f"{m // 1440} days"


def plural(n, one, many=None):
    return f"{n} {one if n == 1 else many or one}"


class Data:
    """Read-only view of status.json: Claude sessions and jobs."""
    def __init__(self):
        self.sessions, self.jobs, self.counts = [], [], {}
        self.err_claude = self.err_jobs = ""
        self.changed = threading.Event()

    def refresh(self):
        before = json.dumps([self.sessions, self.jobs, self.counts, self.err_claude, self.err_jobs], default=str)
        try:
            raw = json.loads(STATUS.read_text()) if STATUS.exists() else {}
            sessions = [{"id": s["title"], **s, "state": s.get("state") if s.get("state") in ("waiting", "working") else "idle"} for s in raw.get("sessions", [])]
            jobs = [{"id": i + 1, "prio": 2, "started": None, "finished": None, "error": "", "cur_rss_gb": 0, "wait_reason": "", **j}
                    for i, j in enumerate(raw.get("jobs", []))]
            show = WORK / "alert.txt"   # one line of text here calls up the yellow "Claude needs you" screen
            if show.exists() and show.read_text().strip():
                sessions.insert(0, {"id": "alert", "title": show.read_text().strip()[:60], "state": "waiting",
                                    "updated": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:00+00:00")})
            self.counts = {s: sum(j["status"] == s for j in jobs) for s in {j["status"] for j in jobs}}
            self.sessions, self.jobs, self.err_claude, self.err_jobs = sessions, jobs, "", ""
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as e:
            self.err_claude = self.err_jobs = f"status.json: {type(e).__name__}: {e}"[:120]
        if json.dumps([self.sessions, self.jobs, self.counts, self.err_claude, self.err_jobs], default=str) != before:
            self.changed.set()

    def waiting(self):
        return [s for s in self.sessions if s["state"] == "waiting"]

    def alerts(self):
        """Sessions that started waiting in the last hour, so an old one can't hold the outside screen."""
        out = []
        for s in self.waiting():
            try: t = datetime.fromisoformat(str(s.get("updated")).replace("Z", "+00:00"))
            except ValueError: continue
            if t.tzinfo is None: t = t.replace(tzinfo=timezone.utc)
            if time.time() - t.timestamp() < 3600: out.append(s)
        return out

    def working(self):
        return [s for s in self.sessions if s["state"] == "working"]


class UI:
    def __init__(self, data):
        self.data = data
        self.stack = [["home", 0]]
        self.torch = 0
        self.vib = (0, 0)          # sequence, length in 10 ms
        self.last_key = "Press any key"
        self.pins = []             # recent pin changes, newest first
        self.item = None
        self.talk = self.phone = None

    # ---- content -------------------------------------------------------
    def rows(self, page):
        D = self.data
        if page == "home":
            w, k = len(D.waiting()), len(D.working())
            claude = "Can't read sessions" if D.err_claude else ", ".join(
                x for x in (plural(w, "needs you", "need you") if w else "", f"{k} working" if k else "") if x) or "Nothing running"
            c = D.counts
            jobs = "Can't read jobs" if D.err_jobs else ", ".join(
                f"{c[s]} {t}" for s, t in (("running", "running"), ("failed", "failed today")) if c.get(s)) or "Nothing running"
            return [("Claude", claude, AMBER if w else GREY, "claude"), ("Jobs", jobs, RED if c.get("failed") else GREY, "jobs"),
                    ("Tools", "Torch, vibrate, tests", GREY, "tools")]
        if page == "claude":
            out = []
            for s in D.sessions:
                state = {"waiting": "Needs you", "working": "Working", "idle": "Idle"}[s["state"]]
                ago = f", {s['ago']}" if s.get("ago") else ""
                out.append((s["title"], state + ago, AMBER if s["state"] == "waiting" else GREY, ("session", s)))
            return out
        if page == "jobs":
            out = []
            for j in D.jobs:
                st = j["status"]
                t = time.time()
                sub = {"running": f"Running {span(t - (j['started'] or t))}", "failed": f"Failed {span(t - (j['finished'] or t))} ago",
                       "done": f"Done {span(t - (j['finished'] or t))} ago"}.get(st, st.capitalize())
                out.append((j["name"], sub.replace("just now ago", "just now"), RED if st == "failed" else GREY, ("job", j)))
            return out
        if page == "tools":
            return [("Torch", "On" if self.torch else "Off", AMBER if self.torch else GREY, "torch"),
                    ("Vibrate", "Buzz once", GREY, "buzz"),
                    ("Speaker test", "Plays on the Nokia" if self.phone and self.phone.v2 else "Reconnect the phone first", GREY, "speaker"), ("Key test", "Shows each key", GREY, "keytest"),
                    ("Sensor test", "Open and close the flip", GREY, "pins")]
        return []

    def body(self):
        kind, x = self.item
        if kind == "session":
            parts = [x["title"], "", {"waiting": "Needs you", "working": "Working", "idle": "Idle"}[x["state"]]]
            if x.get("detail"): parts.append(x["detail"])
            if x.get("project"): parts.append(f"Folder: {x['project']}")
            if x.get("last"): parts += ["", x["last"]]
        else:
            parts = [x["name"], "", x["status"].capitalize(), f"Job {x['id']}"]
            if x["status"] == "running" and x.get("cur_rss_gb"): parts.append(f"Using {x['cur_rss_gb']:.1f} GB")
            if x.get("wait_reason"): parts.append(x["wait_reason"])
            if x.get("error"): parts += ["", x["error"]]
        return parts

    # ---- keys ----------------------------------------------------------
    def key(self, name):
        page, sel = self.stack[-1]
        self.last_key = name
        if self.talk and name == "green" and page != "keytest":
            self.talk.mode = "note" if page == "note" else "ask"
            if page != "talk": self.stack.append(["talk", 0])
            self.stack[-1][1] = 0
            self.talk.press(); return
        if self.talk and page == "talk" and name in ("red", "rsoft", "left"): self.talk.cancel()
        if name == "red":
            if page == "keytest":
                return
            self.stack = [["home", 0]]; return
        if page == "keytest":
            if name == "rsoft": self.stack.pop()
            return
        if name in ("rsoft", "left") and len(self.stack) > 1:
            self.stack.pop(); return
        if page in ("detail", "pins", "talk"):
            if name in ("up", "down"):
                self.stack[-1][1] = max(0, sel + (1 if name == "down" else -1))
            return
        if page == "home" and name in CONSOLE:
            self.console(name); return
        rows = self.rows(page)
        if not rows: return
        sel = min(sel, len(rows) - 1)
        if name == "down": self.stack[-1][1] = (sel + 1) % len(rows)
        elif name == "up": self.stack[-1][1] = (sel - 1) % len(rows)
        elif name in ("ok", "lsoft", "right"): self.open(rows[sel][3])
        elif page in ("home", "tools") and name.isdigit() and 1 <= int(name) <= len(rows):
            self.stack[-1][1] = int(name) - 1
            self.open(rows[int(name) - 1][3])

    def console(self, digit):
        t = CONSOLE.get(digit)
        if t == "home": self.stack = [["home", 0]]
        elif t == "note": self.stack = [["home", 0], ["note", 0]]
        elif t in ("jobs", "claude"): self.stack = [["home", 0], [t, 0]]

    def open(self, target):
        if isinstance(target, tuple): self.item = target; self.stack.append(["detail", 0])
        elif target == "torch": self.torch = 0 if self.torch else 8
        elif target == "buzz": self.buzz(20)
        elif target == "speaker":
            if self.phone and self.phone.v2 and self.talk: self.talk.speaker_test()
        else:
            if target == "keytest": self.last_key = "Press any key"
            self.stack.append([target, 0])

    def buzz(self, ticks):
        self.vib = ((self.vib[0] + 1) % 256, ticks)

    # ---- drawing -------------------------------------------------------
    def inside(self):
        im = Image.new("RGB", (240, 320), BLACK); d = ImageDraw.Draw(im)
        page, sel = self.stack[-1]
        rows = self.rows(page)
        right = ""
        if page == "home":
            title, right = time.strftime("%-I:%M %p"), time.strftime("%a %-d %b")
        else:
            title = {"claude": "Claude", "jobs": "Jobs", "tools": "Tools", "keytest": "Key test", "pins": "Sensor test", "talk": "Talk to Claude", "note": "Record"}.get(page, "")
            if page == "detail": title = "Claude" if self.item[0] == "session" else "Job"
            if len(rows) > 5: right = f"{min(sel, len(rows) - 1) + 1} of {len(rows)}"
        d.text((12, 21), title, font=font(20, "Bold"), fill=WHITE, anchor="lm")
        d.text((228, 21), right, font=font(15), fill=GREY, anchor="rm")
        d.line((0, 41, 240, 41), fill=DIM)
        left_label, right_label = "", "" if page == "home" else "Back"
        if page == "home" and self.talk: right_label = "Hold green to talk"
        if page in ("home", "claude", "jobs", "tools"):
            left_label = "Open" if rows else ""
            if page == "tools": left_label = "Select"
            if not rows:
                err = self.data.err_claude if page == "claude" else self.data.err_jobs
                for i, line in enumerate(wrap(d, err or ("No sessions" if page == "claude" else "No jobs today"), font(17), 216)[:8]):
                    d.text((12, 58 + i * 23), line, font=font(17), fill=GREY)
            sel = min(sel, max(0, len(rows) - 1))
            big = page == "home"
            rh = 81 if big else 60 if page == "tools" else 48
            fit_n = 3 if big else 4 if page == "tools" else 5
            top = max(0, min(sel - fit_n // 2, len(rows) - fit_n))
            for i, (a, b, col, _) in enumerate(rows[top:top + fit_n]):
                y = 42 + i * rh
                on = top + i == sel
                if on: d.rectangle((0, y, 239, y + rh - 1), fill=WHITE)
                f1, f2 = (font(27, "Bold"), font(17)) if big else (font(18, "Semibold"), font(15))
                gap = 17 if big else 11
                d.text((12, y + rh / 2 - gap + 2), fit(d, a, f1, 216), font=f1, fill=BLACK if on else WHITE, anchor="lm")
                sub = (70, 70, 70) if col == GREY else (150, 85, 0) if col == AMBER else (180, 30, 20)
                d.text((12, y + rh / 2 + gap + 1), fit(d, b, f2, 216), font=f2, fill=sub if on else col, anchor="lm")
        elif page == "detail":
            f, lines = font(17), []
            for i, p in enumerate(self.body()):
                ff = font(20, "Bold") if i == 0 else f
                lines += [(l, ff) for l in wrap(d, p, ff, 216)] or [("", f)]
            top = min(sel, max(0, len(lines) - 10)); self.stack[-1][1] = top
            for i, (l, ff) in enumerate(lines[top:top + 10]):
                d.text((12, 52 + i * 23), l, font=ff, fill=WHITE)
        elif page == "talk":
            T = self.talk
            if T.state in ("starting", "listening", "writing"):
                big, small = {"starting": ("Wait", "Keep holding green"), "listening": ("Listening", "Let go when you finish"),
                              "writing": ("One moment", "Writing down what you said")}[T.state]
                if T.state == "listening": d.rectangle((0, 42, 239, 285), fill=WHITE)
                on = T.state == "listening"
                d.text((120, 148), big, font=font(36, "Bold"), fill=BLACK if on else WHITE, anchor="mm")
                d.text((120, 186), small, font=font(17), fill=(70, 70, 70) if on else GREY, anchor="mm")
            else:
                lines = [(l, font(16), GREY) for l in wrap(d, T.question, font(16), 216)]
                if lines: lines.append(("", font(16), GREY))
                body = "Thinking" if T.state == "thinking" else T.answer
                lines += [(l, font(19, "Semibold"), WHITE) for l in wrap(d, body, font(19, "Semibold"), 216)]
                top = min(sel, max(0, len(lines) - 9)); self.stack[-1][1] = top
                for i, (l, ff, c) in enumerate(lines[top:top + 9]):
                    d.text((12, 52 + i * 25), l, font=ff, fill=c)
        elif page == "keytest":
            size = 64 if len(self.last_key) < 8 else 26
            d.text((120, 160), self.last_key, font=font(size, "Bold"), fill=WHITE, anchor="mm")
        elif page == "pins":
            hint = self.pins[:9] or ["Close the flip, wait a", "second, then open it."]
            for i, l in enumerate(hint):
                d.text((12, 54 + i * 24), l, font=font(17), fill=WHITE)
        elif page == "note":
            d.rectangle((0, 42, 239, 285), fill=(45, 0, 0))
            d.ellipse((106, 118, 134, 146), fill=RED)
            d.text((120, 176), "Hold green to", font=font(18, "Semibold"), fill=WHITE, anchor="mm")
            d.text((120, 200), "record a note", font=font(18, "Semibold"), fill=WHITE, anchor="mm")
            d.text((120, 240), "Press 2 for normal", font=font(15), fill=GREY, anchor="mm")
        d.rectangle((0, 286, 239, 319), fill=BLACK)
        d.line((0, 286, 240, 286), fill=DIM)
        d.text((12, 303), left_label, font=font(17, "Semibold"), fill=WHITE, anchor="lm")
        d.text((228, 303), right_label, font=font(17, "Semibold"), fill=WHITE, anchor="rm")
        return im

    def outside(self):
        im = Image.new("RGB", (128, 160), BLACK); d = ImageDraw.Draw(im)
        wait = self.data.alerts()
        clock = time.strftime("%-I:%M")
        if wait:
            d.rectangle((0, 0, 127, 159), fill=AMBER)
            d.text((8, 17), clock, font=font(20, "Bold"), fill=BLACK, anchor="lm")
            y = 34
            for l in ("Claude", "needs you"):
                f = font(22, "Bold"); d.text((8, y), l, font=f, fill=BLACK); y += 28
            for l in wrap(d, wait[0]["title"], font(16), 112)[:3]:
                d.text((8, y + 5), l, font=font(16), fill=BLACK); y += 20
            return im
        d.text((64, 42), clock, font=font(48, "Bold"), fill=WHITE, anchor="mm")
        d.text((64, 78), time.strftime("%a %-d %b"), font=font(18), fill=GREY, anchor="mm")
        d.line((8, 98, 120, 98), fill=DIM)
        c = self.data.counts
        for i, (name, n) in enumerate((("Waiting", len(self.data.waiting())), ("Jobs", c.get("running", 0)))):
            d.text((8, 116 + i * 25), name, font=font(17), fill=GREY, anchor="lm")
            d.text((120, 116 + i * 25), str(n), font=font(19, "Bold"), fill=WHITE, anchor="rm")
        return im


def rgb565(im):
    raw, out = im.tobytes(), bytearray(im.width * im.height * 2)
    r, g, b = raw[0::3], raw[1::3], raw[2::3]
    out[0::2] = bytes(((y & 0x1c) << 3) | (z >> 3) for y, z in zip(g, b))
    out[1::2] = bytes((x & 0xf8) | (y >> 5) for x, y in zip(r, g))
    return bytes(out)


def put(name, data):
    tmp = WORK / (name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, WORK / name)


class Phone:
    def __init__(self, ui, reinit):
        self.ui, self.reinit = ui, reinit
        self.seq, self.frames, self.dirty = [1, 1], [None, None], threading.Event()
        self.used = time.time()
        self.closed = None
        self.conf = json.loads(CONF.read_text()) if CONF.exists() else {}
        self.state = b""
        self.app_seq = self.snd_seq = 0
        try: ready = [l for l in EVENTS.read_text(errors="replace").splitlines() if l.startswith("READY")][-1]
        except (OSError, IndexError): ready = ""
        self.v2, self.v3 = bool(re.match(r"READY v[23]", ready)), "READY v3" in ready
        try:                        # carry on from the last run so the phone sees every change as new
            old = struct.unpack("<4sHHBBBBBBBB", (WORK / "flip.state").read_bytes())
            self.seq = [old[1], old[2]]; self.ui.vib = (old[6], 0); self.app_seq, self.snd_seq = old[9], old[10]
        except (OSError, struct.error): pass

    def publish(self):
        for i, (name, im) in enumerate((("inside.565", self.ui.inside()), ("outside.565", self.ui.outside()))):
            raw = rgb565(im)
            if raw != self.frames[i]:
                put(name, raw); self.frames[i] = raw
                self.seq[i] = self.seq[i] % 65535 + 1
        idle = time.time() - self.used
        light = 0 if self.closed else 70 if idle < 120 else 15
        st = struct.pack("<4sHHBBBBBBBB", b"FLP1", *self.seq, light, 60, self.ui.torch, *self.ui.vib, (1 if self.reinit else 0) | (4 | self.conf.get("mic_gain", 7) << 4 if self.phone_mic() else 0),
                         self.app_seq, self.snd_seq)
        if st != self.state:
            put("flip.state", st); self.state = st

    def phone_mic(self):
        return self.v3 and self.conf.get("mic") == "nokia"

    def push(self):
        """Hand the newest app to the phone; it checks the sum before it starts it."""
        raw = APP.read_bytes(); raw += bytes(-len(raw) % 4)
        total = sum(struct.unpack(f"<{len(raw) // 4}I", raw)) & 0xffffffff
        put("app.bin", struct.pack("<4sIII", b"APP1", len(raw), total, 0) + raw)
        self.app_seq = (self.app_seq + 1) % 256
        print("pushing a new version,", len(raw), "bytes", flush=True)

    def sound(self, pcm=b"", rate=16000, gain=0x136):
        """Play mono 16-bit sound on the phone. No data stops it. 0x136: headphone output feeds the GPIO 114 amplifier, one pulse, level 6."""
        pcm = pcm[:4 << 20]; pcm += bytes(-len(pcm) % 320)
        put("sound.pcm", struct.pack("<4sIII", b"PCM1", rate, len(pcm), gain) + pcm)
        self.snd_seq = (self.snd_seq + 1) % 256
        self.dirty.set()

    def line(self, s):
        print(time.strftime("%T"), s, flush=True)
        m = re.match(r"KEY (down|up) ([0-9a-f]+)", s)
        if m:
            self.used = time.time()
            code = int(m[2], 16)
            if m[1] == "down": self.ui.key(KEYS.get(code, f"key {code:02x}"))
            elif code == 0x01 and self.ui.talk: self.ui.talk.release()
            self.dirty.set(); return
        if s.startswith("MIC on") and self.ui.talk: self.ui.talk.mic_on = True
        m = re.match(r"MIC done (\d+)", s)
        if m and self.ui.talk: self.ui.talk.mic_bytes = int(m[1])
        if s.startswith(("GPIO ", "EIC ")):
            self.ui.pins.insert(0, s); del self.ui.pins[20:]
            m = re.match(r"GPIO ([0-9a-f]+) (\d)", s)
            if m and self.conf.get("flip_pin") == int(m[1], 16):
                self.closed = int(m[2]) == self.conf["closed"]; self.used = time.time()
            self.dirty.set()

    def run(self):
        """Follow the phone's messages and redraw when something changes."""
        def follow():
            EVENTS.touch()
            with open(EVENTS, "rb") as f:
                f.seek(0, 2); buf = b""
                while True:
                    chunk = f.read()
                    if not chunk: time.sleep(0.01); continue
                    buf += chunk
                    *lines, buf = buf.split(b"\n")
                    for l in lines:
                        l = l.decode(errors="replace").strip()
                        if l.startswith("READY"):
                            self.closed, self.used = None, time.time()
                            self.v2, self.v3 = bool(re.match(r"READY v[23]", l)), "READY v3" in l
                            self.dirty.set()
                        if l.startswith("LINK DOWN") and self.ui.talk: self.ui.talk.cancel()
                        if l and not l.startswith("SHOWN"): self.line(l)
        threading.Thread(target=follow, daemon=True).start()
        known = {s["id"] for s in self.ui.data.alerts()}
        while True:
            self.dirty.wait(1.0); self.dirty.clear()
            now = {s["id"] for s in self.ui.data.alerts()}
            if now - known: self.ui.buzz(30)
            known = now
            if (WORK / "push.req").exists():
                (WORK / "push.req").unlink()
                if self.v2: self.push()
                else: print("the phone runs a version that can't update itself", flush=True)
            self.publish()


def serve():
    """Serve files to the phone app until the cable comes out. Its messages go to events.log."""
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(WORK)
        srv = str(N / "tools/fpdoom/libc_server/libc_server")
        os.execv(srv, [srv, "--wait", "5", "--", "--bright", "50", "--gpio_data", "-0x28,0x5f", "--bl_extra", "rgb=0x19,w=0x2d", "flip"])
    with open(EVENTS, "ab", buffering=0) as log:
        while True:
            try: chunk = os.read(fd, 4096)
            except OSError: break
            if not chunk: break
            log.write(chunk)
        log.write(b"\nLINK DOWN\n")
    os.waitpid(pid, 0)


def in_download_mode():
    return b'"idProduct" = 19712' in subprocess.run(["ioreg", "-p", "IOUSB", "-l", "-w", "0"], capture_output=True).stdout


def load_app(end):
    """True once the app is in the phone's memory. Nothing is saved on the phone."""
    log = WORK / "load.log"
    while time.time() < end:
        r = subprocess.run([str(N / "tools/spreadtrum_flash/spd_dump"), "--wait", "2", "t117_exec_dist", "0x314d", "fdl", str(N / "tools/t117_fdl1.bin"),
                            "0x6200", "fdl", str(APP), "0x801M"], cwd=WORK, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log.write_bytes(r.stdout)
        if r.returncode == 0:
            return True
        if b"open_device failed" not in r.stdout:
            print(time.strftime("%T"), "load failed:", r.stdout.decode(errors="replace")[-300:], flush=True)
            time.sleep(1)
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview"); ap.add_argument("--link", type=int); ap.add_argument("--ui", action="store_true"); ap.add_argument("--push", action="store_true"); ap.add_argument("--reinit", action="store_true")
    a = ap.parse_args()
    if a.push:
        (WORK / "push.req").touch(); return
    if a.link:
        end = time.time() + a.link
        while in_download_mode() and time.time() < end: time.sleep(0.5)
        while time.time() < end:
            print(time.strftime("%T"), "listening for the phone", flush=True)
            if not load_app(end): break
            print(time.strftime("%T"), "app loaded", flush=True)
            serve()
            print(time.strftime("%T"), "phone disconnected", flush=True)
        print("TIME UP", flush=True); return
    data = Data(); data.refresh(); ui = UI(data)
    print("claude:", data.err_claude or f"{len(data.sessions)} sessions", "| jobs:", data.err_jobs or data.counts, flush=True)
    if a.preview:
        out = Path(a.preview); shots = [("home", ui.inside())]
        for keys, name in ((["ok"], "claude"), (["ok"], "session"), (["red", "2"], "jobs"), (["down", "ok"], "job"), (["red", "3"], "tools")):
            for k in keys: ui.key(k)
            shots.append((name, ui.inside()))
        shots.append(("outside", ui.outside()))
        keep = data.sessions
        data.sessions = [{**(keep[0] if keep else {"id": "x"}), "title": "Fix the login page", "state": "waiting", "updated": datetime.now(timezone.utc).isoformat()}]
        shots.append(("outside-alert", ui.outside())); data.sessions = keep
        sheet = Image.new("RGB", (4 * 260, 2 * 340), (90, 90, 90))
        for i, (name, im) in enumerate(shots):
            im.save(out / f"{name}.png"); sheet.paste(im, (10 + i % 4 * 260, 10 + i // 4 * 340))
        sheet.save(out / "sheet.png"); return
    if not a.ui: ap.error("choose --preview, --link or --ui")
    from talk import Talk
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    phone = Phone(ui, a.reinit)
    ui.talk = Talk(data, phone.dirty, ui.buzz, phone); ui.phone = phone

    def poll():
        while True:
            time.sleep(4); data.refresh()
            if data.changed.is_set(): data.changed.clear(); phone.dirty.set()
    threading.Thread(target=poll, daemon=True).start()
    phone.publish(); print("ui ready", flush=True)
    phone.run()


if __name__ == "__main__":
    main()
