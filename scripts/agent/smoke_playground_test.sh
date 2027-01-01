#!/usr/bin/env bash
set -euo pipefail

# Deterministic offline regression test suite for scripts/agent/smoke_playground.sh:
# 1. Static safety guards:
#    - Zero wildcard binds (`0.0.0.0` / `INADDR_ANY`) in smoke_playground.sh (LOOPBACK_ONLY_BIND).
#    - Always launches lexweir-studio with `--require-live-uds` and never passes `--mock`.
#    - Installs EXIT/INT/TERM cleanup traps to prevent orphan background processes.
# 2. Full end-to-end `--headless-check` with deterministic loopback stub binaries:
#    - Exercises real HTTP 200 SSE, canary credential vaulting + auth/query redaction,
#      `// @confidential` HTTP 400 (`confidential_blocked_on_web_sidecar`), upstream 429
#      cooldown + same-tier failover HTTP 200, real cryptographic HMAC-SHA256 audit chain
#      verification (`rc=0` valid, `rc=1` tampered line 3), zero-plaintext RocksDB scan,
#      and `lexweir-studio --require-live-uds --exit-after-load` contract.
#    - Asserts `SMOKE_PLAYGROUND_OK=1`, sandbox cleanup, and zero lingering stub processes.
# 3. Red-Green plaintext canary leak detection (negative test):
#    - Stub `lexweird` intentionally leaks the canary secret into `control-plane.db/000001.log`.
#    - Asserts `smoke_playground.sh --headless-check` fails closed (non-zero) citing the leaked file.
# 4. Negative tamper-verifier check:
#    - Stub `lexweir audit-verify` falsely returns `0` on `audit-tampered.jsonl`.
#    - Asserts `smoke_playground.sh --headless-check` fails closed (non-zero).
# 5. Studio `--require-live-uds` failure propagation:
#    - Stub `lexweir-studio` exits `2` -> `smoke_playground.sh` fails closed with exit `2`
#      and still terminates all background processes cleanly.
# 6. `--keep-sandbox` preservation + `--skip-studio-launch` + invalid CLI fail-closed (`exit 2`).
# 7. Zero `socket.getfqdn()` guard (Case 6):
#    - Injects a `sitecustomize.py` trap via `PYTHONPATH` that fails immediately if any
#      loopback HTTP server invokes `socket.getfqdn()` (preventing macOS CI mDNS stalls),
#      and asserts the trap actually loaded in `>= 2` subprocesses (preventing false-green).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
SMOKE_SRC="${SCRIPT_DIR}/smoke_playground.sh"

# ---------------------------------------------------------------------------
# 1. Static safety guards
# ---------------------------------------------------------------------------
if grep -Eq '0\.0\.0\.0|INADDR_ANY|in6addr_any' "$SMOKE_SRC"; then
  echo "[FAIL] smoke_playground.sh must strictly bind 127.0.0.1 (zero wildcard binds)!" >&2
  exit 1
fi
if ! grep -Fq -- '--require-live-uds' "$SMOKE_SRC"; then
  echo "[FAIL] smoke_playground.sh must pass --require-live-uds to lexweir-studio!" >&2
  exit 1
fi
if grep -Eq -- 'STUDIO_BIN.*--mock' "$SMOKE_SRC"; then
  echo "[FAIL] smoke_playground.sh must never launch lexweir-studio with --mock!" >&2
  exit 1
fi
if ! grep -Fq 'trap cleanup EXIT' "$SMOKE_SRC"; then
  echo "[FAIL] smoke_playground.sh must install EXIT cleanup trap!" >&2
  exit 1
fi
if grep -Eq '=[[:space:]]*(Threading)?HTTPServer\(' "$SMOKE_SRC"; then
  echo "[FAIL] smoke_playground.sh must subclass ThreadingHTTPServer and override server_bind() to skip socket.getfqdn()!" >&2
  exit 1
fi

