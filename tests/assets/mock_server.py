#!/usr/bin/env python3
"""A stand-in for RPMod's updater service, for trying the client's asset updater.

    python3 tests/assets/mock_server.py [port]

Answers POST /<case>/GetGameUpdates. A client built with -DAssetUpdaterTestServer=http://127.0.0.1:8123/ok
gets the case "ok"; the others are how it can go wrong. GET /last gives the last request back.

The case "get" lists files to download, good and bad, signed with a key of this server's own. It's made
the first time, in the file named by ASSETS_TEST_KEYFILE (mock_key.json here); "mock_server.py key" prints
the modulus the client is built with (-DAssetUpdaterTestKey=...).
"""
import base64
import hashlib
import io
import json
import os
import random
import sys
import time
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

LAST = {"body": b"", "headers": {}}


def update(name, folder="rpmod", have="", **more):
    asset = {"displayName": name, "platform": "All", "fileName": name, "fileDir": folder,
             "filePath": f"{folder}/{name}" if folder else name, "fileSize": "12345", "fileHash": "ab" * 20,
             "fileSignature": "", "downloadDirectUrl": f"https://example.invalid/{name}"}
    asset.update(more.pop("asset", {}))
    item = {"id": None, "asset_id": "1", "priority": "Optional", "description": name, "extract": False,
            "exclusive": False, "Asset": asset}
    item.update(more)
    return item


PORT = 8123
GOOD = [
    update("zz_old.pk3", priority="Required", description="One you have, older"),
    update("zz_new.pk3", "JEDI", description="Na\u00efve \"quotes\" \U0001f600"),
    update("zz_code.pk3", extract=True, asset={"fileSize": 5000000000}),
    update("^1zz_%s%n.pk3", description="^3colours\n%s%n%x"),
    {"id": "9", "priority": "Optional"},                       # no Asset: left out
    update("zz_what.pk3", unknown={"a": [1, 2.5e3, None, True]}, asset={"fileSize": "lots"}),
]


KEYFILE = os.environ.get("ASSETS_TEST_KEYFILE", os.path.join(os.path.dirname(os.path.abspath(__file__)), "mock_key.json"))


def prime(bits):
    """for a test key only"""
    while True:
        n = random.SystemRandom().getrandbits(bits) | 3 << bits - 2 | 1
        if all(n % p for p in (3, 5, 7, 11, 13, 17, 19, 23)) and n % 65537 != 1 and all(pow(b, n - 1, n) == 1 for b in (2, 3, 5, 7, 11)):
            return n


def key():
    if not os.path.exists(KEYFILE):
        p, q = prime(1024), prime(1024)
        with open(KEYFILE, "w") as f:
            json.dump({"n": p * q, "d": pow(65537, -1, (p - 1) * (q - 1))}, f)
    with open(KEYFILE) as f:
        return json.load(f)


def sign(digest, wrapped=False):
    k = key()
    info = bytes.fromhex("3021300906052b0e03021a05000414") if wrapped else b""
    block = b"\0\1" + b"\xff" * (253 - len(info) - 20) + b"\0" + info + digest
    return base64.b64encode(pow(int.from_bytes(block, "big"), k["d"], k["n"]).to_bytes(256, "big")).decode()


FILES = {}


def pk3(name, content):
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as z:
        z.writestr(zipfile.ZipInfo("zzmock/%s.txt" % "".join(c for c in name if c.isalnum())), content)
    return out.getvalue()


def signed(name, how="ok", folder="JEDI", path=None, big=False, data=None, more=None, **asset):
    """an asset served the given way, its hash and signature right unless asset says otherwise"""
    data = data or pk3(name, hashlib.sha512(name.encode()).digest() * (400000 if big else 3000))
    digest = hashlib.sha1(data).digest()
    ident = str(len(FILES))
    FILES[ident] = (how, data)
    a = {"fileSize": str(len(data)), "fileHash": digest.hex(), "fileSignature": sign(digest),
         "downloadDirectUrl": f"http://127.0.0.1:{PORT}/file/{ident}/{name}", "filePath": path or f"{folder}/{name}"}
    a.update(asset)
    return update(name, folder, asset=a, **(more or {}))


def package(files):
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name, content in files.items():
            z.writestr(zipfile.ZipInfo(name), content, zipfile.ZIP_DEFLATED)
    return out.getvalue()


CLIENT = {"cgamex86.dll": b"new cgame " * 5000, "uix86.dll": b"new ui " * 5000, "description.txt": b"RPMod new"}


def replacements(client=None):
    """what takes the place of files there already, RPMod's client among it"""
    FILES.clear()
    unpack = {"extract": True}
    return [
        signed("old.pk3"), signed("old base.pk3", folder="base"),
        signed("RPMod-Client-Windows.pk3", folder="rpmod", data=package(client or CLIENT), more=unpack),
        signed("RPMod-Strings.pk3", folder="rpmod"), signed("RPMod-Extra.pk3", folder="rpmod"),
        signed("RPMod-Launcher.pk3", folder="rpmod", data=package({"RPMod-Launcher.exe": b"x"}), more=unpack),
        signed("program.zip", folder="", data=package({"x.exe": b"x"}), more=unpack),
    ]


