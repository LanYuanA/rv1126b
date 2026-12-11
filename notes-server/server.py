#!/usr/bin/env python3
"""
RV1126B 双摄开发指南 · 轻量静态托管 + 跨电脑段落笔记服务端（纯 Python 3 标准库 + SQLite）

环境变量：
  NOTES_PORT   监听端口（默认 8080）
  NOTES_HOST   监听地址（默认 0.0.0.0）
  SITE_DIR     静态站点目录（默认 ./site）
  DATA_DIR     SQLite 数据目录（默认 ./data）
  WRITE_TOKEN  写权限口令（必填，用于 POST/PUT/DELETE 鉴权）
"""

from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlparse
import datetime
import hmac
import json
import os
import sqlite3
import threading

HOST = os.environ.get("NOTES_HOST", "0.0.0.0")
PORT = int(os.environ.get("NOTES_PORT", "18889"))
BASE_DIR = os.path.dirname(os.path.abspath(__file__))
SITE_DIR = os.path.abspath(os.environ.get("SITE_DIR", os.path.join(BASE_DIR, "site")))
DATA_DIR = os.path.abspath(os.environ.get("DATA_DIR", os.path.join(BASE_DIR, "data")))
DB_PATH = os.path.join(DATA_DIR, "notes.db")
WRITE_TOKEN = os.environ.get("WRITE_TOKEN", "").strip()

DB_LOCK = threading.Lock()


def init_db() -> None:
    os.makedirs(DATA_DIR, exist_ok=True)
    with sqlite3.connect(DB_PATH) as conn:
        conn.execute(
            """
            CREATE TABLE IF NOT EXISTS notes (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                page TEXT NOT NULL,
                anchor TEXT NOT NULL,
                quote TEXT DEFAULT '',
                content TEXT NOT NULL,
                created_at TEXT NOT NULL,
                updated_at TEXT NOT NULL
            )
            """
        )
        conn.execute("CREATE INDEX IF NOT EXISTS idx_notes_page ON notes(page)")
        conn.commit()


def now_iso() -> str:
    tz = datetime.timezone(datetime.timedelta(hours=8))
    return datetime.datetime.now(tz).strftime("%Y-%m-%d %H:%M:%S")


def row_to_dict(row) -> dict:
    return {
        "id": row[0],
        "page": row[1],
        "anchor": row[2],
        "quote": row[3],
        "content": row[4],
        "created_at": row[5],
        "updated_at": row[6],
    }


