#!/usr/bin/env python3
"""Black-box tests for the server core. Usage: test_server.py <path-to-FileServerCli>"""
import hashlib, io, json, os, shutil, subprocess, sys, tempfile, time, urllib.parse, urllib.request, zipfile, zlib
import http.client

CLI = sys.argv[1]
PORT = 18765
home = tempfile.mkdtemp(prefix="fshome_")
env = dict(os.environ, HOME=home, USER="tester")
proc = subprocess.Popen([CLI, "--port", str(PORT), "--no-recycle"], env=env, stdout=subprocess.DEVNULL)
time.sleep(0.8)
fails = []

def check(name, cond, extra=""):
    print(("PASS " if cond else "FAIL ") + name + (" " + str(extra) if not cond else ""))
    if not cond: fails.append(name)

def req(method, url, body=None, headers=None, api=True):
    h = {"X-FS": "1"} if api else {}
    h.update(headers or {})
    c = http.client.HTTPConnection("127.0.0.1", PORT, timeout=20)
    c.request(method, url, body=body, headers=h)
    r = c.getresponse()
    data = r.read()
    return r.status, dict((k.lower(), v) for k, v in r.getheaders()), data

def jget(url):
    s, h, d = req("GET", url)
    return s, json.loads(d)

q = urllib.parse.quote
try:
    s, roots = jget("/api/list?path=/")
    check("roots listed", s == 200 and len(roots) >= 2, roots)
    user = [r for r in roots if r.get("kind") == "user"]
    check("user folder entry first & separate", user and roots[0]["kind"] == "user" and user[0]["name"] == "tester", roots[:1])
    check("drive entry present", any(r["kind"] == "fixed" for r in roots))
    upath = user[0]["path"]  # /tester

    s, _, _ = req("GET", "/api/list?path=/", api=False)
    check("CSRF header required", s == 403)

    # mkdir, mkfile, list
    check("mkdir", req("GET", f"/api/mkdir?path={q(upath+'/Docs')}")[0] == 200)
    name = "naïve %&+ বাংলা.txt"
    fpath = upath + "/Docs/" + urllib.parse.quote(name, safe="")
    check("mkfile unicode", req("POST", f"/api/mkfile?path={q(fpath)}", body=b"hello")[0] == 200)
    s, items = jget(f"/api/list?path={q(upath+'/Docs')}")
    check("list shows file", s == 200 and [i["name"] for i in items] == [name], items)
    check("file on disk", os.path.exists(os.path.join(home, "Docs", name)))

    # traversal / bad paths
    for bad in ["/tester/../../etc", "/tester/%2e%2e/x", "/nokey/x"]:
        s, _ = jget(f"/api/list?path={q(bad)}")
        check("reject " + bad, s == 404, s)

    # download + range
    payload = os.urandom(300000)
    open(os.path.join(home, "big.bin"), "wb").write(payload)
    s, h, d = req("GET", f"/download?path={q(upath+'/big.bin')}", api=False)
    check("download full", s == 200 and d == payload and "attachment" in h["content-disposition"])
    s, h, d = req("GET", f"/preview?path={q(upath+'/big.bin')}", headers={"Range": "bytes=100-199"}, api=False)
    check("range 206", s == 206 and d == payload[100:200] and h["content-range"] == "bytes 100-199/300000")
    s, h, d = req("GET", f"/preview?path={q(upath+'/big.bin')}", headers={"Range": "bytes=-50"}, api=False)
    check("suffix range", s == 206 and d == payload[-50:])
    s, h, d = req("GET", f"/preview?path={q(upath+'/big.bin')}", headers={"Range": "bytes=999999-"}, api=False)
    check("range 416", s == 416)

    # upload (multipart, binary containing boundary-like bytes)
    boundary = "----WebKitFormBoundaryABC123"
    blob = os.urandom(700000) + b"\r\n------WebKitFormBoundaryABC12" + os.urandom(1000)
    body = (f"--{boundary}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"up ফাইল.bin\"\r\n"
            f"Content-Type: application/octet-stream\r\n\r\n").encode() + blob + f"\r\n--{boundary}--\r\n".encode()
    s, h, d = req("POST", f"/api/upload?path={q(upath+'/Docs')}", body=body,
                  headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})
    j = json.loads(d)
    check("upload ok", s == 200 and j["uploaded"] == 1, d)
    check("upload bytes identical", open(os.path.join(home, "Docs", "up ফাইল.bin"), "rb").read() == blob)
    s, h, d = req("POST", f"/api/upload?path={q(upath+'/Docs')}", body=body,
                  headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})
    check("upload dup renamed", os.path.exists(os.path.join(home, "Docs", "up ফাইল_(1).bin")))

    # read/save
    s, j = jget(f"/api/read?path={q(fpath)}")
    check("read", j.get("content") == "hello")
    check("save", req("POST", f"/api/save?path={q(fpath)}", body="new ✓".encode())[0] == 200)
    check("saved content", open(os.path.join(home, "Docs", name), encoding="utf8").read() == "new ✓")

    # info md5
    s, j = jget(f"/api/info?path={q(upath+'/big.bin')}")
    check("md5", j.get("md5") == hashlib.md5(payload).hexdigest(), j)

    # rename incl. case only
    check("rename", req("GET", f"/api/rename?path={q(upath+'/big.bin')}&name=big2.bin")[0] == 200 and os.path.exists(home + "/big2.bin"))
    check("rename exists rejected", req("GET", f"/api/rename?path={q(upath+'/big2.bin')}&name=Docs")[0] == 400)
    check("rename bad name", req("GET", f"/api/rename?path={q(upath+'/big2.bin')}&name=a%2Fb")[0] == 400)

    # copy / cut / paste
    check("copy", req("POST", "/api/copy", body=json.dumps([upath + "/Docs"]))[0] == 200)
    s, j = jget("/api/clipboard"); check("clipboard", j.get("hasData") and j["count"] == 1)
    s, h, d = req("GET", f"/api/paste?path={q(upath)}")
    check("paste copy (unique name)", json.loads(d)["pasted"] == 1 and os.path.isdir(home + "/Docs_(1)"))
    check("copy folder into itself skipped",
          (req("POST", "/api/copy", body=json.dumps([upath + "/Docs"])), json.loads(req("GET", f"/api/paste?path={q(upath+'/Docs')}")[2]))[1]["skipped"] == 1)
    check("cut", req("POST", "/api/cut", body=json.dumps([upath + "/big2.bin"]))[0] == 200)
    req("GET", f"/api/paste?path={q(upath+'/Docs_(1)')}")
    check("moved", os.path.exists(home + "/Docs_(1)/big2.bin") and not os.path.exists(home + "/big2.bin"))

    # zip create + unzip + folder download
    s, h, d = req("POST", f"/api/zip?dest={q(upath+'/pack.zip')}", body=json.dumps([upath + "/Docs"]))
    check("zip create", s == 200 and zipfile.is_zipfile(home + "/pack.zip"), d)
    z = zipfile.ZipFile(home + "/pack.zip"); check("zip testzip", z.testzip() is None and "Docs/up ফাইল.bin" in z.namelist(), z.namelist())
    s, h, d = req("GET", f"/download?path={q(upath+'/Docs')}", api=False)
    zz = zipfile.ZipFile(io.BytesIO(d))
    check("folder zip download (chunked)", s == 200 and h.get("transfer-encoding") == "chunked" and zz.testzip() is None and
          zz.read("Docs/up ফাইল.bin") == blob)

    # unzip a DEFLATED archive made by python (tests the inflate implementation)
    src = os.path.join(home, "srcdir"); os.makedirs(src + "/sub")
    text = (b"The quick brown fox jumps over the lazy dog. " * 5000) + os.urandom(5000)
    open(src + "/sub/a.txt", "wb").write(text); open(src + "/b.bin", "wb").write(os.urandom(100000)); open(src + "/empty", "wb").close()
    for level in (1, 6, 9):
        with zipfile.ZipFile(home + f"/def{level}.zip", "w", zipfile.ZIP_DEFLATED, compresslevel=level) as zf:
            zf.write(src + "/sub/a.txt", "sub/a.txt"); zf.write(src + "/b.bin", "b.bin"); zf.write(src + "/empty", "empty")
            zf.writestr("evil/../../../escape.txt", "x"); zf.writestr("dir/", "")
        s, h, d = req("GET", f"/api/unzip?path={q(upath+f'/def{level}.zip')}&dest={q(upath)}")
        j = json.loads(d)
        out = home + "/def%d" % level + ("" if level == 1 else "")
        ok = s == 200 and open(out + "/sub/a.txt", "rb").read() == text and open(out + "/b.bin", "rb").read() == open(src + "/b.bin", "rb").read()
        check(f"unzip deflate level {level}", ok, d)
    check("zip-slip blocked", not os.path.exists(home + "/escape.txt") and not os.path.exists("/tmp/escape.txt"))

    # delete (+ protect root)
    s, h, d = req("POST", "/api/delete", body=json.dumps([upath + "/Docs_(1)"]))
    check("delete folder", s == 200 and not os.path.exists(home + "/Docs_(1)"))
    s, h, d = req("POST", "/api/delete", body=json.dumps([upath]))
    check("cannot delete user root", s == 400 and os.path.isdir(home))

    # search
    s, j = jget(f"/api/search?path={q(upath)}&q=pack")
    check("search", s == 200 and any(i["name"] == "pack.zip" for i in j), j)

    # sort: natural + dirs first
    for n in ("f2.txt", "f10.txt", "f1.txt"): open(os.path.join(home, "sorted_" + n), "w").write("x")
    s, items = jget(f"/api/list?path={q(upath)}&sort=name&order=asc")
    names = [i["name"] for i in items]
    check("dirs first", all(i["isDir"] for i in items[:4]) and not items[-1]["isDir"], names)
    sf = [n for n in names if n.startswith("sorted_")]
    check("natural sort", sf == ["sorted_f1.txt", "sorted_f2.txt", "sorted_f10.txt"], sf)

    # html / auth-less root
    s, h, d = req("GET", "/", api=False); check("index served", s == 200 and b"File Server" in d)
    # HEAD + 404 unknown
    s, h, d = req("HEAD", f"/preview?path={q(upath+'/pack.zip')}", api=False); check("HEAD no body", s == 200 and d == b"" and int(h["content-length"]) > 0)
    check("unknown api 404", req("GET", "/api/nope")[0] == 404)
finally:
    proc.terminate(); proc.wait()

# password + read-only instances
for flags, label in ((["--password", "s3cret"], "password"), (["--readonly"], "readonly")):
    p = subprocess.Popen([CLI, "--port", str(PORT), "--no-recycle"] + flags, env=env, stdout=subprocess.DEVNULL); time.sleep(0.6)
    try:
        if label == "password":
            check("auth required", req("GET", "/api/about")[0] == 401)
            import base64
            tok = base64.b64encode(b"x:s3cret").decode()
            check("auth ok", req("GET", "/api/about", headers={"Authorization": "Basic " + tok})[0] == 200)
            check("auth wrong", req("GET", "/api/about", headers={"Authorization": "Basic " + base64.b64encode(b"x:bad").decode()})[0] == 401)
        else:
            check("readonly blocks mkdir", req("GET", f"/api/mkdir?path={q('/tester/zzz')}")[0] == 403 and not os.path.exists(home + "/zzz"))
            check("readonly allows list", req("GET", "/api/list?path=/")[0] == 200)
    finally:
        p.terminate(); p.wait()

shutil.rmtree(home, ignore_errors=True)
print("\nFAILED: %s" % fails if fails else "\nALL TESTS PASSED")
sys.exit(1 if fails else 0)
