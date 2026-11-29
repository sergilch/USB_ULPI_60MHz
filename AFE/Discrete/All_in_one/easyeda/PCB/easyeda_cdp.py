#!/usr/bin/env python3
"""easyeda_cdp.py - drive an isolated EasyEDA Std desktop instance (headless).

Starts its own Xvfb display and its own EasyEDA profile, so a user's EasyEDA
session is never touched, and talks to it over the Chrome DevTools protocol
(stdlib websocket client, no extra packages).  Uses the editor's extension API:

  applySource      load a board JSON (as File -> Open Source does)
  exportDSN        Route -> Auto Router -> Export Autorouter File (DSN)
  getSource        read the board back

  python3 easyeda_cdp.py start | stop
  python3 easyeda_cdp.py dsn board.json out.dsn [cfg.json]
"""
import base64
import json
import os
import socket
import struct
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
EASYEDA = os.environ.get("EASYEDA", "/opt/easyeda/easyeda")
DISPLAY = os.environ.get("EDA_DISPLAY", ":87")
PORT = int(os.environ.get("EDA_PORT", "9333"))
WORK = os.path.join(HERE, "build", "easyeda")          # profile, logs, pids (gitignored)


# ----------------------------------------------------------------- websocket
class WS:
    def __init__(self, url):
        host, rest = url[len("ws://"):].split("/", 1)
        h, p = host.split(":")
        self.s = socket.create_connection((h, int(p)), timeout=600)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(("GET /%s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
                        "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n" % (rest, host, key)).encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            buf += self.s.recv(4096)
        self.buf = buf.split(b"\r\n\r\n", 1)[1]
        self.n = 0

    def _recv(self, k):
        while len(self.buf) < k:
            d = self.s.recv(1 << 20)
            if not d:
                raise ConnectionError("websocket closed")
            self.buf += d
        r, self.buf = self.buf[:k], self.buf[k:]
        return r

    def send(self, obj):
        data = json.dumps(obj).encode()
        hdr = bytearray([0x81])
        n = len(data)
        if n < 126:
            hdr.append(0x80 | n)
        elif n < 65536:
            hdr += bytes([0x80 | 126]) + struct.pack(">H", n)
        else:
            hdr += bytes([0x80 | 127]) + struct.pack(">Q", n)
        mask = os.urandom(4)
        self.s.sendall(bytes(hdr) + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def recv(self):
        msg = b""
        while True:
            b0, b1 = self._recv(2)
            n = b1 & 0x7F
            if n == 126:
                n = struct.unpack(">H", self._recv(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", self._recv(8))[0]
            payload = self._recv(n)
            op = b0 & 0x0F
            if op in (1, 2, 0):
                msg += payload
                if b0 & 0x80:
                    return json.loads(msg)
            # ping / pong / close frames: ignore

    def call(self, method, params=None):
        self.n += 1
        self.send({"id": self.n, "method": method, "params": params or {}})
        while True:
            r = self.recv()
            if r.get("id") == self.n:
                return r

    def ev(self, expr):
        r = self.call("Runtime.evaluate", {"expression": expr, "returnByValue": True,
                                           "awaitPromise": True})
        res = r.get("result", {})
        if "exceptionDetails" in res:
            raise RuntimeError(json.dumps(res["exceptionDetails"])[:500])
        return res.get("result", {}).get("value")


def targets():
    with urllib.request.urlopen("http://127.0.0.1:%d/json" % PORT, timeout=5) as f:
        return json.load(f)


# ----------------------------------------------------------------- instance
def running():
    try:
        targets()
        return True
    except Exception:
        return False


def start():
    if running():
        return
    os.makedirs(WORK, exist_ok=True)
    xv = subprocess.Popen(["Xvfb", DISPLAY, "-screen", "0", "1680x1050x24"],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2)
    env = dict(os.environ, DISPLAY=DISPLAY)
    app = subprocess.Popen([EASYEDA, "--no-sandbox", "--user-data-dir=" + os.path.join(WORK, "profile"),
                            "--remote-debugging-port=%d" % PORT],
                           env=env, stdout=open(os.path.join(WORK, "app.log"), "w"),
                           stderr=subprocess.STDOUT)
    open(os.path.join(WORK, "pids"), "w").write("%d %d\n" % (xv.pid, app.pid))
    for _ in range(90):
        if running():
            break
        time.sleep(2)


def stop():
    p = os.path.join(WORK, "pids")
    if os.path.exists(p):
        for pid in open(p).read().split():
            try:
                os.kill(int(pid), 15)
            except OSError:
                pass
        os.remove(p)


def connect():
    """websocket to the editor page, with the extension API in window.__api."""
    start()
    for _ in range(100):
        try:
            t = [t for t in targets() if t["type"] == "page"][0]
            ws = WS(t["webSocketDebuggerUrl"])
            if ws.ev("typeof easyeda!=='undefined' && !!easyeda.extension") is True:
                ws.ev("new Promise(r=>easyeda.extension.exec(function(api){window.__api=api;r(1)}))")
                return ws
        except Exception:
            pass
        time.sleep(3)
    raise RuntimeError("EasyEDA editor not ready")


def load(ws, path, settle=20):
    """open a board JSON in a new tab (applySource, createNew)."""
    ws.call("Runtime.evaluate", {"expression": "window.__src=" + json.dumps(open(path).read()) + ";1"})
    r = ws.ev("(function(){try{__api('applySource',{source:JSON.parse(window.__src),"
              "createNew:true});return 'ok'}catch(e){return 'E '+e}})()")
    if r != "ok":
        raise RuntimeError("applySource: %s" % r)
    time.sleep(settle)


PCB_FRAME = """(function(){var fs=[].slice.call(document.querySelectorAll('iframe')).filter(function(f){
  try{var c=f.contentWindow.callCommand;return c&&c.hooks&&c.hooks.exportDSN}catch(e){return false}});
  var v=fs.filter(function(f){return f.offsetParent!==null});
  return (v.length?v:fs)[(v.length?v:fs).length-1].contentWindow})()"""


def command(ws, name, args=None):
    """callCommand in the active PCB editor frame (what the menus do)."""
    return ws.ev("(function(){try{var w=%s;var r=w.callCommand(%s,%s);"
                 "return typeof r==='string'?r:JSON.stringify(r)}catch(e){return 'E '+e.stack}})()"
                 % (PCB_FRAME, json.dumps(name), json.dumps(args or [])))


def export_dsn(ws, cfg):
    """Route -> Auto Router -> Export Autorouter File (DSN): the outline check
    the dialog runs first, then the export."""
    command(ws, "isOKPCBForAutorouter")
    r = command(ws, "exportDSN", [cfg])
    if not r or r.startswith("E "):
        raise RuntimeError("exportDSN: %s" % r)
    return r


def drc(ws, timeout_s=900):
    """Design -> Design Rule Check on the active board.  Returns
    {category: count} from the DRC error tree (empty when clean)."""
    js = """new Promise(function(res){var w=%s;var done=false;
      setTimeout(function(){if(!done)res('E timeout')},%d);
      try{w.callCommand('runDRC',[{callback:function(e){done=true;
        try{var out={};(function walk(n,depth){(n||[]).forEach(function(c){
          var m=/^(.*?)\\s*\\((\\d+)\\)\\s*$/.exec(c.text||'');
          if(m&&depth==0)out[m[1]]=+m[2];
          if(depth==0&&c.children)walk(c.children,1)})})(e&&e.treeData||[],0);
        res(JSON.stringify(out))}catch(x){res('E '+x)}}}])}catch(x){res('E '+x.stack)}})""" % (
        PCB_FRAME, timeout_s * 1000)
    r = ws.ev(js)
    if not r or r.startswith("E "):
        raise RuntimeError("runDRC: %s" % r)
    return json.loads(r)


def pour(ws, settle=90):
    """Rebuild All Copper Area (Shift+B): fill every copper area."""
    command(ws, "buildCopper", [None, False])
    time.sleep(settle)


def drc_full(ws, timeout_s=1800):
    """the toolbar DRC (Design Manager -> DRC Errors -> refresh): clearance and
    connection checks.  Returns {category: count} of the DRC tree, with the
    total under "__total"."""
    ws.ev("""(function(){$('#leftNavTabs > *[data-value="Design"]:not([data-active])').trigger('click');
      $('#designManagerTree .drc-counts').text('(?) ');
      $('#designManagerTree *[data-cmd="refreshDRCError"]').trigger('click');return 1})()""")
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        time.sleep(5)
        r = ws.ev("""(function(){var c=$('#designManagerTree .drc-counts').text();
          if(!/\\d/.test(c)||$('.messager-progress:visible').length)return null;
          var o={__total:+(/(\\d+)/.exec(c)[1])},t=$('#designManagerTree'),n=t.tree('find','DRCError');
          (t.tree('getChildren',n.target)||[]).forEach(function(k){if(t.tree('getParent',k.target).id!=='DRCError')return;
            var m=/^(.*?)\\s*\\((\\d+)\\)\\s*$/.exec($('<div>').html(k.text).text().trim());if(m)o[m[1]]=+m[2]});
          return JSON.stringify(o)})()""")
        if r:
            return json.loads(r)
    raise RuntimeError("DRC did not finish")


def main():
    if sys.argv[1] == "start":
        start()
        print("running" if running() else "not running")
    elif sys.argv[1] == "stop":
        stop()
    elif sys.argv[1] == "dsn":
        cfg = json.load(open(sys.argv[4])) if len(sys.argv) > 4 else {}
        ws = connect()
        load(ws, sys.argv[2])
        d = export_dsn(ws, cfg)
        open(sys.argv[3], "w").write(d)
        print("%s: %d bytes" % (sys.argv[3], len(d)))


if __name__ == "__main__":
    main()