RAW_TMP="$(mktemp -d /tmp/lw-smoke-test.XXXXXX)"
TMP_ROOT="$(cd "$RAW_TMP" && pwd -P)"
EXTRA_CLEANUP_DIRS=()
cleanup_test() {
  local d
  for d in "${EXTRA_CLEANUP_DIRS[@]:-}"; do
    [[ -n "$d" && -d "$d" ]] && rm -rf "$d"
  done
  rm -rf "$TMP_ROOT"
}
trap cleanup_test EXIT

STUB_BIN="${TMP_ROOT}/bin"
mkdir -p "$STUB_BIN"

# ---------------------------------------------------------------------------
# Deterministic stub `lexweird` (loopback HTTP proxy + UDS IPC + RocksDB dir)
# ---------------------------------------------------------------------------
cat >"${STUB_BIN}/lexweird" <<'PY'
#!/usr/bin/env python3
from __future__ import annotations

import http.client
import json
import os
import re
import secrets
import signal
import socket
import socketserver
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

args = sys.argv[1:]
cfg_path = ""
port_override = 0
sock_path = ""
db_dir = ""
token_file = ""

i = 0
while i < len(args):
    a = args[i]
    if a in ("-c", "--config") and i + 1 < len(args):
        cfg_path = args[i + 1]
        i += 2
    elif a == "--port" and i + 1 < len(args):
        port_override = int(args[i + 1])
        i += 2
    elif a == "--control-sock" and i + 1 < len(args):
        sock_path = args[i + 1]
        i += 2
    elif a == "--control-db" and i + 1 < len(args):
        db_dir = args[i + 1]
        i += 2
    elif a == "--token-file" and i + 1 < len(args):
        token_file = args[i + 1]
        i += 2
    elif a == "--policy-snapshot" and i + 1 < len(args):
        i += 2
    else:
        i += 1

assert cfg_path and sock_path and db_dir and token_file, f"missing args: {args}"

Path(db_dir).mkdir(parents=True, exist_ok=True)
(Path(db_dir) / "CURRENT").write_text("MANIFEST-000001\n", encoding="utf-8")
wal_path = Path(db_dir) / "000001.log"
wal_path.write_text('{"init":"rocksdb_stub_4cf"}\n', encoding="utf-8")

pid_record = os.environ.get("STUB_LEXWEIRD_PID_FILE", "")
if pid_record:
    Path(pid_record).write_text(str(os.getpid()) + "\n", encoding="utf-8")

# Parse mock upstream port from generated policy.yaml
policy_text = Path(cfg_path).read_text(encoding="utf-8")
port_matches = re.findall(r"^\s+port:\s*(\d+)\s*$", policy_text, flags=re.MULTILINE)
gw_port = port_override or int(port_matches[0])
mock_port = int(port_matches[1]) if len(port_matches) > 1 else 0

