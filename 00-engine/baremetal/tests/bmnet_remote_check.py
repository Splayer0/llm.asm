"""Check a bmnet-remote LAN API from the host: /health, GET / (UI), and
POST /v1/chat/completions against the remote engine (LAN bridge -> upstream
OpenAI-compatible endpoint).

usage: bmnet_remote_check.py BASE_URL (--token HEX | --log SERIAL_LOG) [--host HOST] [--timeout S]

Passes when the model answer comes back non-empty, is NOT the mock echo, and is
NOT the remote engine's error sentinel.
"""
import argparse
import json
import os
import re
import socket
import sys
import urllib.error
import urllib.parse
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("base")
ap.add_argument("--token")
ap.add_argument("--log")
ap.add_argument("--host")
ap.add_argument("--timeout", type=int, default=150)
ap.add_argument("--max-tokens", type=int, default=512)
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
            return r.status, r.read().decode("utf-8", errors="replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", errors="replace")
    except (TimeoutError, socket.timeout) as e:
        return 0, f"<timeout after {timeout or a.timeout}s: {e}>"
    except urllib.error.URLError as e:
        return 0, f"<url error: {e}>"


def check(name, ok, detail):
    global failed
    failed += not ok
    print(f"{'PASS' if ok else 'FAIL'} {name}: {detail}")


st, body = call("GET", "/health", auth=False, timeout=30)
check("GET /health", st == 200 and json.loads(body) == {"status": "ok"}, f"{st} {body}")

st, body = call("GET", "/", timeout=30)
check("GET / serves UI", st == 200 and "<textarea id=\"in\"" in body, f"{st} {len(body)} bytes")

# TLS builds: enter the upstream key at runtime (RAM only in the guest)
upstream_key_env = os.environ.get("UPSTREAM_KEY_ENV", "MUXROUTER_API_KEY")
upstream_key = os.environ.get(upstream_key_env)
if upstream_key:
    st, body = call("POST", "/v1/upstream", {"key": upstream_key}, timeout=30)
    check("POST /v1/upstream stores key", st == 200 and '"key_stored"' in body, f"{st} {body}")
else:
    print(f"SKIP POST /v1/upstream: env {upstream_key_env} not set")

st, body = call(
    "POST",
    "/v1/chat/completions",
    {
        "messages": [{"role": "user", "content": "Reply with exactly the word: pong"}],
        "max_tokens": max(a.max_tokens, 512),
    },
    timeout=a.timeout,
)
content = ""
source = "content"
if st == 200:
    try:
        msg = json.loads(body)["choices"][0]["message"]
        if msg.get("content"):
            content = msg["content"]
            source = "content"
        elif msg.get("reasoning_content"):
            content = msg["reasoning_content"]
            source = "reasoning_content"
    except Exception as e:
        content = f"<parse error {e}>"
else:
    content = body

is_err = content.startswith("[error:") or content.startswith("<")
check(
    "POST chat returns upstream answer (not mock)",
    st == 200 and bool(content.strip()) and not content.startswith("[mock] ") and not is_err,
    f"{st} source={source} content={content[:120]!r}",
)

sys.exit(1 if failed else 0)