class TutorialNotesHandler(SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=SITE_DIR, **kwargs)

    def end_headers(self):
        # 静态页使用 no-cache，保证推送更新后浏览器按 F5 立即生效
        path = urlparse(self.path).path
        if not path.startswith("/api/") and (
            path.endswith((".html", ".css", ".js")) or path == "/"
        ):
            self.send_header("Cache-Control", "no-cache")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type, X-Notes-Token")
        super().end_headers()

    def send_json(self, code: int, payload: dict) -> None:
        raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def read_json_body(self) -> dict | None:
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            return None
        if length <= 0 or length > 1024 * 256:
            return None
        raw = self.rfile.read(length)
        try:
            return json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            return None

    def check_write_auth(self) -> bool:
        if not WRITE_TOKEN:
            return False
        provided = self.headers.get("X-Notes-Token", "").strip()
        return hmac.compare_digest(provided, WRITE_TOKEN)

    def do_OPTIONS(self):
        self.send_response(204)
        self.end_headers()

    def do_GET(self):
        parsed = urlparse(self.path)
        if parsed.path == "/api/health":
            self.send_json(200, {"ok": True, "mode": "cloud"})
            return

        if parsed.path == "/api/notes":
            qs = parse_qs(parsed.query)
            page = qs.get("page", [""])[0].strip()
            with DB_LOCK, sqlite3.connect(DB_PATH) as conn:
                if page:
                    rows = conn.execute(
                        "SELECT id, page, anchor, quote, content, created_at, updated_at "
                        "FROM notes WHERE page = ? ORDER BY id ASC",
                        (page,),
                    ).fetchall()
                else:
                    rows = conn.execute(
                        "SELECT id, page, anchor, quote, content, created_at, updated_at "
                        "FROM notes ORDER BY id DESC LIMIT 200"
                    ).fetchall()
            self.send_json(200, {"ok": True, "notes": [row_to_dict(r) for r in rows]})
            return

        # 其余路径全部走静态文件托管
        super().do_GET()

    def do_POST(self):
        parsed = urlparse(self.path)
        if parsed.path == "/api/auth/verify":
            if self.check_write_auth():
                self.send_json(200, {"ok": True})
            else:
                self.send_json(401, {"ok": False, "error": "口令错误"})
            return

        if parsed.path == "/api/notes":
            if not self.check_write_auth():
                self.send_json(401, {"ok": False, "error": "未解锁写权限或口令错误"})
                return
            body = self.read_json_body()
            if not body:
                self.send_json(400, {"ok": False, "error": "无效 JSON 请求体"})
                return
            page = str(body.get("page", "")).strip()
            anchor = str(body.get("anchor", "")).strip()
            quote = str(body.get("quote", "")).strip()[:200]
            content = str(body.get("content", "")).strip()
            if not page or not anchor or not content:
                self.send_json(400, {"ok": False, "error": "page/anchor/content 不能为空"})
                return
            ts = now_iso()
            with DB_LOCK, sqlite3.connect(DB_PATH) as conn:
                cur = conn.execute(
                    "INSERT INTO notes (page, anchor, quote, content, created_at, updated_at) "
                    "VALUES (?, ?, ?, ?, ?, ?)",
                    (page, anchor, quote, content, ts, ts),
                )
                note_id = cur.lastrowid
                conn.commit()
                row = conn.execute(
                    "SELECT id, page, anchor, quote, content, created_at, updated_at "
                    "FROM notes WHERE id = ?",
                    (note_id,),
                ).fetchone()
            self.send_json(201, {"ok": True, "note": row_to_dict(row)})
            return

        self.send_json(404, {"ok": False, "error": "not found"})

    def do_PUT(self):
        parsed = urlparse(self.path)
        if parsed.path.startswith("/api/notes/"):
            if not self.check_write_auth():
                self.send_json(401, {"ok": False, "error": "未解锁写权限或口令错误"})
                return
            try:
                note_id = int(parsed.path.rsplit("/", 1)[-1])
            except ValueError:
                self.send_json(400, {"ok": False, "error": "无效笔记 ID"})
                return
            body = self.read_json_body()
            if not body or not str(body.get("content", "")).strip():
                self.send_json(400, {"ok": False, "error": "笔记内容不能为空"})
                return
            content = str(body["content"]).strip()
            ts = now_iso()
            with DB_LOCK, sqlite3.connect(DB_PATH) as conn:
                cur = conn.execute(
                    "UPDATE notes SET content = ?, updated_at = ? WHERE id = ?",
                    (content, ts, note_id),
                )
                conn.commit()
                if cur.rowcount == 0:
                    self.send_json(404, {"ok": False, "error": "笔记不存在"})
                    return
                row = conn.execute(
                    "SELECT id, page, anchor, quote, content, created_at, updated_at "
                    "FROM notes WHERE id = ?",
                    (note_id,),
                ).fetchone()
            self.send_json(200, {"ok": True, "note": row_to_dict(row)})
            return

        self.send_json(404, {"ok": False, "error": "not found"})

    def do_DELETE(self):
        parsed = urlparse(self.path)
        if parsed.path.startswith("/api/notes/"):
            if not self.check_write_auth():
                self.send_json(401, {"ok": False, "error": "未解锁写权限或口令错误"})
                return
            try:
                note_id = int(parsed.path.rsplit("/", 1)[-1])
            except ValueError:
                self.send_json(400, {"ok": False, "error": "无效笔记 ID"})
                return
            with DB_LOCK, sqlite3.connect(DB_PATH) as conn:
                cur = conn.execute("DELETE FROM notes WHERE id = ?", (note_id,))
                conn.commit()
                if cur.rowcount == 0:
                    self.send_json(404, {"ok": False, "error": "笔记不存在"})
                    return
            self.send_json(200, {"ok": True, "deleted": note_id})
            return

        self.send_json(404, {"ok": False, "error": "not found"})


def main():
    init_db()
    server = ThreadingHTTPServer((HOST, PORT), TutorialNotesHandler)
    print(f"[notes-server] serving {SITE_DIR} + SQLite {DB_PATH} on http://{HOST}:{PORT}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