session_token = secrets.token_hex(32)
fd = os.open(token_file, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
with os.fdopen(fd, "w", encoding="utf-8") as fh:
    fh.write(session_token + "\n")

state_lock = threading.Lock()
cooldown_until = {}
credentials = {}
traces = []
seq_counter = 0

upstreams = [
    {"id": "smoke_local_ok", "host": "127.0.0.1", "port": mock_port, "tls": False,
     "base_path_prefix": "/ok/v1", "plugin": "", "protocol": "openai_chat",
     "tool_mode": "native", "trust_tier": "local_private", "auth_mode": "none",
     "weight": 100, "cooldown_sec": 30},
    {"id": "smoke_sidecar_primary", "host": "127.0.0.1", "port": mock_port, "tls": False,
     "base_path_prefix": "/sidecar/v1", "plugin": "", "protocol": "openai_chat",
     "tool_mode": "native", "trust_tier": "web_session_sidecar", "auth_mode": "replace",
     "weight": 100, "cooldown_sec": 60},
    {"id": "smoke_paid_rate_limit", "host": "127.0.0.1", "port": mock_port, "tls": False,
     "base_path_prefix": "/rl429/v1", "plugin": "", "protocol": "openai_chat",
     "tool_mode": "native", "trust_tier": "personal_paid", "auth_mode": "replace",
     "weight": 100, "cooldown_sec": 45},
    {"id": "smoke_paid_backup", "host": "127.0.0.1", "port": mock_port, "tls": False,
     "base_path_prefix": "/backup/v1", "plugin": "", "protocol": "openai_chat",
     "tool_mode": "native", "trust_tier": "personal_paid", "auth_mode": "replace",
     "weight": 80, "cooldown_sec": 45},
]
routes = [
    {"agent": "zcode", "default_upstream": "smoke_sidecar_primary",
     "allowed_tiers": ["local_private", "enterprise_zdr", "personal_paid", "web_session_sidecar"],
     "confidential_min_tier": "enterprise_zdr", "override_model": "",
     "reasoning_override_model": "", "reasoning_model_suffix": "", "reasoning_effort_max": ""},
    {"agent": "claude", "default_upstream": "smoke_local_ok",
     "allowed_tiers": ["local_private", "enterprise_zdr"],
     "confidential_min_tier": "enterprise_zdr", "override_model": "",
     "reasoning_override_model": "", "reasoning_model_suffix": "", "reasoning_effort_max": ""},
    {"agent": "codex", "default_upstream": "smoke_paid_rate_limit",
     "allowed_tiers": ["personal_paid"],
     "confidential_min_tier": "enterprise_zdr", "override_model": "",
     "reasoning_override_model": "", "reasoning_model_suffix": "", "reasoning_effort_max": ""},
    {"agent": "default", "default_upstream": "smoke_local_ok",
     "allowed_tiers": ["local_private", "enterprise_zdr", "personal_paid", "web_session_sidecar"],
     "confidential_min_tier": "enterprise_zdr", "override_model": "",
     "reasoning_override_model": "", "reasoning_model_suffix": "", "reasoning_effort_max": ""},
]


def record_trace(item: dict):
    global seq_counter
    with state_lock:
        seq_counter += 1
        item["seq"] = seq_counter
        item["timestamp_unix_ms"] = int(time.time() * 1000)
        item["policy_rev"] = 1
        item["gateway_overhead_us"] = 120
        traces.append(item)
        with open(wal_path, "a", encoding="utf-8") as fh:
            fh.write(json.dumps(item, separators=(",", ":")) + "\n")


def sanitize_target(target: str) -> str:
    if "?" not in target:
        return target
    base, q = target.split("?", 1)
    parts = []
    for seg in q.split("&"):
        if "=" in seg:
            k, v = seg.split("=", 1)
            if any(w in k.lower() for w in ("key", "token", "secret", "auth")):
                parts.append(f"{k}=[REDACTED]")
            else:
                parts.append(seg)
        else:
            parts.append(seg)
    return base + "?" + "&".join(parts)


class StubGatewayHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        return

    def _send(self, code: int, ctype: str, body: bytes):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/healthz":
            self._send(200, "application/json", b'{"status":"ok","service":"lexweir"}')
            return
        self._send(404, "application/json", b'{"error":"not_found"}')

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0") or "0")
        raw_body = self.rfile.read(length) if length > 0 else b""
        body_text = raw_body.decode("utf-8", errors="replace")

        if os.environ.get("STUB_LEAK_CANARY_TO_ROCKSDB") == "1":
            canary_env = os.environ.get("SMOKE_CANARY_SECRET", "")
            if canary_env and canary_env in body_text:
                with open(wal_path, "a", encoding="utf-8") as fh:
                    fh.write(f"LEAKED={canary_env}\n")

        agent = "default"
        m = re.match(r"^/agent/([^/]+)(/.*)$", self.path)
        subpath = self.path
        if m:
            agent = m.group(1)
            subpath = m.group(2)

        if agent == "zcode" and "// @confidential" in body_text:
            err = b'{"error":{"message":"lexweir fail_closed: confidential_blocked_on_web_sidecar","type":"policy_blocked"}}'
            record_trace({
                "agent": "zcode",
                "allowed": False,
                "http_status": 400,
                "reject_http_status": 400,
                "reject_code": "confidential_blocked_on_web_sidecar",
                "upstream_id": "smoke_sidecar_primary",
                "trust_tier": "web_session_sidecar",
                "stripped_headers": [],
                "forwarded_target": sanitize_target(subpath),
                "failed_over": False,
                "same_tier_failover": False,
            })
            self._send(400, "application/json", err)
            return

        failed_over = False
        same_tier = False
        stripped = []
        if agent == "zcode":
            up_id = "smoke_sidecar_primary"
            tier = "web_session_sidecar"
            prefix = "/sidecar"
            if self.headers.get("Authorization"):
                stripped.append("Authorization")
        elif agent == "codex":
            now_ms = int(time.time() * 1000)
            with state_lock:
                cd_until = cooldown_until.get("smoke_paid_rate_limit", 0)
            if cd_until > now_ms:
                up_id = "smoke_paid_backup"
                prefix = "/backup"
                failed_over = True
                same_tier = True
            else:
                up_id = "smoke_paid_rate_limit"
                prefix = "/rl429"
            tier = "personal_paid"
        else:
            up_id = "smoke_local_ok"
            tier = "local_private"
            prefix = "/ok"

        fwd_target = prefix + subpath
        up_conn = http.client.HTTPConnection("127.0.0.1", mock_port, timeout=3.0)
        up_headers = {"Host": f"127.0.0.1:{mock_port}", "Content-Type": "application/json", "Connection": "close"}
        up_conn.request("POST", fwd_target, body=raw_body, headers=up_headers)
        up_resp = up_conn.getresponse()
        up_body = up_resp.read()
        up_status = up_resp.status
        up_ctype = up_resp.getheader("Content-Type", "application/json")
        up_conn.close()

        if up_status == 429 and up_id == "smoke_paid_rate_limit":
            with state_lock:
                cooldown_until[up_id] = int(time.time() * 1000) + 45000

        record_trace({
            "agent": agent,
            "allowed": True,
            "http_status": up_status,
            "reject_http_status": 0,
            "reject_code": "",
            "upstream_id": up_id,
            "trust_tier": tier,
            "stripped_headers": stripped,
            "forwarded_target": sanitize_target(fwd_target),
            "failed_over": failed_over,
            "same_tier_failover": same_tier,
        })
        self._send(up_status, up_ctype, up_body)


class StubUdsHandler(socketserver.StreamRequestHandler):
    def handle(self):
        raw = self.rfile.readline()
        if not raw:
            return
        req = json.loads(raw.decode("utf-8"))
        if req.get("token") != session_token:
            resp = {"protocol_version": 1, "ok": False, "error_code": "unauthorized", "error_message": "bad token"}
        else:
            op = req.get("op")
            if op == "status_query":
                now_ms = int(time.time() * 1000)
                ups_out = []
                with state_lock:
                    for u in upstreams:
                        uu = dict(u)
                        until = cooldown_until.get(u["id"], 0)
                        uu["in_cooldown"] = until > now_ms
                        uu["cooldown_remaining_ms"] = max(0, until - now_ms)
                        ups_out.append(uu)
                resp = {
                    "protocol_version": 1, "ok": True, "error_code": "ok",
                    "gateway_running": True, "kill_switch_active": False,
                    "audit_only": False, "no_cross_tier_failover": True,
                    "active_rev": 1, "listen_host": "127.0.0.1", "listen_port": gw_port,
                    "listen_workers": 2, "upstreams": ups_out, "routes": routes,
                    "field_permissions": [],
                }
            elif op == "put_credential":
                cid = str(req.get("id", ""))
                sec = str(req.get("secret", ""))
                mask = "****" + sec[-4:] if len(sec) > 8 else "****"
                with state_lock:
                    credentials[cid] = {"id": cid, "kind": req.get("kind", "api_key"), "masked_preview": mask}
                resp = {"protocol_version": 1, "ok": True, "error_code": "ok", "credential": credentials[cid]}
            elif op == "list_credentials":
                with state_lock:
                    creds = list(credentials.values())
                resp = {"protocol_version": 1, "ok": True, "error_code": "ok", "credentials": creds}
            elif op == "query_traffic_list":
                with state_lock:
                    items = list(reversed(traces))
                resp = {"protocol_version": 1, "ok": True, "error_code": "ok", "items": items}
            else:
                resp = {"protocol_version": 1, "ok": True, "error_code": "ok"}
        self.wfile.write((json.dumps(resp, separators=(",", ":")) + "\n").encode("utf-8"))
        self.wfile.flush()


class LoopbackThreadingHTTPServer(ThreadingHTTPServer):
    """Skip HTTPServer.server_bind()'s socket.getfqdn() mDNS reverse lookup."""

    daemon_threads = True

    def server_bind(self):
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = host or "127.0.0.1"
        self.server_port = port


class ThreadingUnixServer(socketserver.ThreadingMixIn, socketserver.UnixStreamServer):
    daemon_threads = True


if os.path.exists(sock_path):
    os.unlink(sock_path)

gw_srv = LoopbackThreadingHTTPServer(("127.0.0.1", gw_port), StubGatewayHandler)
uds_srv = ThreadingUnixServer(sock_path, StubUdsHandler)
os.chmod(sock_path, 0o600)

t_uds = threading.Thread(target=uds_srv.serve_forever, kwargs={"poll_interval": 0.1}, daemon=True)
t_uds.start()


def stop_all(signum, frame):
    threading.Thread(target=gw_srv.shutdown, daemon=True).start()
    threading.Thread(target=uds_srv.shutdown, daemon=True).start()


signal.signal(signal.SIGTERM, stop_all)
signal.signal(signal.SIGINT, stop_all)

try:
    gw_srv.serve_forever(poll_interval=0.1)
finally:
    gw_srv.server_close()
    uds_srv.server_close()
    for p in (sock_path, token_file):
        try:
            os.unlink(p)
        except OSError:
            pass
PY
chmod +x "${STUB_BIN}/lexweird"

# ---------------------------------------------------------------------------
# Deterministic stub `lexweir` implementing real HMAC-SHA256 `audit-verify`
# ---------------------------------------------------------------------------
cat >"${STUB_BIN}/lexweir" <<'PY'
#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import hmac
import json
import os
import sys

args = sys.argv[1:]
if not args or args[0] != "audit-verify":
    print("unsupported stub command", file=sys.stderr)
    sys.exit(2)

key_file = ""
audit_file = ""
i = 1
while i < len(args):
    if args[i] == "--key-file" and i + 1 < len(args):
        key_file = args[i + 1]
        i += 2
    elif args[i] == "--json":
        i += 1
    else:
        audit_file = args[i]
        i += 1

if os.environ.get("STUB_FAKE_GREEN_AUDIT_VERIFY") == "1":
    print(json.dumps({"chain_intact": True, "verified_records": 5}))
    sys.exit(0)

with open(key_file, "r", encoding="utf-8") as fh:
    key_bytes = bytes.fromhex(fh.read().strip())

with open(audit_file, "r", encoding="utf-8") as fh:
    lines = [ln.rstrip("\n") for ln in fh if ln.strip()]

prev = "0" * 64
for lineno, line in enumerate(lines, start=1):
    obj = json.loads(line)
    entry_hmac = obj["entry_hmac_hex"]
    prev_hmac = obj["prev_hmac_hex"]
    if prev_hmac != prev:
        print(json.dumps({"chain_intact": False, "broken_line_number": lineno, "failure_code": "prev_hmac_mismatch"}))
        sys.exit(1)
    canon_obj = {k: v for k, v in obj.items() if k not in ("entry_hmac_hex", "prev_hmac_hex")}
    canon = json.dumps(canon_obj, separators=(",", ":"), sort_keys=True, ensure_ascii=True)
    expected = hmac.new(key_bytes, (prev_hmac + canon).encode("utf-8"), hashlib.sha256).hexdigest()
    if not hmac.compare_digest(expected, entry_hmac):
        print(json.dumps({"chain_intact": False, "broken_line_number": lineno, "failure_code": "hmac_mismatch"}))
        sys.exit(1)
    prev = entry_hmac

print(json.dumps({"chain_intact": True, "verified_records": len(lines)}))
sys.exit(0)
PY
chmod +x "${STUB_BIN}/lexweir"

# ---------------------------------------------------------------------------
# Deterministic stub `lexweir-studio` validating `--require-live-uds` & UDS
# ---------------------------------------------------------------------------
cat >"${STUB_BIN}/lexweir-studio" <<'PY'
#!/usr/bin/env python3
from __future__ import annotations

import json
import os
import socket
import sys

args = sys.argv[1:]
if "--mock" in args:
    print("FAIL: --mock must never be passed by smoke_playground.sh", file=sys.stderr)
    sys.exit(9)
if "--require-live-uds" not in args:
    print("FAIL: --require-live-uds missing", file=sys.stderr)
    sys.exit(9)
if os.environ.get("STUB_STUDIO_FORCE_EXIT_2") == "1":
    print("[lexweir-studio] Fail-Closed (--require-live-uds): simulated UDS handshake error", file=sys.stderr)
    sys.exit(2)

sock_path = ""
for i, a in enumerate(args):
    if a == "--socket" and i + 1 < len(args):
        sock_path = args[i + 1]

tok_path = os.path.join(os.path.dirname(sock_path), "ctl.token")
with open(tok_path, "r", encoding="utf-8") as fh:
    tok = fh.read().strip()

s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(2.0)
s.connect(sock_path)
s.sendall((json.dumps({"op": "status_query", "token": tok, "include_upstreams": True, "include_routes": True}) + "\n").encode("utf-8"))
resp = json.loads(s.recv(65536).decode("utf-8").split("\n", 1)[0])
s.close()
assert resp.get("ok") is True, f"studio UDS status_query failed: {resp}"
print("STUDIO_LIVE_CHECK_OK=1")
print("DATA_SOURCE=LIVE · UDS")
sys.exit(0)
PY
chmod +x "${STUB_BIN}/lexweir-studio"

# ---------------------------------------------------------------------------
# 2. Case 1: Full green `--headless-check` + zero orphan processes
# ---------------------------------------------------------------------------
PID_FILE="${TMP_ROOT}/case1_lexweird.pid"
OUT1="$(
  STUB_LEXWEIRD_PID_FILE="$PID_FILE" \
  bash "$SMOKE_SRC" \
    --headless-check \
    --lexweird-bin "${STUB_BIN}/lexweird" \
    --lexweir-bin "${STUB_BIN}/lexweir" \
    --studio-bin "${STUB_BIN}/lexweir-studio"
)"
echo "$OUT1"
if ! printf '%s\n' "$OUT1" | grep -Fq "SMOKE_PLAYGROUND_OK=1"; then
  echo "[FAIL] Case 1: missing SMOKE_PLAYGROUND_OK=1" >&2
  exit 1