def downloads():
    FILES.clear()
    other = sign(hashlib.sha1(b"something else").digest())
    right = hashlib.sha1(pk3("wrapped.pk3", hashlib.sha512(b"wrapped.pk3").digest() * 3000)).digest()
    return [
        signed("good one.pk3"), signed("good base.pk3", folder="base"), signed("good_rpmod.pk3", folder="RPMOD"),
        signed("nolength.pk3", "nolength"), signed("redirect.pk3", "redirect"),
        signed("bad_hash.pk3", fileHash="ab" * 20), signed("bad_sig.pk3", fileSignature=other),
        signed("bad_nosig.pk3", fileSignature=""), signed("bad_sigtext.pk3", fileSignature="@@@@"),
        signed("wrapped.pk3", fileSignature=sign(right, True)),
        signed("bad_truncated.pk3", "truncated"), signed("bad_short.pk3", "short"), signed("bad_over.pk3", "over"),
        signed("bad_overnolength.pk3", "overnolength"), signed("bad_404.pk3", "404"), signed("bad_500.pk3", "500"),
        signed("bad_file.pk3", "redirectfile"), signed("bad_nosize.pk3", fileSize="lots"), signed("bad_huge.pk3", fileSize=1 << 60), signed("bad_noroom.pk3", fileSize="1000000000000"),
        signed("../bad.pk3"), signed("..\\bad.pk3"), signed("C:\\bad.pk3"), signed("C:bad.pk3"), signed("/bad.pk3"),
        signed("CON.pk3"), signed("com1.x.pk3"), signed("bad.pk3:stream"), signed("bad.dll"), signed("bad.pk3."), signed("bad.pk3 "),
        signed("bad .pk3"), signed("bad\n.pk3"), signed("bad\";quit;\".pk3"), signed("^1bad.pk3"), signed(".pk3"),
        signed("assets0.pk3", folder="base"), signed("Assets3.PK3", folder="base"), signed("bad_dir.pk3", folder="../base"),
        signed("bad_dir2.pk3", folder="base/x"), signed("bad_dir3.pk3", folder=""), signed("bad_dir4.pk3", folder="ojpenhanced"),
        signed("bad_path.pk3", path="base/other.pk3"), signed("bad_ftp.pk3", downloadDirectUrl="ftp://127.0.0.1/x"),
        signed("bad_filehere.pk3", downloadDirectUrl="file:///etc/passwd"),
    ]


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def answer(self, status, body, length=True, headers=()):
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        for name, value in headers:
            self.send_header(name, value)
        if length is True:
            self.send_header("Content-Length", str(len(body)))
        elif length:
            self.send_header("Content-Length", str(length))
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        try:
            self.wfile.write(body)
        except OSError:
            pass            # stopped listening, as it should with some of these

    def serve(self, ident):
        how, data = FILES[ident]
        if how == "ok":
            self.answer(200, data)
        elif how == "nolength":
            self.answer(200, data, length=False)
        elif how == "redirect":
            FILES["to" + ident] = ("ok", data)
            self.answer(302, b"", headers=[("Location", f"/file/to{ident}/x")])
        elif how == "redirectfile":
            self.answer(302, b"", headers=[("Location", "file:///etc/passwd")])
        elif how == "truncated":
            self.answer(200, data[:1000], length=len(data))
        elif how == "short":
            self.answer(200, data[:1000])
        elif how == "over":
            self.answer(200, data + b"x")
        elif how == "overnolength":
            self.answer(200, data + b"x" * 100000, length=False)
        elif how == "drip":
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            try:
                for i in range(0, len(data), 1 << 18):
                    self.wfile.write(data[i:i + (1 << 18)])
                    time.sleep(0.1)
            except OSError:
                pass
        else:
            self.answer(int(how), b"no")

    def do_GET(self):
        if self.path.startswith("/file/"):
            self.serve(self.path.split("/")[2])
            return
        self.answer(200, json.dumps({"headers": LAST["headers"], "body": LAST["body"].decode("utf-8", "replace")}).encode())

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        LAST["body"], LAST["headers"] = body, dict(self.headers)
        case = self.path.split("/")[1]
        good = json.dumps(GOOD).encode()
        if case == "ok":
            self.answer(200, good)
        elif case == "get":
            self.answer(200, json.dumps(downloads()).encode())
        elif case == "replace":
            self.answer(200, json.dumps(replacements()).encode())
        elif case == "replaceexe":
            self.answer(200, json.dumps(replacements({**CLIENT, "evil.exe": b"x"})).encode())
        elif case == "replacepath":
            self.answer(200, json.dumps(replacements({"../cgamex86.dll": b"x"})).encode())
        elif case == "drip":
            FILES.clear()
            self.answer(200, json.dumps([signed("first.pk3"), signed("big.pk3", "drip", big=True), signed("last.pk3")]).encode())
        elif case == "nolength":
            self.answer(200, good, length=False)
        elif case == "none":
            self.answer(200, b"[]")
        elif case in ("400", "404", "500"):
            self.answer(int(case), b'{"code":%s,"message":"^1Bad %%s request","data":null}' % case.encode())
        elif case == "malformed":
            self.answer(200, good[:-30])
        elif case == "object":
            self.answer(200, b'{"message":"hello"}')
        elif case == "truncated":
            self.answer(200, good[:100], length=len(good))
        elif case == "huge":
            self.answer(200, b"[" + b" " * (9 * 1024 * 1024) + b"]")
        elif case == "hugenolength":
            self.answer(200, b"[" + b" " * (9 * 1024 * 1024) + b"]", length=False)
        elif case == "deep":
            self.answer(200, b"[" * 100000)
        elif case == "slow":
            time.sleep(20)
            self.answer(200, good)
        elif case == "redirectfile":
            self.answer(302, b"", headers=[("Location", "file:///etc/passwd")])
        else:
            self.answer(404, b"no such case")


if __name__ == "__main__":
    if sys.argv[1:] == ["key"]:
        print("%0512x" % key()["n"])
        sys.exit()
    PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8123
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
