#!/usr/bin/env python3
"""
lan_bridge.py — plain-HTTP LAN proxy to an OpenAI-compatible HTTPS endpoint.

bare metal (llm.asm) speaks plain HTTP to this bridge; the bridge holds the
API key and talks HTTPS to the upstream endpoint. The bare-metal machine never
sees a certificate or a key.

  SUBOS_ENDPOINT   upstream base URL (default: https://muxrouter.arthurus36.cloud/v1)
  SUBOS_API_KEY    upstream bearer token; falls back to MUXROUTER_API_KEY, then OPENAI_API_KEY
  SUBOS_MODEL      model id forwarded when the request body omits one (default: qwen4-35b-a3b)
  LAN_PORT         listen port (default: 8124)
  LAN_HOST         listen address (default: 0.0.0.0)
  LAN_MAX_BODY     max request bytes proxied (default: 8192; bare metal rx buf is 4096)

POST /v1/chat/completions  ->  POST {endpoint}/chat/completions
POST /                    ->  same (bare-metal firmware may use bare path)
GET  /v1/models           ->  GET  {endpoint}/models
GET  /health              ->  local liveness
"""
import json
import os
import sys
import urllib.request
import urllib.error
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ENDPOINT = os.environ.get('SUBOS_ENDPOINT', 'https://muxrouter.arthurus36.cloud/v1').rstrip('/')
API_KEY = (os.environ.get('SUBOS_API_KEY') or os.environ.get('MUXROUTER_API_KEY')
           or os.environ.get('OPENAI_API_KEY'))
MODEL = os.environ.get('SUBOS_MODEL', 'qwen4-35b-a3b')
PORT = int(os.environ.get('LAN_PORT', '8124'))
HOST = os.environ.get('LAN_HOST', '0.0.0.0')
MAX_REQ = int(os.environ.get('LAN_MAX_BODY', '8192'))

def log(msg):
    print(f'bridge: {msg}', flush=True)

def upstream(path, body=None, timeout=120):
    url = f'{ENDPOINT}{path}'
    ua = 'lan-bridge/0.1 (llm.asm)'
    if body is None:
        req = urllib.request.Request(url, headers={'Authorization': f'Bearer {API_KEY}', 'User-Agent': ua})
    else:
        req = urllib.request.Request(
            url, data=body, method='POST',
            headers={'Authorization': f'Bearer {API_KEY}',
                     'Content-Type': 'application/json',
                     'User-Agent': ua})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()
    except Exception as e:
        return 502, json.dumps({'error': {'message': str(e)}}).encode()

class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.0'   # Connection: close semantics end to end

    def _send(self, code, data, ctype='application/json'):
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _read_body(self):
        n = int(self.headers.get('Content-Length', 0))
        if n > MAX_REQ:
            return None
        return self.rfile.read(n) if n else b''

    def do_GET(self):
        if self.path in ('/health', '/healthz'):
            self._send(200, b'{"status":"ok"}')
            return
        if self.path in ('/v1/models', '/models'):
            code, data = upstream('/models', timeout=30)
            self._send(code, data)
            return
        self._send(404, b'{"error":{"message":"not found"}}')

    def do_POST(self):
        body = self._read_body()
        if body is None:
            self._send(413, b'{"error":{"message":"request too large"}}')
            return
        if self.path not in ('/v1/chat/completions', '/chat/completions', '/'):
            self._send(404, b'{"error":{"message":"not found"}}')
            return
        try:
            payload = json.loads(body) if body else {}
        except json.JSONDecodeError:
            payload = {}
        if not payload.get('model') or payload['model'] in ('test-model', 'llm.asm'):
            # bare-metal nettest and the bmnet web UI send a placeholder model;
            # forward the configured one instead
            payload['model'] = MODEL
        if 'stream' not in payload:
            payload['stream'] = False
        data = json.dumps(payload).encode()
        code, resp = upstream('/chat/completions', data)
        self._send(code, resp)

    def log_message(self, fmt, *args):
        log(fmt % args)

if __name__ == '__main__':
    if not API_KEY:
        print('bridge: no upstream key (set SUBOS_API_KEY / MUXROUTER_API_KEY / OPENAI_API_KEY)', file=sys.stderr)
        sys.exit(1)
    log(f'listening on http://{HOST}:{PORT} -> {ENDPOINT} (model default={MODEL}, key len={len(API_KEY)})')
    ThreadingHTTPServer((HOST, PORT), Handler).serve_forever()