fi
if [[ -s "$PID_FILE" ]]; then
  STUB_PID="$(tr -d '[:space:]' < "$PID_FILE")"
  if kill -0 "$STUB_PID" 2>/dev/null; then
    echo "[FAIL] Case 1: stub lexweird pid=${STUB_PID} leaked after exit!" >&2
    exit 1
  fi
fi
echo "[PASS] Case 1: --headless-check end-to-end 5-traffic + audit + Studio + cleanup"

# ---------------------------------------------------------------------------
# 3. Case 2 (Red-Green): Plaintext canary leak in RocksDB MUST fail closed
# ---------------------------------------------------------------------------
set +e
OUT2="$(
  STUB_LEAK_CANARY_TO_ROCKSDB=1 \
  bash "$SMOKE_SRC" \
    --headless-check \
    --lexweird-bin "${STUB_BIN}/lexweird" \
    --lexweir-bin "${STUB_BIN}/lexweir" \
    --studio-bin "${STUB_BIN}/lexweir-studio" 2>&1
)"
RC2=$?
set -e
if [[ "$RC2" -eq 0 ]]; then
  echo "[FAIL] Case 2: canary plaintext leak in RocksDB was NOT caught!" >&2
  exit 1
fi
if ! printf '%s\n' "$OUT2" | grep -Fq "SECURITY FAILURE"; then
  echo "[FAIL] Case 2: expected SECURITY FAILURE diagnostic, got: $OUT2" >&2
  exit 1
