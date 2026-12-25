#!/usr/bin/env python3
"""Local deterministic mock Gemini Web Sidecar (127.0.0.1:4982) for instant E2E verification.

Simulates a plain-text web2api sidecar (no native OpenAI `tools` support):
- Verifies that LexWeir stripped downstream `Authorization` headers and top-level `tools`.
- Reads the randomized `<lexw_call_xxxx>` nonce tag injected by LexWeir's PromptToolShim.
- Streams back mixed C++ template prose (`std::vector<std::pair<int, std::string>>`) +
  an XML tool call split mid-tag across two SSE chunks so you can watch LexWeir convert
  it live into structured `tool_calls` (for ZCode) or `tool_use` (for Claude Code)!
"""

from __future__ import annotations

import json
import re
import sys
import time
from http.server import BaseHTTPRequestHandler, HTTPServer


class MockGeminiWebHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args) -> None:
        sys.stderr.write(f"[mock-gemini-web :4982] {fmt % args}\n")

    def do_POST(self) -> None:
        length = int(self.headers.get("Content-Length", "0"))
        raw_body = self.rfile.read(length).decode("utf-8", errors="replace")
        doc = json.loads(raw_body) if raw_body else {}

        auth_leaked = "Authorization" in self.headers or "x-api-key" in self.headers
        tools_leaked = "tools" in doc

        m = re.search(r"<lexw_call_([0-9a-f]{4})>", raw_body)
        nonce = m.group(1) if m else "0000"

        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()

        chunks = [
            f"Checking C++20 std::vector<std::pair<int, std::string>> (auth_stripped={not auth_leaked}, tools_stripped={not tools_leaked}):\n<lexw_ca",
            f'll_{nonce}>{{"name":"read_file","arguments":{{"path":"AGENTS.md"}}}}</lexw_call_{nonce}>',
        ]
        for piece in chunks:
            ev = {
                "id": "chatcmpl-gemini-web-demo",
                "object": "chat.completion.chunk",
                "model": "gemini-2.5-pro-web",
                "choices": [{"index": 0, "delta": {"content": piece}, "finish_reason": None}],
            }
            self.wfile.write(f"data: {json.dumps(ev)}\n\n".encode("utf-8"))
            self.wfile.flush()
            time.sleep(0.02)

        end_ev = {
            "id": "chatcmpl-gemini-web-demo",
            "object": "chat.completion.chunk",
            "model": "gemini-2.5-pro-web",
            "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
        }
        self.wfile.write(f"data: {json.dumps(end_ev)}\n\ndata: [DONE]\n\n".encode("utf-8"))
        self.wfile.flush()


def main() -> None:
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 4982
    srv = HTTPServer(("127.0.0.1", port), MockGeminiWebHandler)
    sys.stderr.write(f"[mock-gemini-web] listening on 127.0.0.1:{port}\n")
    srv.serve_forever()


if __name__ == "__main__":
    main()
