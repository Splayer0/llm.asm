"""Check a bmnet-remote LAN API from the host: /health, GET / (UI), and
POST /v1/chat/completions against the remote engine (LAN bridge -> upstream
OpenAI-compatible endpoint).

usage: bmnet_remote_check.py BASE_URL (--token HEX | --log SERIAL_LOG) [--host HOST] [--timeout S]

Passes when the model answer comes back non-empty and is NOT the mock echo.
"""
import argparse
import json
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("base")
ap.add_argument("--token")
ap.add_argument("--log")
ap.add_argument("--host")
ap.add_argument("--timeout", type=int, default=120)
a = ap.parse_args()
token, host = a.token, a.host
if a.log:
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", open(a.log, "rb").read().decode("latin-1"))
    token = token or re.search(r"NET: Bearer ([0-9a-f]{32})", text).group(1)
    host = host or re.search(r"NET: http://([0-9.]+):8080/", text).group(1) + ":8080"
host = host or urllib.parse.urlparse(a.base).netloc
failed = 0


def call(method, path, body=None, auth=True, timeout=None):
    headers = {"Host": host}
    if auth:
        headers["Authorization"] = f"Bearer {token}"
    data = None
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(a.base + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout or a.timeout) as r:
            return r.status, r.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


def check(name, ok, detail):
    global failed
    failed += not ok
    print(f"{'PASS' if ok else 'FAIL'} {name}: {detail}")


st, body = call("GET", "/health", auth=False)
check("GET /health", st == 200 and json.loads(body) == {"status": "ok"}, f"{st} {body}")

st, body = call("GET", "/")
check("GET / serves UI", st == 200 and "<textarea id=\"in\"" in body, f"{st} {len(body)} bytes")

st, body = call("POST", "/v1/chat/completions",
                {"messages": [{"role": "user", "content": "Reply with exactly the word: pong"}],
                 "max_tokens": 256})
content = ""
try:
    content = json.loads(body)["choices"][0]["message"]["content"] or ""
except Exception as e:
    content = f"<parse error {e}>"
check("POST chat returns upstream answer (not mock)",
      st == 200 and content and not content.startswith("[mock] "),
      f"{st} content={content[:120]!r}")

sys.exit(1 if failed else 0)