fi
echo "[PASS] Case 2: plaintext canary leak in sandbox RocksDB caught fail-closed (rc=${RC2})"

# ---------------------------------------------------------------------------
# 4. Case 3: Fake-green audit-verify on tampered line 3 MUST fail closed
# ---------------------------------------------------------------------------
set +e
OUT3="$(
  STUB_FAKE_GREEN_AUDIT_VERIFY=1 \
  bash "$SMOKE_SRC" \
    --headless-check \
    --lexweird-bin "${STUB_BIN}/lexweird" \
    --lexweir-bin "${STUB_BIN}/lexweir" \
    --studio-bin "${STUB_BIN}/lexweir-studio" 2>&1
)"
RC3=$?
set -e
if [[ "$RC3" -eq 0 ]]; then
  echo "[FAIL] Case 3: fake-green tampered audit-verify was NOT rejected!" >&2
  exit 1
fi
echo "[PASS] Case 3: tampered audit-verify false-green caught fail-closed (rc=${RC3})"

# ---------------------------------------------------------------------------
# 5. Case 4: Studio --require-live-uds exit 2 propagation & process cleanup
# ---------------------------------------------------------------------------
PID_FILE4="${TMP_ROOT}/case4_lexweird.pid"
set +e
OUT4="$(
  STUB_LEXWEIRD_PID_FILE="$PID_FILE4" \
  STUB_STUDIO_FORCE_EXIT_2=1 \
  bash "$SMOKE_SRC" \
    --headless-check \
    --lexweird-bin "${STUB_BIN}/lexweird" \
    --lexweir-bin "${STUB_BIN}/lexweir" \
    --studio-bin "${STUB_BIN}/lexweir-studio" 2>&1
)"
RC4=$?
set -e
if [[ "$RC4" -ne 2 ]]; then
  echo "[FAIL] Case 4: expected Studio exit code 2 propagation, got rc=${RC4}, out=${OUT4}" >&2
  exit 1
