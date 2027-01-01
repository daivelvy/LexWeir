#!/usr/bin/env bash
set -euo pipefail

# LexWeir 一键预灌真流量验收沙盒 (Loopback-Only, Zero-Plaintext-At-Rest)
#
# 在系统临时隔离沙盒目录中自动拉起 127.0.0.1 本地回环仿真上游与真实 `lexweird`
# （真实 RocksDB 4-CF + 真实 UDS），2 秒内打入 5 类标准真流量与审计篡改样本并校验：
#   1) 正常流式聊天请求返回 HTTP 200（SSE）
#   2) 携带金丝雀假密钥请求返回 HTTP 200 + 剥离认证/Query 脱敏 + 控制面零明文槽位记录
#   3) 携带 `// @confidential` 注释请求在 `web_session_sidecar` 路由下触发 HTTP 400
#      (`confidential_blocked_on_web_sidecar`)
#   4) 模拟上游返回 HTTP 429 触发连接池真实冷却计数 + 同级 Failover 200
#   5) 生成真实 HMAC-SHA256 审计链 `audit.jsonl`（`lexweir audit-verify` 返回 0）并
#      派生第 3 行被篡改的 `audit-tampered.jsonl`（`lexweir audit-verify` 返回 1）
#   6) 机械扫描沙盒持久化目录（RocksDB WAL/SST/日志/审计文件）断言零明文金丝雀残留
#   7) 以 `--require-live-uds` 连接真实 `ctl.sock` 校验/弹出 LexWeir Studio
#
# 用法：
#   bash scripts/agent/smoke_playground.sh [--headless-check] [--keep-sandbox]
#        [--skip-studio-launch] [--lexweird-bin <path>] [--lexweir-bin <path>]
#        [--studio-bin <path>]

HEADLESS_CHECK=0
KEEP_SANDBOX=0
SKIP_STUDIO_LAUNCH=0
LEXWEIRD_BIN="${LEXWEIRD_BIN:-}"
LEXWEIR_BIN="${LEXWEIR_BIN:-}"
STUDIO_BIN="${LEXWEIR_STUDIO_BIN:-}"

usage() {
  cat <<'EOF'
用法:
  bash scripts/agent/smoke_playground.sh [选项]

选项:
  --headless-check       无头全自动断言模式（5 类真流量 + 零明文扫描 + 正反验签 + Studio Offscreen 校验，
                         成功后打印 SMOKE_PLAYGROUND_OK=1 并以退出码 0 干净退出）
  --keep-sandbox         退出时保留隔离沙盒目录并打印 SANDBOX_DIR（所有后台子进程仍会彻底终止）
  --skip-studio-launch   仅与 --headless-check 配合，在无 Qt6 环境中跳过拉起 lexweir-studio，
                         仍执行完整真实 UDS status_query / query_traffic_list / list_credentials 校验
  --lexweird-bin <path>  指定 lexweird 可执行文件路径
  --lexweir-bin <path>   指定 lexweir 可执行文件路径
  --studio-bin <path>    指定 lexweir-studio 可执行文件路径
  -h, --help             显示本帮助信息
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --headless-check)
      HEADLESS_CHECK=1
      shift
      ;;
    --keep-sandbox)
      KEEP_SANDBOX=1
      shift
      ;;
    --skip-studio-launch)
      SKIP_STUDIO_LAUNCH=1
      shift
      ;;
    --lexweird-bin)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "ERROR: --lexweird-bin 需要可执行文件路径" >&2
        exit 2
      fi
      LEXWEIRD_BIN="$2"
      shift 2
      ;;
    --lexweir-bin)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "ERROR: --lexweir-bin 需要可执行文件路径" >&2
        exit 2
      fi
      LEXWEIR_BIN="$2"
      shift 2
      ;;
    --studio-bin)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "ERROR: --studio-bin 需要可执行文件路径" >&2
        exit 2
      fi
      STUDIO_BIN="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "ERROR: 未知参数: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

if [[ "$SKIP_STUDIO_LAUNCH" -eq 1 && "$HEADLESS_CHECK" -eq 0 ]]; then
  echo "ERROR: --skip-studio-launch 仅允许配合 --headless-check 使用" >&2
  exit 2
fi

if ! command -v python3 >/dev/null 2>&1; then
  echo "ERROR: 未找到 python3（沙盒仿真上游与 UDS 编排依赖 Python 3 标准库）" >&2
  exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd -P)"

