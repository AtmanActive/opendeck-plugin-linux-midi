#!/usr/bin/env python3
"""End-to-end test: plays OpenDeck towards the plugin binary.

Stdlib only. Needs snd_seq_dummy with at least 32 ports plus aseqsend and
aseqdump (alsa-utils). Uses Midi Through Port-30 as the output and Port-31
as the input; pick other ports with ODM_TEST_OUT / ODM_TEST_IN (port numbers)
if those are wired to something on your system.

    python3 tests/fake_opendeck.py build/opendeck-linux-midi
"""
import base64
import hashlib
import json
import os
import re
import socket
import struct
import subprocess
import sys
import time

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
ACTION = "com.atmanactive.linuxmidi.button"
CTX = "sd-1.default.Keypad.0.0"
OUT_N = int(os.environ.get("ODM_TEST_OUT", "30"))
IN_N = int(os.environ.get("ODM_TEST_IN", "31"))


def port(n):
    return {"addr": f"14:{n}", "client": "Midi Through", "name": f"Midi Through Port-{n}"}


class Conn:
    def __init__(self, sock):
        self.s = sock
        self.buf = b""
        req = b""
        while b"\r\n\r\n" not in req:
            req += self.s.recv(4096)
        key = [l.split(b":", 1)[1].strip() for l in req.split(b"\r\n") if l.lower().startswith(b"sec-websocket-key")][0]
        acc = base64.b64encode(hashlib.sha1(key + GUID.encode()).digest()).decode()
        self.s.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        f"Sec-WebSocket-Accept: {acc}\r\n\r\n").encode())

    def send(self, obj, fragment=False):
        data = json.dumps(obj).encode()
        if fragment:  # exercise continuation frames
            a, b = data[: len(data) // 2], data[len(data) // 2:]
            self._frame(0x01, a, fin=False)
            self._frame(0x00, b, fin=True)
        else:
            self._frame(0x01, data)

    def _frame(self, op, data, fin=True):
        n = len(data)
        hdr = bytes([(0x80 if fin else 0) | op])
        if n < 126:
            hdr += bytes([n])
        elif n < 65536:
            hdr += bytes([126]) + struct.pack(">H", n)
        else:
            hdr += bytes([127]) + struct.pack(">Q", n)
        self.s.sendall(hdr + data)

    def _read_frame(self, timeout):
        self.s.settimeout(timeout)
        while True:
            if len(self.buf) >= 2:
                b0, b1 = self.buf[0], self.buf[1]
                n, h = b1 & 0x7F, 2
                if n == 126:
                    n, h = struct.unpack(">H", self.buf[2:4])[0], 4
                elif n == 127:
                    n, h = struct.unpack(">Q", self.buf[2:10])[0], 10
                assert b1 & 0x80, "client frames must be masked"
                if len(self.buf) >= h + 4 + n:
                    mask = self.buf[h:h + 4]
                    payload = bytes(c ^ mask[i % 4] for i, c in enumerate(self.buf[h + 4:h + 4 + n]))
                    self.buf = self.buf[h + 4 + n:]
                    return b0 & 0x0F, payload
            chunk = self.s.recv(65536)
            if not chunk:
                raise EOFError
            self.buf += chunk

    def recv(self, timeout=1.0):
        """Next message, or None on timeout."""
        try:
            while True:
                op, payload = self._read_frame(timeout)
                if op == 0x1:
                    return json.loads(payload)
                if op == 0xA:
                    return {"event": "__pong__", "data": payload.decode()}
        except socket.timeout:
            return None

    def ping(self, data=b"hi"):
        self._frame(0x9, data)


failures = 0


def check(name, cond, detail=""):
    global failures
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -> {detail}"))
    if not cond:
        failures += 1


def expect_state(c, state, name):
    m = c.recv(1.0)
    check(name, m and m.get("event") == "setState" and m["payload"]["state"] == state and m["context"] == CTX, m)


def expect_nothing(c, name, timeout=0.4):
    m = c.recv(timeout)
    check(name, m is None, m)


def aseqsend(n, hexbytes):
    subprocess.run(["aseqsend", "-p", f"14:{n}", hexbytes], check=True)


def settings(**kw):
    s = {"inputPort": port(IN_N), "outputPort": port(OUT_N), "buttonType": "mute", "behaviour": "toggle", "channel": 1,
         "eventType": "cc", "number": 7, "onValue": 127, "offValue": 0, "inverted": False}
    s.update(kw)
    return s


def msg(event, **payload):
    return {"event": event, "action": ACTION, "context": CTX, "device": "sd-1", "payload": payload}


def main(binary):
    srv = socket.socket()
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    ws_port = srv.getsockname()[1]
    env = dict(os.environ, ODM_DEBUG=os.environ.get("ODM_DEBUG", "0"))
    proc = subprocess.Popen([binary, "-port", str(ws_port), "-pluginUUID", "com.atmanactive.linuxmidi.sdPlugin",
                             "-registerEvent", "registerPlugin", "-info", "{}"], env=env)
    dump = subprocess.Popen(["aseqdump", "-p", f"14:{OUT_N}"], stdout=subprocess.PIPE, text=True)
    srv.settimeout(5)
    c = Conn(srv.accept()[0])
    try:
        reg = c.recv(2)
        check("registers", reg == {"event": "registerPlugin", "uuid": "com.atmanactive.linuxmidi.sdPlugin"}, reg)

        c.ping(b"abc")
        m = c.recv(1)
        check("answers ping", m == {"event": "__pong__", "data": "abc"}, m)

        c.send(msg("willAppear", settings=settings(), state=0, coordinates={"row": 0, "column": 0},
                   controller="Keypad", isInMultiAction=False))
        expect_nothing(c, "willAppear with matching saved state sends nothing")

        c.send(msg("keyDown", settings=settings(), state=0))
        expect_state(c, 1, "press 1 -> muted")
        c.send(msg("keyDown", settings=settings(), state=1))
        expect_state(c, 0, "press 2 -> unmuted")

        aseqsend(IN_N, "B0 07 7F")
        expect_state(c, 1, "incoming CC7=127 -> muted")
        aseqsend(IN_N, "B0 07 7F")
        expect_nothing(c, "repeated feedback is not re-sent")
        aseqsend(IN_N, "B1 07 00")
        expect_nothing(c, "other channel ignored")
        aseqsend(IN_N, "B0 08 00")
        expect_nothing(c, "other controller ignored")
        aseqsend(IN_N, "B0 07 10")
        expect_state(c, 0, "CC7=16 nearer off -> unmuted")

        c.send(msg("didReceiveSettings", settings=settings(inverted=True)), fragment=True)
        expect_state(c, 1, "inverted flips display (fragmented frame)")
        aseqsend(IN_N, "B0 07 7F")
        expect_state(c, 0, "inverted: CC on -> unmuted")

        c.send(msg("didReceiveSettings", settings=settings(eventType="note", number=60, channel=2)))
        expect_state(c, 1, "inverted off again flips display back")
        aseqsend(IN_N, "81 3C 40")
        expect_state(c, 0, "note off ch2 #60 -> unmuted")
        aseqsend(IN_N, "91 3C 7F")
        expect_state(c, 1, "note on again -> muted")
        aseqsend(IN_N, "91 3C 00")
        expect_state(c, 0, "note on velocity 0 -> unmuted")

        c.send(msg("didReceiveSettings", settings=settings(eventType="pb", onValue=16383, offValue=0)))
        c.recv(0.3)
        aseqsend(IN_N, "E0 7F 7F")
        expect_state(c, 1, "pitch bend max -> muted")
        aseqsend(IN_N, "E0 00 00")
        expect_state(c, 0, "pitch bend min -> unmuted")

        c.send(msg("didReceiveSettings", settings=settings(eventType="pc", onValue=5, offValue=4)))
        c.recv(0.3)
        aseqsend(IN_N, "C0 05")
        expect_state(c, 1, "program 5 -> muted")
        aseqsend(IN_N, "C0 09")
        expect_nothing(c, "unrelated program ignored")
        aseqsend(IN_N, "C0 04")
        expect_state(c, 0, "program 4 -> unmuted")

        # input port saved with a stale address is found again by name
        stale = dict(port(IN_N), addr="14:250")
        c.send(msg("didReceiveSettings", settings=settings(inputPort=stale)))
        c.recv(0.3)
        aseqsend(IN_N, "B0 07 7F")
        expect_state(c, 1, "stale address re-resolved by port name")

        # hidden instances keep tracking, and catch up on willAppear
        c.send(msg("willDisappear", settings=settings(), state=1))
        aseqsend(IN_N, "B0 07 00")
        expect_nothing(c, "hidden key sends no setState")
        c.send(msg("willAppear", settings=settings(), state=1))
        expect_state(c, 0, "re-appearing key catches up")

        # hot-plug: input saved for a client that does not exist yet; it
        # appears (twice, with a new client number each time) and is found
        if SEQSRC:
            src = {"addr": "250:0", "client": "odm-test-src", "name": "src"}
            c.send(msg("didReceiveSettings", settings=settings(inputPort=src)))
            c.recv(0.3)
            subprocess.run([SEQSRC, "7", "127", "200"], check=True)
            expect_state(c, 1, "hot-plugged input port found and followed")
            time.sleep(0.2)
            subprocess.run([SEQSRC, "7", "0", "200"], check=True)
            expect_state(c, 0, "re-plugged input (new client id) followed again")
        else:
            print("SKIP hot-plug (pass the seqsrc helper as 2nd argument)")

        # single-value toggle: every press sends On, and every incoming On,
        # flips the key; other values are ignored
        single = settings(behaviour="single", number=9, onValue=100)
        c.send(msg("didReceiveSettings", settings=single))
        c.recv(0.3)
        aseqsend(IN_N, "B0 09 64")
        expect_state(c, 1, "single: incoming On flips to muted")
        aseqsend(IN_N, "B0 09 64")
        expect_state(c, 0, "single: incoming On flips back to unmuted")
        aseqsend(IN_N, "B0 09 00")
        expect_nothing(c, "single: incoming other value ignored")
        aseqsend(IN_N, "B0 09 64")
        expect_state(c, 1, "single: incoming On flips to muted again")
        c.send(msg("keyDown", settings=single, state=1))
        expect_state(c, 0, "single: press flips to unmuted")
        c.send(msg("keyDown", settings=single, state=0))
        expect_state(c, 1, "single: press flips back to muted")

        # icon choice: both key states get the built-in image, once
        def expect_images(names, name):
            got = [c.recv(1) for _ in range(2)]
            ok = all(m and m.get("event") == "setImage" for m in got)
            ok = ok and [(m["payload"]["state"], m["payload"]["image"]) for m in got] == list(enumerate(names))
            check(name, ok, got)
        c.send(msg("didReceiveSettings", settings=settings(icon="headphones")))
        expect_images(["icons/headphones-unmuted", "icons/headphones-muted"], "icon change sends setImage for both states")
        c.send(msg("didReceiveSettings", settings=settings(icon="headphones", channel=2)))
        expect_nothing(c, "unchanged icon sends no setImage")
        c.send(msg("didReceiveSettings", settings=settings()))
        expect_images(["icons/unmuted", "icons/muted"], "back to the default speaker icon")

        # Mackie Control Transport: fixed note per button, momentary press,
        # the key follows the host's LED feedback only
        def drain(t=0.4):
            got = []
            while (m := c.recv(t)) is not None:
                got.append(m)
            return got
        mcu = settings(buttonType="mcu", behaviour="default", mcuButton="play", icon="mcu-play")
        c.send(msg("didReceiveSettings", settings=mcu))
        got = drain()
        imgs = [(m["payload"]["state"], m["payload"]["image"]) for m in got if m.get("event") == "setImage"]
        check("mcu: play icon set for both states", imgs == [(0, "icons/mcu-play-off"), (1, "icons/mcu-play-on")], got)
        c.send(msg("keyDown", settings=mcu, state=0))
        c.send(msg("keyUp", settings=mcu, state=0))
        expect_nothing(c, "mcu: press does not change the key by itself")
        aseqsend(IN_N, "90 5E 7F")
        expect_state(c, 1, "mcu: LED on (velocity 127) -> active")
        aseqsend(IN_N, "90 5E 01")
        expect_nothing(c, "mcu: LED blink (velocity 1) stays active")
        aseqsend(IN_N, "90 5D 00 91 5E 00")
        expect_nothing(c, "mcu: other note or channel ignored")
        aseqsend(IN_N, "90 5E 00")
        expect_state(c, 0, "mcu: LED off (velocity 0) -> inactive")
        rec = settings(buttonType="mcu", behaviour="default", mcuButton="record", icon="mcu-record")
        c.send(msg("didReceiveSettings", settings=rec))
        drain()
        aseqsend(IN_N, "90 5F 7F")
        expect_state(c, 1, "mcu: record follows note 95")
        c.send(msg("didReceiveSettings", settings=settings()))
        drain()

        c.send(msg("didReceiveSettings", settings=settings(outputPort=None)))
        c.recv(0.3)
        c.send(msg("keyDown", settings=settings(outputPort=None), state=0))
        m = c.recv(1)
        check("no output -> showAlert", m and m.get("event") == "showAlert", m)

        # property inspector port list
        c.send(msg("propertyInspectorDidAppear"))
        c.send({"event": "sendToPlugin", "action": ACTION, "context": CTX, "payload": {"request": "ports"}})
        m = c.recv(1)
        ok = m and m.get("event") == "sendToPropertyInspector" and m["payload"]["type"] == "ports"
        check("ports list sent to PI", ok, m)
        if ok:
            ins = {p["addr"]: p for p in m["payload"]["inputs"]}
            check("input list has the test port", f"14:{IN_N}" in ins, list(ins)[:8])
            check("own client is hidden", not any(p["client"] == "OpenDeck MIDI" for p in ins.values()))
            check("resolution reported", m["payload"]["inResolved"] == f"14:{IN_N}", m["payload"].get("inResolved"))
            aliased = [p for p in ins.values() if "alias" in p]
            print(f"     {len(ins)} inputs, {len(m['payload']['outputs'])} outputs, {len(aliased)} with lmssdr aliases")

        # unrelated events from OpenDeck are ignored without fuss
        c.send({"event": "deviceDidConnect", "device": "sd-1", "deviceInfo": {}})
        c.send({"event": "keyDown", "action": "some.other.action", "context": "x", "payload": {}})
        expect_nothing(c, "foreign events ignored")

        # idle footprint
        pid = proc.pid
        with open(f"/proc/{pid}/stat") as f:
            t0 = sum(int(x) for x in f.read().split()[13:15])
        time.sleep(2)
        with open(f"/proc/{pid}/stat") as f:
            fields = f.read().split()
        t1 = sum(int(x) for x in fields[13:15])
        with open(f"/proc/{pid}/status") as f:
            rss = [l for l in f if l.startswith("VmRSS")][0].split()[1]
        with open(f"/proc/{pid}/wchan") as f:
            wchan = f.read()
        check("zero CPU ticks while idle for 2 s", t1 == t0, t1 - t0)
        print(f"     idle: state={fields[2]} wchan={wchan} VmRSS={rss} kB")

        # outgoing MIDI really went out
        c.s.close()
        rc = proc.wait(3)
        check("exits cleanly when OpenDeck disconnects", rc == 0, rc)
        dump.terminate()
        out = dump.communicate(timeout=2)[0]
        check("output port saw CC 7 = 127", "Control change          0, controller 7, value 127" in out, out)
        check("output port saw CC 7 = 0", "Control change          0, controller 7, value 0" in out, out)
        check("single: both presses sent On (CC 9 = 100)", out.count("controller 9, value 100") == 2, out)
        check("single: never sent Off", "controller 9, value 0" not in out, out)
        check("mcu: press sent Note On 94 velocity 127", "Note on                 0, note 94, velocity 127" in out, out)
        check("mcu: release sent Note On 94 velocity 0", re.search(r"Note off\s+0, note 94$", out, re.M), out)
    finally:
        if proc.poll() is None:
            proc.kill()
        if dump.poll() is None:
            dump.kill()
    print(f"\n{'ALL PASSED' if not failures else f'{failures} FAILED'}")
    return 1 if failures else 0


SEQSRC = None

if __name__ == "__main__":
    SEQSRC = sys.argv[2] if len(sys.argv) > 2 else None
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "build/opendeck-linux-midi"))