fi
if [[ -s "$PID_FILE4" ]]; then
  STUB_PID4="$(tr -d '[:space:]' < "$PID_FILE4")"
  if kill -0 "$STUB_PID4" 2>/dev/null; then
    echo "[FAIL] Case 4: stub lexweird pid=${STUB_PID4} leaked after Studio exit 2!" >&2
    exit 1
  fi
fi
echo "[PASS] Case 4: Studio --require-live-uds exit 2 propagated cleanly with zero orphans"

# ---------------------------------------------------------------------------
# 6. Case 5: --keep-sandbox + --skip-studio-launch & invalid CLI fail-closed
# ---------------------------------------------------------------------------
OUT5="$(
  bash "$SMOKE_SRC" \
    --headless-check \
    --keep-sandbox \
    --skip-studio-launch \
    --lexweird-bin "${STUB_BIN}/lexweird" \
    --lexweir-bin "${STUB_BIN}/lexweir"
)"
KEPT_DIR="$(printf '%s\n' "$OUT5" | awk -F= '/^SANDBOX_DIR=/{print $2}' | tail -n 1)"
if [[ -z "$KEPT_DIR" || ! -d "$KEPT_DIR" ]]; then
  echo "[FAIL] Case 5: --keep-sandbox did not preserve SANDBOX_DIR: $OUT5" >&2
  exit 1