resolve_binary() {
  local explicit="$1"
  shift
  if [[ -n "$explicit" ]]; then
    if [[ -x "$explicit" && ! -d "$explicit" ]]; then
      printf '%s\n' "$explicit"
      return 0
    fi
    return 1
  fi
  local cand
  for cand in "$@"; do
    if [[ "$cand" == /* ]]; then
      if [[ -x "$cand" && ! -d "$cand" ]]; then
        printf '%s\n' "$cand"
        return 0
      fi
    else
      if command -v "$cand" >/dev/null 2>&1; then
        command -v "$cand"
        return 0
      fi
    fi
  done
  return 1
}

if ! LEXWEIRD_BIN="$(resolve_binary "$LEXWEIRD_BIN" \
    "${REPO_ROOT}/build-control-plane/lexweird" \
    "${REPO_ROOT}/build/lexweird" \
    "lexweird")"; then
  echo "ERROR: 未找到可执行的 lexweird 二进制（请先构建 -DLEXWEIR_ENABLE_CONTROL_PLANE=ON 或传入 --lexweird-bin）" >&2
  exit 1
fi

if ! LEXWEIR_BIN="$(resolve_binary "$LEXWEIR_BIN" \
    "${REPO_ROOT}/build-control-plane/lexweir" \
    "${REPO_ROOT}/build-guards/lexweir" \
    "${REPO_ROOT}/build/lexweir" \
    "lexweir")"; then
  echo "ERROR: 未找到可执行的 lexweir 二进制（请先构建或传入 --lexweir-bin）" >&2
  exit 1
fi

if [[ "$SKIP_STUDIO_LAUNCH" -eq 0 ]]; then
  if ! STUDIO_BIN="$(resolve_binary "$STUDIO_BIN" \
      "${REPO_ROOT}/build-studio/lexweir-studio" \
      "lexweir-studio")"; then
    echo "ERROR: 未找到可执行的 lexweir-studio 二进制（请先构建 apps/studio 或传入 --studio-bin；无 Qt6 的后端无头校验可传 --headless-check --skip-studio-launch）" >&2
    exit 1
  fi
fi

# 创建隔离沙盒目录并解析真实物理路径（使用短路径 /tmp/lw-smoke.XXXXXX 避免 POSIX sun_path 104B 溢出，并解析 macOS /tmp -> /private/tmp）
RAW_SANDBOX="$(mktemp -d /tmp/lw-smoke.XXXXXX)"
SANDBOX_DIR="$(cd "$RAW_SANDBOX" && pwd -P)"
chmod 700 "$SANDBOX_DIR"

MOCK_UPSTREAM_PID=""
LEXWEIRD_PID=""
CLEANED_UP=0

terminate_pid() {
  local pid="$1"
  if [[ -z "$pid" ]]; then
    return 0
  fi
  if kill -0 "$pid" 2>/dev/null; then
    kill -TERM "$pid" 2>/dev/null || true
    local i=0
    while [[ "$i" -lt 40 ]]; do
      if ! kill -0 "$pid" 2>/dev/null; then
        break
      fi
      sleep 0.05
      i=$((i + 1))
    done
    if kill -0 "$pid" 2>/dev/null; then
      kill -KILL "$pid" 2>/dev/null || true
    fi
  fi
  wait "$pid" 2>/dev/null || true
}

cleanup() {
  local exit_code=$?
  if [[ "$CLEANED_UP" -eq 1 ]]; then
    return "$exit_code"
  fi
  CLEANED_UP=1
  terminate_pid "$LEXWEIRD_PID"
  terminate_pid "$MOCK_UPSTREAM_PID"
  if [[ "$KEEP_SANDBOX" -eq 1 ]]; then
    echo "SANDBOX_DIR=${SANDBOX_DIR}"
  else
    rm -rf "$SANDBOX_DIR"
  fi
  return "$exit_code"
}

on_signal() {
  local sig="$1"
  cleanup
  if [[ "$sig" == "INT" ]]; then
    exit 130
  fi
  exit 143
}

trap cleanup EXIT
trap 'on_signal INT' INT
trap 'on_signal TERM' TERM

POLICY_YAML="${SANDBOX_DIR}/policy.yaml"
CTL_DB="${SANDBOX_DIR}/control-plane.db"
CTL_SOCK="${SANDBOX_DIR}/ctl.sock"
CTL_TOKEN="${SANDBOX_DIR}/ctl.token"
AUDIT_KEY="${SANDBOX_DIR}/audit.key"
AUDIT_JSONL="${SANDBOX_DIR}/audit.jsonl"
AUDIT_TAMPERED_JSONL="${SANDBOX_DIR}/audit-tampered.jsonl"
MOCK_UPSTREAM_PY="${SANDBOX_DIR}/mock_upstream.py"
MOCK_UPSTREAM_PORT_FILE="${SANDBOX_DIR}/mock_upstream.port"
MOCK_UPSTREAM_LOG="${SANDBOX_DIR}/mock_upstream.log"
LEXWEIRD_LOG="${SANDBOX_DIR}/lexweird.log"

# 金丝雀假密钥仅保存在环境变量内存中，严禁写入 policy.yaml 或任何落盘源码/配置
SMOKE_CANARY_SECRET="sk-live-CANARY-SMOKE-99887766554433221100"
export SMOKE_CANARY_SECRET

# ---------------------------------------------------------------------------
# 1. 启动 100% 绑定 127.0.0.1 的本地回环仿真上游（零公网连接、零三方依赖）
# ---------------------------------------------------------------------------
cat >"$MOCK_UPSTREAM_PY" <<'PY'
from __future__ import annotations

import json
import os
import re
import signal
import socketserver
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

port_file = sys.argv[1]
canary = os.environ.get("SMOKE_CANARY_SECRET", "")
vault_re = re.compile(r"__LEXW_SEC_[0-9A-F]{4}_")

stats_lock = threading.Lock()
stats = {
    "ok_hits": 0,
    "sidecar_hits": 0,
    "rl429_hits": 0,
    "backup_hits": 0,
    "probe_hits": 0,
    "sidecar_saw_canary_auth": False,
    "sidecar_saw_vault_placeholder": False,
}


def make_sse_body(content: str, prompt_tokens: int = 24, completion_tokens: int = 12) -> bytes:
    chunk1 = {
        "id": "chatcmpl-smoke-1",
        "object": "chat.completion.chunk",
        "model": "smoke-model",
        "choices": [{"index": 0, "delta": {"role": "assistant", "content": content}, "finish_reason": None}],
    }
    chunk2 = {
        "id": "chatcmpl-smoke-1",
        "object": "chat.completion.chunk",
        "model": "smoke-model",
        "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
        "usage": {
            "prompt_tokens": prompt_tokens,
            "completion_tokens": completion_tokens,
            "total_tokens": prompt_tokens + completion_tokens,
        },
    }
    return (
        f"data: {json.dumps(chunk1, separators=(',', ':'))}\n\n"
        f"data: {json.dumps(chunk2, separators=(',', ':'))}\n\n"
        "data: [DONE]\n\n"
    ).encode("utf-8")


class SmokeUpstreamHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        # 绝不将请求头或请求体写入磁盘日志
        return

    def _send_json(self, status: int, obj: dict, extra_headers=None):
        body = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def _send_sse(self, body: bytes):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path == "/__smoke_stats":
            with stats_lock:
                snap = dict(stats)
            self._send_json(200, snap)
            return
        if path == "/readyz" or path.endswith("/models"):
            with stats_lock:
                stats["probe_hits"] += 1
            self._send_json(200, {"object": "list", "data": [{"id": "smoke-model"}]})
            return
        self._send_json(404, {"error": "not_found"})

    def do_POST(self):
        path = self.path.split("?", 1)[0]
        length = int(self.headers.get("Content-Length", "0") or "0")
        raw_body = self.rfile.read(length) if length > 0 else b""
        text_body = raw_body.decode("utf-8", errors="replace")

        if path.startswith("/rl429/"):
            with stats_lock:
                stats["rl429_hits"] += 1
            self._send_json(
                429,
                {"error": {"message": "simulated upstream 429 rate limit", "type": "rate_limit_error"}},
                extra_headers={"Retry-After": "45"},
            )
            return

        if path.startswith("/sidecar/"):
            auth_hdr = self.headers.get("Authorization", "")
            saw_canary_auth = bool(canary and canary in auth_hdr)
            placeholders = vault_re.findall(text_body)
            with stats_lock:
                stats["sidecar_hits"] += 1
                if saw_canary_auth:
                    stats["sidecar_saw_canary_auth"] = True
                if placeholders:
                    stats["sidecar_saw_vault_placeholder"] = True
            reply = f"vaulted:{placeholders[0]}" if placeholders else "sidecar-redacted-ok"
            self._send_sse(make_sse_body(reply, prompt_tokens=42, completion_tokens=16))
            return

        if path.startswith("/backup/"):
            with stats_lock:
                stats["backup_hits"] += 1
            self._send_sse(make_sse_body("failover-backup-ok", prompt_tokens=30, completion_tokens=14))
            return

        if path.startswith("/ok/"):
            with stats_lock:
                stats["ok_hits"] += 1
            self._send_sse(make_sse_body("smoke-stream-ok", prompt_tokens=20, completion_tokens=10))
            return

        self._send_json(404, {"error": "unknown_smoke_route"})


class LoopbackThreadingHTTPServer(ThreadingHTTPServer):
    """Skip HTTPServer.server_bind()'s socket.getfqdn() mDNS reverse lookup."""

    daemon_threads = True

    def server_bind(self):
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = host or "127.0.0.1"
        self.server_port = port


server = LoopbackThreadingHTTPServer(("127.0.0.1", 0), SmokeUpstreamHandler)


def _handle_term(signum, frame):
    threading.Thread(target=server.shutdown, daemon=True).start()


signal.signal(signal.SIGTERM, _handle_term)
signal.signal(signal.SIGINT, _handle_term)

tmp_port = port_file + ".tmp"
with open(tmp_port, "w", encoding="utf-8") as fh:
    fh.write(str(server.server_address[1]) + "\n")
os.replace(tmp_port, port_file)

try:
    server.serve_forever(poll_interval=0.1)
finally:
    server.server_close()
PY

python3 "$MOCK_UPSTREAM_PY" "$MOCK_UPSTREAM_PORT_FILE" >"$MOCK_UPSTREAM_LOG" 2>&1 &
MOCK_UPSTREAM_PID=$!

MOCK_PORT=""
for _ in $(seq 1 100); do
  if ! kill -0 "$MOCK_UPSTREAM_PID" 2>/dev/null; then
    echo "ERROR: 本地回环仿真上游启动失败" >&2
    cat "$MOCK_UPSTREAM_LOG" >&2 || true
    exit 1
  fi
  if [[ -s "$MOCK_UPSTREAM_PORT_FILE" ]]; then
    MOCK_PORT="$(tr -d '[:space:]' < "$MOCK_UPSTREAM_PORT_FILE")"
    break
  fi
  sleep 0.05
done

if [[ -z "$MOCK_PORT" ]]; then
  echo "ERROR: 等待本地回环仿真上游端口就绪超时" >&2
  exit 1
fi

GW_PORT="$(python3 - <<'PY'
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.bind(("127.0.0.1", 0))
port = s.getsockname()[1]
s.close()
print(port)
PY
)"

# ---------------------------------------------------------------------------
# 2. 生成 100% Loopback-Only 沙盒 policy.yaml 并启动真实 lexweird
# ---------------------------------------------------------------------------
cat >"$POLICY_YAML" <<EOF
no_cross_tier_failover: true
audit_only: false
listen:
  host: "127.0.0.1"
  port: ${GW_PORT}
  workers: 2
upstreams:
  - id: "smoke_local_ok"
    host: "127.0.0.1"
    port: ${MOCK_PORT}
    tls: false
    base_path_prefix: "/ok/v1"
    protocol: openai_chat
    tool_mode: native
    trust_tier: local_private
    auth_mode: none
    weight: 100
    cooldown_sec: 30
  - id: "smoke_sidecar_primary"
    host: "127.0.0.1"
    port: ${MOCK_PORT}
    tls: false
    base_path_prefix: "/sidecar/v1"
    protocol: openai_chat
    tool_mode: native
    trust_tier: web_session_sidecar
    auth_mode: replace
    weight: 100
    cooldown_sec: 60
  - id: "smoke_paid_rate_limit"
    host: "127.0.0.1"
    port: ${MOCK_PORT}
    tls: false
    base_path_prefix: "/rl429/v1"
    protocol: openai_chat
    tool_mode: native
    trust_tier: personal_paid
    auth_mode: replace
    weight: 100
    cooldown_sec: 45
  - id: "smoke_paid_backup"
    host: "127.0.0.1"
    port: ${MOCK_PORT}
    tls: false
    base_path_prefix: "/backup/v1"
    protocol: openai_chat
    tool_mode: native
    trust_tier: personal_paid
    auth_mode: replace
    weight: 80
    cooldown_sec: 45
routes:
  - agent: zcode
    default_upstream: "smoke_sidecar_primary"
    allowed_tiers: [local_private, enterprise_zdr, personal_paid, web_session_sidecar]
    confidential_min_tier: enterprise_zdr
  - agent: claude
    default_upstream: "smoke_local_ok"
    allowed_tiers: [local_private, enterprise_zdr]
    confidential_min_tier: enterprise_zdr
  - agent: codex
    default_upstream: "smoke_paid_rate_limit"
    allowed_tiers: [personal_paid]
    confidential_min_tier: enterprise_zdr
  - agent: default
    default_upstream: "smoke_local_ok"
    allowed_tiers: [local_private, enterprise_zdr, personal_paid, web_session_sidecar]
    confidential_min_tier: enterprise_zdr
EOF
chmod 600 "$POLICY_YAML"

"$LEXWEIRD_BIN" \
  -c "$POLICY_YAML" \
  --port "$GW_PORT" \
  --control-sock "$CTL_SOCK" \
  --control-db "$CTL_DB" \
  --token-file "$CTL_TOKEN" \
  --policy-snapshot "$POLICY_YAML" \
  >"$LEXWEIRD_LOG" 2>&1 &
LEXWEIRD_PID=$!

# 等待 lexweird HTTP 网关与 UDS 控制面就绪
READY_OK=0
for _ in $(seq 1 200); do
  if ! kill -0 "$LEXWEIRD_PID" 2>/dev/null; then
    echo "ERROR: lexweird 在就绪前异常退出，日志如下：" >&2
    cat "$LEXWEIRD_LOG" >&2 || true
    exit 1
  fi
  if [[ -S "$CTL_SOCK" && -s "$CTL_TOKEN" ]]; then
    if python3 - "$GW_PORT" "$CTL_SOCK" "$CTL_TOKEN" <<'PY'
import http.client
import json
import socket
import sys

gw_port = int(sys.argv[1])
sock_path = sys.argv[2]
tok_path = sys.argv[3]

try:
    conn = http.client.HTTPConnection("127.0.0.1", gw_port, timeout=1.0)
    conn.request("GET", "/healthz", headers={"Host": f"127.0.0.1:{gw_port}"})
    resp = conn.getresponse()
    _ = resp.read()
    conn.close()
    if resp.status != 200:
        sys.exit(1)

    with open(tok_path, "r", encoding="utf-8") as fh:
        tok = fh.read().strip()
    if not tok:
        sys.exit(1)

    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(1.0)
    s.connect(sock_path)
    req = json.dumps({"op": "status_query", "token": tok, "include_upstreams": True, "include_routes": True}) + "\n"
    s.sendall(req.encode("utf-8"))
    data = b""
    while b"\n" not in data:
        chunk = s.recv(4096)
        if not chunk:
            break
        data += chunk
    s.close()
    parsed = json.loads(data.decode("utf-8"))
    sys.exit(0 if parsed.get("ok") is True else 1)
except Exception:
    sys.exit(1)
PY
    then
      READY_OK=1
      break
    fi
  fi
  sleep 0.05
done

if [[ "$READY_OK" -ne 1 ]]; then
  echo "ERROR: 等待 lexweird 网关 (127.0.0.1:${GW_PORT}) 与 UDS (${CTL_SOCK}) 就绪超时" >&2
  cat "$LEXWEIRD_LOG" >&2 || true
  exit 1
fi

echo "[smoke_playground] 沙盒已就绪: gateway=http://127.0.0.1:${GW_PORT} mock_upstream=http://127.0.0.1:${MOCK_PORT} uds=${CTL_SOCK}"

# ---------------------------------------------------------------------------
# 3. 预灌 5 类标准真流量、生成并正反验签 HMAC-SHA256 审计链、扫描零明文落盘
# ---------------------------------------------------------------------------
python3 - \
  "$GW_PORT" \
  "$MOCK_PORT" \
  "$CTL_SOCK" \
  "$CTL_TOKEN" \
  "$CTL_DB" \
  "$AUDIT_KEY" \
  "$AUDIT_JSONL" \
  "$AUDIT_TAMPERED_JSONL" \
  "$POLICY_YAML" \
  "$LEXWEIRD_LOG" \
  "$LEXWEIR_BIN" <<'PY'
from __future__ import annotations

import hashlib
import hmac
import http.client
import json
import os
import re
import secrets
import socket
import subprocess
import sys
import time
from pathlib import Path
from typing import Optional

(
    gw_port_s,
    mock_port_s,
    ctl_sock,
    ctl_token_path,
    ctl_db_dir,
    audit_key_path,
    audit_jsonl_path,
    audit_tampered_path,
    policy_yaml_path,
    lexweird_log_path,
    lexweir_bin,
) = sys.argv[1:12]

gw_port = int(gw_port_s)
mock_port = int(mock_port_s)
canary = os.environ["SMOKE_CANARY_SECRET"]
assert canary and len(canary) >= 24, "SMOKE_CANARY_SECRET missing"

with open(ctl_token_path, "r", encoding="utf-8") as fh:
    ctl_token = fh.read().strip()
assert ctl_token, "ctl.token is empty"


def uds_call(payload: dict) -> dict:
    wire = dict(payload)
    wire["token"] = ctl_token
    raw = (json.dumps(wire, separators=(",", ":")) + "\n").encode("utf-8")
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(3.0)
    s.connect(ctl_sock)
    s.sendall(raw)
    buf = b""
    while b"\n" not in buf:
        chunk = s.recv(65536)
        if not chunk:
            break
        buf += chunk
    s.close()
    line = buf.split(b"\n", 1)[0]
    text = line.decode("utf-8")
    if canary in text:
        raise AssertionError(f"安全违规：UDS IPC 响应包含明文金丝雀密钥 (op={payload.get('op')})")
    return json.loads(text)


def http_req(
    port: int,
    method: str,
    target: str,
    body: Optional[dict] = None,
    headers: Optional[dict] = None,
):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5.0)
    hdrs = {"Host": f"127.0.0.1:{port}", "Connection": "close"}
    if headers:
        hdrs.update(headers)
    payload = None
    if body is not None:
        payload = json.dumps(body, separators=(",", ":")).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/json")
        hdrs["Content-Length"] = str(len(payload))
    conn.request(method, target, body=payload, headers=hdrs)
    resp = conn.getresponse()
    raw = resp.read().decode("utf-8", errors="replace")
    status = resp.status
    conn.close()
    return status, raw


# --- 流量 1：正常流式聊天请求 -> HTTP 200 SSE ---
s1, b1 = http_req(
    gw_port,
    "POST",
    "/agent/default/v1/chat/completions",
    body={
        "model": "smoke-model",
        "stream": True,
        "messages": [{"role": "user", "content": "hello lexweir smoke playground"}],
    },
)
if s1 != 200 or "data:" not in b1 or "[DONE]" not in b1:
    raise AssertionError(f"[流量1失败] 预期 HTTP 200 SSE，实际 status={s1} body={b1[:240]!r}")
print("[smoke_playground] [1/5] 正常流式聊天请求验证通过 (HTTP 200 SSE)")

# --- 流量 2：携带金丝雀假密钥请求 -> HTTP 200 + 脱敏 + 控制面零明文槽位记录 ---
cred_put = uds_call({
    "op": "put_credential",
    "id": "smoke_sidecar_primary",
    "kind": "api_key",
    "secret": canary,
})
if not cred_put.get("ok"):
    raise AssertionError(f"[流量2失败] put_credential 失败: {cred_put}")
masked_preview = (cred_put.get("credential") or {}).get("masked_preview", "")
if not masked_preview.startswith("****") or canary in masked_preview:
    raise AssertionError(f"[流量2失败] masked_preview 未脱敏: {masked_preview!r}")

cred_list = uds_call({"op": "list_credentials"})
if not cred_list.get("ok"):
    raise AssertionError(f"[流量2失败] list_credentials 失败: {cred_list}")
if not any(c.get("id") == "smoke_sidecar_primary" and c.get("masked_preview") == masked_preview
           for c in (cred_list.get("credentials") or [])):
    raise AssertionError(f"[流量2失败] list_credentials 未找到脱敏槽位: {cred_list}")

s2, b2 = http_req(
    gw_port,
    "POST",
    f"/agent/zcode/v1/chat/completions?api_key={canary}",
    headers={"Authorization": f"Bearer {canary}"},
    body={
        "model": "smoke-model",
        "stream": True,
        "messages": [{"role": "user", "content": f"deploy using token {canary}"}],
    },
)
if s2 != 200 or "data:" not in b2:
    raise AssertionError(f"[流量2失败] 金丝雀请求预期 HTTP 200 SSE，实际 status={s2} body={b2[:240]!r}")

_, stats_raw = http_req(mock_port, "GET", "/__smoke_stats")
up_stats = json.loads(stats_raw)
if up_stats.get("sidecar_hits", 0) < 1:
    raise AssertionError(f"[流量2失败] 仿真 sidecar 上游未收到请求: {up_stats}")
if up_stats.get("sidecar_saw_canary_auth"):
    raise AssertionError("[流量2失败] 网关未剥离客户端 Authorization 金丝雀认证头！")
print(
    f"[smoke_playground] [2/5] 金丝雀密钥请求验证通过 (HTTP 200, cred_slot={masked_preview}, "
    f"vault_placeholder={up_stats.get('sidecar_saw_vault_placeholder', False)})"
)

# --- 流量 3：高敏 `// @confidential` 注释命中 Tier 3 web_session_sidecar -> HTTP 400 ---
s3, b3 = http_req(
    gw_port,
    "POST",
    "/agent/zcode/v1/chat/completions",
    body={
        "model": "smoke-model",
        "stream": True,
        "messages": [{"role": "user", "content": "// @confidential\nconst secret_formula = 42;"}],
    },
)
if s3 != 400 or "confidential_blocked_on_web_sidecar" not in b3:
    raise AssertionError(
        f"[流量3失败] 预期 HTTP 400 confidential_blocked_on_web_sidecar，实际 status={s3} body={b3[:240]!r}"
    )
print("[smoke_playground] [3/5] 高敏 @confidential 阻断验证通过 (HTTP 400 confidential_blocked_on_web_sidecar)")

# --- 流量 4：模拟上游 429 触发连接池真实冷却计数 + 同级 Failover ---
s4a, b4a = http_req(
    gw_port,
    "POST",
    "/agent/codex/v1/chat/completions",
    body={
        "model": "smoke-model",
        "stream": True,
        "messages": [{"role": "user", "content": "trigger 429 cooldown"}],
    },
)
if s4a != 429:
    raise AssertionError(f"[流量4失败] 首次 codex 请求预期命中 429，实际 status={s4a} body={b4a[:240]!r}")

st_after_429 = uds_call({"op": "status_query", "include_upstreams": True, "include_routes": True})
if not st_after_429.get("ok"):
    raise AssertionError(f"[流量4失败] status_query 失败: {st_after_429}")
rl_up = next((u for u in (st_after_429.get("upstreams") or []) if u.get("id") == "smoke_paid_rate_limit"), None)
if not rl_up or not rl_up.get("in_cooldown") or int(rl_up.get("cooldown_remaining_ms", 0)) <= 0:
    raise AssertionError(f"[流量4失败] smoke_paid_rate_limit 未进入真实 429 冷却态: {rl_up}")

s4b, b4b = http_req(
    gw_port,
    "POST",
    "/agent/codex/v1/chat/completions",
    body={
        "model": "smoke-model",
        "stream": True,
        "messages": [{"role": "user", "content": "verify same-tier failover after 429"}],
    },
)
if s4b != 200 or "failover-backup-ok" not in b4b:
    raise AssertionError(f"[流量4失败] 冷却后同级 Failover 预期 200 failover-backup-ok，实际 status={s4b} body={b4b[:240]!r}")
print(
    f"[smoke_playground] [4/5] 上游 429 冷却与同级 Failover 验证通过 "
    f"(in_cooldown=true, remaining_ms={rl_up.get('cooldown_remaining_ms')}, failover=HTTP 200)"
)

# --- 校验控制面流量列表与零明文轨迹落库 ---
traffic_resp = uds_call({"op": "query_traffic_list", "limit": 50})
if not traffic_resp.get("ok"):
    raise AssertionError(f"query_traffic_list 失败: {traffic_resp}")
items = traffic_resp.get("items") or []
if len(items) < 5:
    raise AssertionError(f"控制面 cf_traffic_redacted 预期至少 5 条真实轨迹，实际仅 {len(items)} 条")

has_stripped_auth = any(
    "Authorization" in (it.get("stripped_headers") or []) and "[REDACTED]" in (it.get("forwarded_target") or "")
    for it in items
)
if not has_stripped_auth:
    raise AssertionError(f"控制面轨迹未记录 Authorization 剥离或 Query [REDACTED] 脱敏: {items}")

has_failover_trace = any(bool(it.get("failed_over")) and bool(it.get("same_tier_failover")) for it in items)
if not has_failover_trace:
    raise AssertionError(f"控制面轨迹未记录 429 同级 Failover 轨迹: {items}")

# --- 流量 5：生成真实 HMAC-SHA256 审计链 audit.jsonl + 第 3 行篡改 audit-tampered.jsonl + 真实 audit-verify ---
key_bytes = secrets.token_bytes(32)
key_hex = key_bytes.hex()
key_fd = os.open(audit_key_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
with os.fdopen(key_fd, "w", encoding="utf-8") as fh:
    fh.write(key_hex + "\n")
os.chmod(audit_key_path, 0o600)

tier_rank_map = {
    "local_private": 0,
    "enterprise_zdr": 1,
    "personal_paid": 2,
    "web_session_sidecar": 3,
}
safe_token_re = re.compile(r"[^a-zA-Z0-9_.-]+")


def clean_token(val: str, max_len: int, default_val: str = "") -> str:
    cleaned = safe_token_re.sub("_", (val or "").strip())[:max_len]
    return cleaned if cleaned else default_val


ordered_items = sorted(items, key=lambda x: int(x.get("seq", 0)))
prev_hmac = "0" * 64
audit_lines = []
audit_objs = []

for idx, it in enumerate(ordered_items, start=1):
    tier_label = str(it.get("trust_tier") or "personal_paid")
    if tier_label not in tier_rank_map:
        tier_label = "personal_paid"
    tier_rank = tier_rank_map[tier_label]
    allowed = bool(it.get("allowed", False))
    http_status = int(it.get("http_status") or it.get("reject_http_status") or 200)
    reject_code = str(it.get("reject_code") or "")
    reason_code = clean_token(
        reject_code if reject_code else ("failover_429" if it.get("failed_over") else "ok"),
        95,
        "ok",
    )
    agent = clean_token(str(it.get("agent") or "default"), 31, "default")
    upstream_id = clean_token(str(it.get("upstream_id") or ""), 127, "")
    req_digest_seed = f"seq={it.get('seq')}|agent={agent}|status={http_status}|reason={reason_code}|up={upstream_id}"
    req_sha = hashlib.sha256(req_digest_seed.encode("utf-8")).hexdigest()
    secrets_cnt = 1 if ("Authorization" in (it.get("stripped_headers") or [])) else 0

    canonical_obj = {
        "agent": agent,
        "chain_seq": idx,
        "decision": "allow" if allowed else "block",
        "gateway_overhead_us": max(0, int(it.get("gateway_overhead_us", 0))),
        "http_status": max(0, http_status),
        "policy_rev": max(1, int(it.get("policy_rev", 1))),
        "reason_code": reason_code,
        "request_sha256_hex": req_sha,
        "routed_tier": tier_rank,
        "routed_tier_label": tier_label,
        "schema_version": 1,
        "secrets_vaulted_count": secrets_cnt,
        "timestamp_unix_ms": max(1, int(it.get("timestamp_unix_ms", int(time.time() * 1000)))),
        "tokens_saved_estimate": 0,
        "upstream_id": upstream_id,
    }
    canonical_json = json.dumps(canonical_obj, separators=(",", ":"), sort_keys=True, ensure_ascii=True)
    entry_hmac = hmac.new(key_bytes, (prev_hmac + canonical_json).encode("utf-8"), hashlib.sha256).hexdigest()

    full_obj = dict(canonical_obj)
    full_obj["entry_hmac_hex"] = entry_hmac
    full_obj["prev_hmac_hex"] = prev_hmac
    line = json.dumps(full_obj, separators=(",", ":"), sort_keys=True, ensure_ascii=True)
    audit_lines.append(line)
    audit_objs.append(full_obj)
    prev_hmac = entry_hmac

assert len(audit_lines) >= 3, f"audit.jsonl 至少需要 3 行以构造第 3 行篡改样本，实际 {len(audit_lines)}"

with os.fdopen(os.open(audit_jsonl_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600), "w", encoding="utf-8") as fh:
    fh.write("\n".join(audit_lines) + "\n")
os.chmod(audit_jsonl_path, 0o600)

# 精确篡改第 3 行（1-based line 3）并保留旧 HMAC，验证真实密码学链断裂检测
tampered_lines = list(audit_lines)
line3_obj = dict(audit_objs[2])
line3_obj["http_status"] = int(line3_obj["http_status"]) + 1
tampered_lines[2] = json.dumps(line3_obj, separators=(",", ":"), sort_keys=True, ensure_ascii=True)

with os.fdopen(os.open(audit_tampered_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600), "w", encoding="utf-8") as fh:
    fh.write("\n".join(tampered_lines) + "\n")
os.chmod(audit_tampered_path, 0o600)

v_ok = subprocess.run(
    [lexweir_bin, "audit-verify", "--key-file", audit_key_path, "--json", audit_jsonl_path],
    capture_output=True,
    text=True,
    stdin=subprocess.DEVNULL,
)
if v_ok.returncode != 0:
    raise AssertionError(
        f"[流量5失败] 合法 audit.jsonl 验签预期退出码 0，实际 {v_ok.returncode} stdout={v_ok.stdout} stderr={v_ok.stderr}"
    )
v_ok_json = json.loads(v_ok.stdout)
if not v_ok_json.get("chain_intact"):
    raise AssertionError(f"[流量5失败] 合法 audit.jsonl chain_intact 不为 true: {v_ok_json}")

v_bad = subprocess.run(
    [lexweir_bin, "audit-verify", "--key-file", audit_key_path, "--json", audit_tampered_path],
    capture_output=True,
    text=True,
    stdin=subprocess.DEVNULL,
)
if v_bad.returncode != 1:
    raise AssertionError(
        f"[流量5失败] 第 3 行被篡改的 audit-tampered.jsonl 验签预期退出码 1，实际 {v_bad.returncode} "
        f"stdout={v_bad.stdout} stderr={v_bad.stderr}"
    )
v_bad_json = json.loads(v_bad.stdout)
if v_bad_json.get("chain_intact") is not False or int(v_bad_json.get("broken_line_number", 0)) != 3:
    raise AssertionError(f"[流量5失败] 篡改验签未精准定位第 3 行断裂: {v_bad_json}")
print(
    f"[smoke_playground] [5/5] HMAC-SHA256 审计链正反验签通过 "
    f"(valid_records={len(audit_lines)} rc=0; tampered_line=3 rc=1)"
)

# --- 机械扫描沙盒持久化目录与文件：断言零明文金丝雀残留 ---
canary_bytes = canary.encode("utf-8")
scan_targets: list[Path] = []
db_root = Path(ctl_db_dir)
if not db_root.is_dir():
    raise AssertionError(f"零明文扫描失败闭锁：RocksDB 持久化目录不存在 ({db_root})")

db_files = sorted(p for p in db_root.rglob("*") if p.is_file())
if len(db_files) < 1:
    raise AssertionError(f"零明文扫描失败闭锁：RocksDB 目录 ({db_root}) 内未扫描到任何文件，拒绝假绿")
scan_targets.extend(db_files)

for extra in (audit_jsonl_path, audit_tampered_path, policy_yaml_path, lexweird_log_path):
    ep = Path(extra)
    if ep.is_file():
        scan_targets.append(ep)

leaked_paths = []
for fpath in scan_targets:
    try:
        data = fpath.read_bytes()
    except OSError:
        continue
    if canary_bytes in data:
        leaked_paths.append(str(fpath))

if leaked_paths:
    raise AssertionError(
        "SECURITY FAILURE: 沙盒持久化目录检测到明文金丝雀密钥残留，命中文件: "
        + ", ".join(leaked_paths)
    )

print(
    f"[smoke_playground] 零明文持久化扫描通过 (已逐字节扫描 {len(scan_targets)} 个 RocksDB/审计/日志文件，0 处明文残留)"
)
PY

# ---------------------------------------------------------------------------
# 4. Studio --require-live-uds 真 UDS 校验（无头或交互窗口）
# ---------------------------------------------------------------------------
if [[ "$HEADLESS_CHECK" -eq 1 ]]; then
  if [[ "$SKIP_STUDIO_LAUNCH" -eq 0 ]]; then
    STUDIO_OUT_FILE="${SANDBOX_DIR}/studio_headless.out"
    set +e
    env \
      -u LEXWEIR_CONTROL_SOCK \
      -u LEXWEIR_CONTROL_TOKEN_FILE \
      -u LEXWEIR_CONTROL_TOKEN \
      QT_QPA_PLATFORM=offscreen \
      QT_QUICK_BACKEND=software \
      "$STUDIO_BIN" \
      --socket "$CTL_SOCK" \
      --require-live-uds \
      --exit-after-load \
      >"$STUDIO_OUT_FILE" 2>&1
    STUDIO_RC=$?
    set -e
    cat "$STUDIO_OUT_FILE"
    if [[ "$STUDIO_RC" -ne 0 ]]; then
      echo "ERROR: lexweir-studio --require-live-uds 无头校验失败 (exit=${STUDIO_RC})" >&2
      exit "$STUDIO_RC"
    fi
    if ! grep -Fq "STUDIO_LIVE_CHECK_OK=1" "$STUDIO_OUT_FILE"; then
      echo "ERROR: lexweir-studio 无头校验缺少 STUDIO_LIVE_CHECK_OK=1 输出" >&2
      exit 1
    fi
    if grep -Fq "MOCK · DEMO" "$STUDIO_OUT_FILE"; then
      echo "ERROR: lexweir-studio --require-live-uds 意外出现 MOCK · DEMO 状态" >&2
      exit 1
    fi
    echo "[smoke_playground] Studio Offscreen --require-live-uds 真连接校验通过"
  else
    echo "[smoke_playground] 已按 --skip-studio-launch 跳过 Qt GUI 启动（已完成完整真实 UDS + RocksDB + 5 类流量 + 审计正反验签）"
  fi
  echo "SMOKE_PLAYGROUND_OK=1"
  exit 0
fi

# 交互验收模式：启动已预灌真热数据的 LexWeir Studio 桌面端（强制 --require-live-uds）
echo "========================================================================"
echo " LexWeir 一键真流量验收沙盒已就绪（关闭 Studio 窗口后自动清理后台进程）"
echo "  - 网关地址:          http://127.0.0.1:${GW_PORT}"
echo "  - 控制面 UDS:        ${CTL_SOCK}"
echo "  - RocksDB 4-CF:      ${CTL_DB}"
echo "  - 合法审计链:        ${AUDIT_JSONL}"
echo "  - 第 3 行篡改样本:   ${AUDIT_TAMPERED_JSONL}"
echo "  - 审计验签命令:      ${LEXWEIR_BIN} audit-verify --key-file ${AUDIT_KEY} ${AUDIT_JSONL}"
echo "========================================================================"

env \
  -u LEXWEIR_CONTROL_SOCK \
  -u LEXWEIR_CONTROL_TOKEN_FILE \
  -u LEXWEIR_CONTROL_TOKEN \
  "$STUDIO_BIN" \
  --socket "$CTL_SOCK" \
  --require-live-uds
