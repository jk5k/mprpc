#!/usr/bin/env python3
"""最小 Alertmanager webhook 接收器：把收到的告警打印到终端。

用法：
    python3 alert-webhook.py
然后在 Alertmanager 里配置 webhook_configs url 指向 http://<宿主IP>:9095/
"""

import json
from http.server import BaseHTTPRequestHandler, HTTPServer


class Handler(BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        raw = self.rfile.read(length).decode("utf-8", "replace")
        try:
            payload = json.loads(raw)
            for alert in payload.get("alerts", []):
                status = alert.get("status", "?").upper()
                name = alert.get("labels", {}).get("alertname", "?")
                summary = alert.get("annotations", {}).get("summary", "")
                print(f"[{status}] {name}  {summary}", flush=True)
        except Exception:
            print(raw[:500], flush=True)
        self.send_response(200)
        self.end_headers()

    def log_message(self, *args):
        # 不打印访问日志，只保留告警内容
        pass


if __name__ == "__main__":
    print("webhook listening on 0.0.0.0:9095", flush=True)
    HTTPServer(("0.0.0.0", 9095), Handler).serve_forever()