fi
EXTRA_CLEANUP_DIRS+=("$KEPT_DIR")
if [[ ! -f "${KEPT_DIR}/audit.jsonl" || ! -f "${KEPT_DIR}/audit-tampered.jsonl" ]]; then
  echo "[FAIL] Case 5: kept sandbox missing audit.jsonl or audit-tampered.jsonl" >&2
  exit 1
fi

set +e
bash "$SMOKE_SRC" --unknown-flag >/dev/null 2>&1
RC_UNK=$?
bash "$SMOKE_SRC" --skip-studio-launch >/dev/null 2>&1
RC_SKIP_NO_HEADLESS=$?
bash "$SMOKE_SRC" --headless-check --lexweird-bin "/nonexistent/lexweird" --lexweir-bin "${STUB_BIN}/lexweir" --studio-bin "${STUB_BIN}/lexweir-studio" >/dev/null 2>&1
RC_MISSING_BIN=$?
set -e

if [[ "$RC_UNK" -ne 2 || "$RC_SKIP_NO_HEADLESS" -ne 2 || "$RC_MISSING_BIN" -eq 0 ]]; then
  echo "[FAIL] Case 5: CLI fail-closed checks failed (unk=${RC_UNK} skip=${RC_SKIP_NO_HEADLESS} missing=${RC_MISSING_BIN})" >&2
  exit 1
fi
echo "[PASS] Case 5: --keep-sandbox, --skip-studio-launch, and fail-closed CLI guards passed"

# ---------------------------------------------------------------------------
# 7. Case 6: Enforce zero `socket.getfqdn()` calls in loopback Python servers
# ---------------------------------------------------------------------------
NO_FQDN_DIR="${TMP_ROOT}/no_getfqdn_site"
mkdir -p "$NO_FQDN_DIR"
FQDN_MARKER="${TMP_ROOT}/getfqdn_guard_pids.txt"
cat >"${NO_FQDN_DIR}/sitecustomize.py" <<'PY'
import os
import socket

_marker = os.environ.get("SMOKE_TEST_GETFQDN_GUARD_MARKER", "")
if _marker:
    with open(_marker, "a", encoding="utf-8") as _fh:
        _fh.write(f"{os.getpid()}\n")


def _banned_getfqdn(*args, **kwargs):
    raise AssertionError(
        "FORBIDDEN: socket.getfqdn() must not be called in loopback smoke servers "
        "(stalls on macOS CI mDNS reverse lookups)"
    )


socket.getfqdn = _banned_getfqdn
PY

OUT6="$(
  PYTHONPATH="${NO_FQDN_DIR}${PYTHONPATH:+:$PYTHONPATH}" \
  SMOKE_TEST_GETFQDN_GUARD_MARKER="$FQDN_MARKER" \
  bash "$SMOKE_SRC" \
    --headless-check \
    --lexweird-bin "${STUB_BIN}/lexweird" \
    --lexweir-bin "${STUB_BIN}/lexweir" \
    --studio-bin "${STUB_BIN}/lexweir-studio"
)"
if ! printf '%s\n' "$OUT6" | grep -Fq "SMOKE_PLAYGROUND_OK=1"; then
  echo "[FAIL] Case 6: --headless-check under banned socket.getfqdn() failed: $OUT6" >&2
  exit 1
fi
GUARDED_PIDS="$(sort -u "$FQDN_MARKER" 2>/dev/null | wc -l | tr -d '[:space:]')"
if [[ -z "$GUARDED_PIDS" || "$GUARDED_PIDS" -lt 2 ]]; then
  echo "[FAIL] Case 6: sitecustomize getfqdn trap loaded in only ${GUARDED_PIDS:-0} subprocess(es) (expected >= 2; refusing false-green)" >&2
  exit 1
fi
echo "[PASS] Case 6: zero socket.getfqdn() calls verified across loopback servers (${GUARDED_PIDS} guarded python subprocesses)"
echo "ALL smoke_playground_test.sh CHECKS PASSED"
