"""Real HTTP integration tests; uses only Python's standard library.
Starts an isolated server and stores test data in a temporary directory.
"""
import argparse
import concurrent.futures
from contextlib import closing
import hashlib
import http.client
import json
import os
from pathlib import Path
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest

ARGS = None

class Client:
    def __init__(self, port):
        self.port = port
        self.cookie = ""
    def request(self, method, path, data=None, raw=None, headers=None):
        h = dict(headers or {})
        if self.cookie:
            h["Cookie"] = self.cookie
        if data is not None:
            raw = json.dumps(data, ensure_ascii=False).encode("utf-8")
            h["Content-Type"] = "application/json"
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        conn.request(method, path, body=raw, headers=h)
        response = conn.getresponse()
        payload = response.read()
        response_headers = dict(response.getheaders())
        if response.getheader("Set-Cookie"):
            self.cookie = response.getheader("Set-Cookie").split(";")[0]
        status = response.status
        conn.close()
        if response_headers.get("Content-Type", "").startswith("application/json") and payload:
            payload = json.loads(payload)
        return status, payload, response_headers

class FileDockTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp_parent = ARGS.exe.parent.parent / "test-runs"
        cls.temp_parent.mkdir(exist_ok=True)
        cls.temp = tempfile.TemporaryDirectory(prefix="filedock-tests-", dir=cls.temp_parent)
        cls.data = Path(cls.temp.name) / "data"
        cls.server = None
        cls.log = None
        cls.addClassCleanup(cls.temp.cleanup)
        cls.addClassCleanup(cls.stop)
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            cls.port = probe.getsockname()[1]
        cls.server = None
        cls.start()
        cls.alice, cls.bob = Client(cls.port), Client(cls.port)
        for client, name in [(cls.alice, "alice"), (cls.bob, "bob")]:
            status, data, _ = client.request("POST", "/api/register", {"username": name, "password": "test-password-123"})
            if status != 201:
                raise RuntimeError("Account setup failed: " + repr((status, data)))
    @classmethod
    def start(cls):
        cls.log = open(Path(cls.temp.name) / "server.log", "ab")
        options = {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == "nt" else {}
        cls.server = subprocess.Popen([str(ARGS.exe), "--port", str(cls.port), "--data", str(cls.data), "--web", str(ARGS.web)], stdout=cls.log, stderr=cls.log, **options)
        last_error = None
        for _ in range(80):
            if cls.server.poll() is not None:
                cls.log.close()
                raise RuntimeError((Path(cls.temp.name) / "server.log").read_text(errors="replace"))
            try:
                if Client(cls.port).request("GET", "/api/health")[0] == 200:
                    return
            except (OSError, http.client.HTTPException) as error:
                last_error = error
            time.sleep(.1)
        cls.log.flush()
        log = (Path(cls.temp.name) / "server.log").read_text(errors="replace")
        raise RuntimeError("Server did not become ready; last client error=" + repr(last_error) + "; server log=" + log)
    @classmethod
    def stop(cls):
        if cls.server and cls.server.poll() is None:
            cls.server.terminate()
            cls.server.wait(timeout=15)
        if cls.log and not cls.log.closed:
            cls.log.close()
    def init(self, content, name="test-file.bin", client=None, expected_hash=None):
        client = client or self.alice
        status, meta, _ = client.request("POST", "/api/uploads", {"name": name, "size": len(content), "sha256": expected_hash or hashlib.sha256(content).hexdigest()})
        self.assertIn(status, (200, 201), meta)
        return meta
    def chunk(self, upload, data, offset=0, client=None, digest=None):
        return (client or self.alice).request("PUT", "/api/uploads/" + upload["id"], raw=data, headers={"Content-Type": "application/octet-stream", "Upload-Offset": str(offset), "X-Chunk-SHA256": digest or hashlib.sha256(data).hexdigest()})
    def complete(self, upload, client=None):
        return (client or self.alice).request("POST", "/api/uploads/" + upload["id"] + "/complete")
    def put_file(self, content=b"hello-filedock", name=None, client=None):
        name = name or "file-" + os.urandom(5).hex() + ".bin"
        upload = self.init(content, name, client)
        for pos in range(0, len(content), 1048576):
            status, data, _ = self.chunk(upload, content[pos:pos + 1048576], pos, client)
            self.assertEqual(status, 200, data)
        status, data, _ = self.complete(upload, client)
        self.assertIn(status, (200, 201), data)
        return data
    def test_01_authentication_and_session_invalidation(self):
        c = Client(self.port)
        self.assertEqual(c.request("GET", "/api/files")[0], 401)
        self.assertEqual(c.request("POST", "/api/login", {"username": "alice", "password": "wrong-password"})[0], 401)
        status, _, headers = c.request("POST", "/api/login", {"username": "alice", "password": "test-password-123"})
        self.assertEqual(status, 200)
        self.assertIn("HttpOnly", headers["Set-Cookie"])
        self.assertIn("SameSite=Strict", headers["Set-Cookie"])
        old_cookie = c.cookie
        self.assertEqual(c.request("POST", "/api/logout")[0], 200)
        c.cookie = old_cookie
        self.assertEqual(c.request("GET", "/api/me")[0], 401)
    def test_02_duplicate_registration(self):
        self.assertEqual(Client(self.port).request("POST", "/api/register", {"username": "alice", "password": "another-password"})[0], 409)
    def test_03_unicode_filename_and_download(self):
        content = "中文与 emoji \U0001f4da\n".encode("utf-8") * 200
        f = self.put_file(content, "实验报告 \U0001f4da.txt")
        status, result, headers = self.alice.request("GET", "/api/files/" + f["id"] + "/download")
        self.assertEqual((status, result), (200, content))
        self.assertEqual(headers["X-Content-SHA256"], hashlib.sha256(content).hexdigest())
        self.assertIn("filename*=UTF-8", headers["Content-Disposition"])
        self.assertIn("attachment", headers["Content-Disposition"])
    def test_04_resume_idempotency_and_wrong_offset(self):
        content = os.urandom(1048576 + 4096)
        u = self.init(content, "resume-" + os.urandom(4).hex())
        self.assertEqual(self.chunk(u, content[:1048576])[0], 200)
        status, replay, _ = self.chunk(u, content[:1048576])
        self.assertEqual(status, 200)
        self.assertTrue(replay["replayed"])
        self.assertEqual(self.chunk(u, b"x", 1)[0], 409)
        same = self.init(content, u["name"])
        self.assertEqual(same["id"], u["id"])
        self.assertEqual(same["offset"], 1048576)
        self.assertEqual(self.complete(u)[0], 409)
        self.assertEqual(self.chunk(u, content[1048576:], 1048576)[0], 200)
        self.assertEqual(self.complete(u)[0], 201)
        self.assertEqual(self.complete(u)[0], 200)
        self.assertEqual(self.alice.request("GET", "/api/files/" + u["id"] + "/download")[1], content)
    def test_05_chunk_corruption_does_not_advance_progress(self):
        u = self.init(b"valid")
        self.assertEqual(self.chunk(u, b"valid", digest="0" * 64)[0], 422)
        self.assertEqual(self.alice.request("GET", "/api/uploads/" + u["id"])[1]["offset"], 0)
        self.assertEqual(self.chunk(u, b"valid")[0], 200)
        self.assertEqual(self.complete(u)[0], 201)
    def test_06_whole_file_corruption_is_rejected(self):
        u = self.init(b"invalid", expected_hash=hashlib.sha256(b"expected").hexdigest())
        self.assertEqual(self.chunk(u, b"invalid")[0], 200)
        self.assertEqual(self.complete(u)[0], 422)
        self.assertEqual(self.alice.request("DELETE", "/api/uploads/" + u["id"])[0], 200)
    def test_07_cross_user_access_is_denied(self):
        f = self.put_file()
        for method, path, data in [
            ("GET", "/api/files/" + f["id"] + "/download", None),
            ("DELETE", "/api/files/" + f["id"], None),
            ("PATCH", "/api/files/" + f["id"], {"name": "stolen"}),
            ("POST", "/api/files/" + f["id"] + "/shares", {"hours": 1}),
            ("GET", "/api/uploads/" + f["id"], None),
        ]:
            self.assertEqual(self.bob.request(method, path, data)[0], 404)
        self.assertNotIn(f["id"], [x["id"] for x in self.bob.request("GET", "/api/files")[1]["files"]])
    def test_08_share_expiry_and_revocation(self):
        f = self.put_file(b"shared contents")
        _, share, _ = self.alice.request("POST", "/api/files/" + f["id"] + "/shares", {"hours": 1})
        token = share["url"].split("/")[-1]
        visitor = Client(self.port)
        self.assertEqual(visitor.request("GET", "/api/shared/" + token)[0], 200)
        self.assertEqual(visitor.request("GET", "/api/shared/" + token + "/download")[1], b"shared contents")
        self.assertEqual(self.bob.request("DELETE", "/api/shares/" + share["id"])[0], 404)
        self.assertEqual(self.alice.request("DELETE", "/api/shares/" + share["id"])[0], 200)
        self.assertEqual(visitor.request("GET", "/api/shared/" + token)[0], 404)
        _, share, _ = self.alice.request("POST", "/api/files/" + f["id"] + "/shares", {"hours": 1})
        with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
            db.execute("UPDATE shares SET expires_at=0 WHERE id=?", (share["id"],))
        self.assertEqual(visitor.request("GET", "/api/shared/" + share["url"].split("/")[-1])[0], 404)
    def test_09_range_and_head_download(self):
        f = self.put_file(b"0123456789")
        path = "/api/files/" + f["id"] + "/download"
        status, body, headers = self.alice.request("GET", path, headers={"Range": "bytes=2-5"})
        self.assertEqual((status, body), (206, b"2345"))
        self.assertEqual(headers["Content-Range"], "bytes 2-5/10")
        self.assertEqual(self.alice.request("GET", path, headers={"Range": "bytes=-3"})[1], b"789")
        self.assertEqual(self.alice.request("GET", path, headers={"Range": "bytes=99-"})[0], 416)
        status, body, headers = self.alice.request("HEAD", path)
        self.assertEqual((status, body, headers["Content-Length"]), (200, b"", "10"))
    def test_10_empty_file(self):
        f = self.put_file(b"")
        status, body, headers = self.alice.request("GET", "/api/files/" + f["id"] + "/download")
        self.assertEqual((status, body), (200, b""))
        self.assertEqual(headers["X-Content-SHA256"], hashlib.sha256(b"").hexdigest())
    def test_11_rename_search_and_delete_cascades_share(self):
        f = self.put_file(b"manage")
        name = "search-marker-" + os.urandom(5).hex() + ".txt"
        self.assertEqual(self.alice.request("PATCH", "/api/files/" + f["id"], {"name": name})[0], 200)
        found = self.alice.request("GET", "/api/files?q=" + name)[1]["files"]
        self.assertEqual([x["id"] for x in found], [f["id"]])
        _, share, _ = self.alice.request("POST", "/api/files/" + f["id"] + "/shares", {"hours": 24})
        self.assertEqual(self.alice.request("DELETE", "/api/files/" + f["id"])[0], 200)
        self.assertEqual(Client(self.port).request("GET", "/api/shared/" + share["url"].split("/")[-1])[0], 404)
        self.assertTrue((self.data / "blobs" / f["id"]).exists())
        self.assertIn(f["id"], [item["id"] for item in self.alice.request("GET", "/api/trash")[1]["files"]])
    def test_12_input_validation_and_quota(self):
        base = {"name": "safe", "size": 1, "sha256": "a" * 64}
        for key, bad in [("name", "../escape"), ("name", "bad\\name"), ("name", "bad\r\nname"), ("size", -1), ("size", True), ("sha256", "bad"), ("size", 536870913)]:
            data = {**base, key: bad}
            self.assertIn(self.alice.request("POST", "/api/uploads", data)[0], (400, 413))
        # Reserve an entire account quota without allocating large files on disk.
        uploads = []
        for n in range(4):
            status, u, _ = self.bob.request("POST", "/api/uploads", {**base, "name": "reservation-" + str(n), "size": 536870912})
            self.assertEqual(status, 201); uploads.append(u)
        self.assertEqual(self.bob.request("POST", "/api/uploads", {**base, "name": "quota-overflow"})[0], 409)
        for u in uploads:
            self.assertEqual(self.bob.request("DELETE", "/api/uploads/" + u["id"])[0], 200)
    def test_13_parallel_replayed_chunks(self):
        content = os.urandom(16384)
        u = self.init(content)
        with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
            results = list(pool.map(lambda _: self.chunk(u, content)[0], range(6)))
        self.assertEqual(results, [200] * 6)
        self.assertEqual(self.alice.request("GET", "/api/uploads/" + u["id"])[1]["offset"], len(content))
        self.assertEqual(self.complete(u)[0], 201)
    def test_14_restart_and_uncommitted_tail_recovery(self):
        data = b"first-partSECOND-PART"
        u = self.init(data, "restart.bin")
        self.assertEqual(self.chunk(u, data[:10])[0], 200)
        self.stop()
        with open(self.data / "uploads" / (u["id"] + ".part"), "ab") as f:
            f.write(b"uncommitted-tail")
        self.start()
        self.assertEqual(self.alice.request("GET", "/api/uploads/" + u["id"])[1]["offset"], 10)
        self.assertEqual(self.chunk(u, data[10:], 10)[0], 200)
        self.assertEqual(self.complete(u)[0], 201)
        self.assertEqual(self.alice.request("GET", "/api/files/" + u["id"] + "/download")[1], data)
    def test_15_finalize_rename_recovery(self):
        data = b"recovery-after-rename"
        u = self.init(data, "finalize-recovery.bin")
        self.assertEqual(self.chunk(u, data)[0], 200)
        self.stop()
        (self.data / "uploads" / (u["id"] + ".part")).rename(self.data / "blobs" / u["id"])
        self.start()
        self.assertEqual(self.complete(u)[0], 201)
    def test_16_http_origin_and_host_guards(self):
        self.assertEqual(self.alice.request("POST", "/api/uploads", {}, headers={"Origin": "https://example.com"})[0], 403)
        self.assertEqual(Client(self.port).request("GET", "/api/health", headers={"Host": "evil.invalid"})[0], 403)
        self.assertEqual(Client(self.port).request("GET", "/../data/filedock.sqlite3")[0], 401)
        _, _, headers = Client(self.port).request("GET", "/")
        self.assertEqual(headers["X-Content-Type-Options"], "nosniff")
        self.assertIn("frame-ancestors 'none'", headers["Content-Security-Policy"])
    def raw_request(self, body):
        with socket.create_connection(("127.0.0.1", self.port), timeout=10) as s:
            s.sendall(body)
            return s.recv(8192).split(b"\r\n", 1)[0]
    def test_17_ambiguous_http_framing_is_rejected(self):
        host = ("Host: 127.0.0.1:" + str(self.port) + "\r\n").encode()
        cases = [
            (b"Content-Length: 0\r\nContent-Length: 0\r\n", b"400"),
            (b"Content-Length: -1\r\n", b"400"),
            (b"Content-Length: \r\n", b"400"),
            (b"Transfer-Encoding: \r\n", b"501"),
            (b"Transfer-Encoding: chunked\r\n", b"501"),
            (b"Content-Length: 1048577\r\n", b"413"),
        ]
        for headers, expected in cases:
            result = self.raw_request(b"POST /api/login HTTP/1.1\r\n" + host + headers + b"\r\n")
            self.assertIn(expected, result)
        for request_line in [b"GE(T / HTTP/1.1\r\n", b"GET /\t HTTP/1.1\r\n"]:
            self.assertIn(b"400", self.raw_request(request_line + host + b"\r\n"))

    def test_18_json_validation(self):
        for raw in [b'{"username":"alice","username":"bob","password":"password"}', b'{"username":"alice","password":"\\ud800"}', b'{"size":1.5}', b'{"a":[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]}', b'{"username":"\xff"}']:
            self.assertEqual(Client(self.port).request("POST", "/api/login", raw=raw, headers={"Content-Type": "application/json"})[0], 400)
    def test_19_password_and_tokens_are_not_stored_in_plaintext(self):
        with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
            row = db.execute("SELECT salt,password_hash FROM users WHERE username='alice'").fetchone()
            self.assertEqual(row[1], hashlib.pbkdf2_hmac("sha256", b"test-password-123", row[0].encode(), 210000).hex())
            token = self.alice.cookie.split("=", 1)[1]
            self.assertIsNone(db.execute("SELECT 1 FROM sessions WHERE token_hash=?", (token,)).fetchone())
            self.assertIsNotNone(db.execute("SELECT 1 FROM sessions WHERE token_hash=?", (hashlib.sha256(token.encode()).hexdigest(),)).fetchone())
    def test_20_only_one_process_can_own_data_directory(self):
        result = subprocess.run([str(ARGS.exe), "--port", str(self.port + 1 if self.port < 65535 else self.port - 1), "--data", str(self.data), "--web", str(ARGS.web)], capture_output=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"already in use", result.stderr)

    def test_21_link_rotation_preserves_expiry_and_checks_owner(self):
        f = self.put_file(b"rotating-share")
        _, original, _ = self.alice.request("POST", "/api/files/" + f["id"] + "/shares", {"hours": 1})
        path = "/api/shares/" + original["id"] + "/rotate"
        self.assertEqual(self.bob.request("POST", path)[0], 404)
        self.assertEqual(Client(self.port).request("POST", path)[0], 401)
        status, renewed, _ = self.alice.request("POST", path)
        self.assertEqual(status, 200)
        self.assertEqual(renewed["expires_at"], original["expires_at"])
        visitor = Client(self.port)
        self.assertEqual(visitor.request("GET", "/api/shared/" + original["url"].split("/")[-1])[0], 404)
        self.assertEqual(visitor.request("GET", "/api/shared/" + renewed["url"].split("/")[-1] + "/download")[1], b"rotating-share")
        with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
            db.execute("UPDATE shares SET expires_at=0 WHERE id=?", (original["id"],))
        self.assertEqual(self.alice.request("POST", path)[0], 404)

    def test_22_browser_assets_and_service_identity(self):
        visitor = Client(self.port)
        status, health, _ = visitor.request("GET", "/api/health")
        self.assertEqual(status, 200)
        self.assertEqual(health["service"], "filedock")
        self.assertEqual(health["share_scope"], "local")
        self.assertFalse(health["setup_required"])
        self.assertTrue(health["trash_supported"])
        for path in ["/client.js", "/uploader.js", "/hash-worker.js"]:
            status, content, headers = visitor.request("GET", path)
            self.assertEqual(status, 200)
            self.assertTrue(content)
            self.assertIn("javascript", headers["Content-Type"])

    def test_23_registration_failure_does_not_leave_half_created_account(self):
        candidate = Client(self.port)
        with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
            db.execute("CREATE TRIGGER fail_http_session BEFORE INSERT ON sessions BEGIN SELECT RAISE(ABORT,'injected session failure'); END")
        try:
            status, _, headers = candidate.request("POST", "/api/register", {"username": "rollback_http_user", "password": "test-password-123"})
            self.assertEqual(status, 500)
            self.assertNotIn("Set-Cookie", headers)
            with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db:
                self.assertIsNone(db.execute("SELECT 1 FROM users WHERE username='rollback_http_user'").fetchone())
        finally:
            with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
                db.execute("DROP TRIGGER fail_http_session")
        self.assertEqual(candidate.request("POST", "/api/register", {"username": "rollback_http_user", "password": "test-password-123"})[0], 201)

    def test_24_failed_login_audit_does_not_commit_session(self):
        with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
            before = db.execute("SELECT COUNT(*) FROM sessions").fetchone()[0]
            db.execute("CREATE TRIGGER fail_http_audit BEFORE INSERT ON audit WHEN NEW.action='login' BEGIN SELECT RAISE(ABORT,'injected audit failure'); END")
        try:
            candidate = Client(self.port)
            status, _, headers = candidate.request("POST", "/api/login", {"username": "alice", "password": "test-password-123"})
            self.assertEqual(status, 500)
            self.assertNotIn("Set-Cookie", headers)
            with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db:
                self.assertEqual(db.execute("SELECT COUNT(*) FROM sessions").fetchone()[0], before)
            self.assertEqual(self.alice.request("GET", "/api/me")[0], 200)
        finally:
            with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
                db.execute("DROP TRIGGER fail_http_audit")

    def test_25_stale_browser_account_binding_prevents_mutations(self):
        _, me, _ = self.alice.request("GET", "/api/me")
        stale = {"X-FileDock-User": str(me["user"]["id"])}
        _, original, _ = self.bob.request("GET", "/api/uploads")
        self.assertEqual(self.bob.request("GET", "/api/files", headers=stale)[0], 401)
        self.assertEqual(self.bob.request("POST", "/api/uploads", {"name": "wrong-account.txt", "size": 0, "sha256": hashlib.sha256(b"").hexdigest()}, headers=stale)[0], 401)
        self.assertEqual(self.bob.request("POST", "/api/logout", headers=stale)[0], 401)
        self.assertEqual(self.bob.request("GET", "/api/uploads")[1], original)
        self.assertEqual(self.bob.request("GET", "/api/me")[0], 200)

    def test_26_trash_restore_keeps_quota_and_invalidates_old_link(self):
        f = self.put_file(b"recover-me", "recover-http.txt")
        path = "/api/files/" + f["id"]
        _, share, _ = self.alice.request("POST", path + "/shares", {"hours": 1})
        link = "/api/shared/" + share["url"].split("/")[-1]
        before = self.alice.request("GET", "/api/stats")[1]
        self.assertEqual(self.alice.request("DELETE", path)[0], 200)
        self.assertEqual(self.alice.request("DELETE", path)[0], 200)
        self.assertEqual(self.alice.request("GET", path + "/download")[0], 404)
        self.assertEqual(Client(self.port).request("GET", link + "/download")[0], 404)
        stats = self.alice.request("GET", "/api/stats")[1]
        self.assertEqual(stats["used_bytes"], before["used_bytes"])
        self.assertEqual(stats["files"], before["files"] - 1)
        self.assertEqual(stats["trash_bytes"], before["trash_bytes"] + len(b"recover-me"))
        self.assertEqual(self.alice.request("POST", "/api/trash/" + f["id"] + "/restore")[0], 200)
        self.assertEqual(self.alice.request("GET", path + "/download")[1], b"recover-me")
        self.assertEqual(Client(self.port).request("GET", link)[0], 404)

    def test_27_trash_ownership_and_permanent_delete(self):
        f = self.put_file(b"purge-http")
        path = "/api/trash/" + f["id"]
        self.assertEqual(self.alice.request("DELETE", path)[0], 409)
        self.assertEqual(self.alice.request("DELETE", "/api/files/" + f["id"])[0], 200)
        self.assertEqual(self.bob.request("POST", path + "/restore")[0], 404)
        self.assertEqual(self.bob.request("DELETE", path)[0], 404)
        self.assertEqual(Client(self.port).request("POST", path + "/restore")[0], 401)
        self.assertNotIn(f["id"], [item["id"] for item in self.bob.request("GET", "/api/trash")[1]["files"]])
        self.assertEqual(self.alice.request("DELETE", path)[0], 200)
        self.assertFalse((self.data / "blobs" / f["id"]).exists())
        self.assertEqual(self.alice.request("POST", path + "/restore")[0], 404)

    def test_28_purge_database_failure_keeps_blob_recoverable(self):
        f = self.put_file(b"purge-rollback")
        self.alice.request("DELETE", "/api/files/" + f["id"])
        with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
            db.execute("CREATE TRIGGER fail_http_purge BEFORE INSERT ON audit WHEN NEW.action='purge' BEGIN SELECT RAISE(ABORT,'injected purge failure'); END")
        try:
            self.assertEqual(self.alice.request("DELETE", "/api/trash/" + f["id"])[0], 500)
            self.assertTrue((self.data / "blobs" / f["id"]).exists())
            self.assertIn(f["id"], [item["id"] for item in self.alice.request("GET", "/api/trash")[1]["files"]])
        finally:
            with closing(sqlite3.connect(self.data / "filedock.sqlite3")) as db, db:
                db.execute("DROP TRIGGER fail_http_purge")
        self.assertEqual(self.alice.request("POST", "/api/trash/" + f["id"] + "/restore")[0], 200)
        self.assertEqual(self.alice.request("GET", "/api/files/" + f["id"] + "/download")[1], b"purge-rollback")

    def test_29_restart_preserves_recoverable_trash(self):
        f = self.put_file(b"persistent-trash")
        self.alice.request("DELETE", "/api/files/" + f["id"])
        self.stop()
        self.start()
        self.assertIn(f["id"], [item["id"] for item in self.alice.request("GET", "/api/trash")[1]["files"]])
        self.assertEqual(self.alice.request("POST", "/api/trash/" + f["id"] + "/restore")[0], 200)
        self.assertEqual(self.alice.request("GET", "/api/files/" + f["id"] + "/download")[1], b"persistent-trash")

    def test_30_corrupted_and_missing_trash_cannot_be_restored(self):
        f = self.put_file(b"good")
        self.alice.request("DELETE", "/api/files/" + f["id"])
        blob = self.data / "blobs" / f["id"]
        blob.write_bytes(b"evil")
        self.assertEqual(self.alice.request("POST", "/api/trash/" + f["id"] + "/restore")[0], 422)
        blob.unlink()
        self.assertEqual(self.alice.request("POST", "/api/trash/" + f["id"] + "/restore")[0], 409)
        self.assertEqual(self.alice.request("DELETE", "/api/trash/" + f["id"])[0], 200)

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--web", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    ARGS = parser.parse_args()
    ARGS.exe = ARGS.exe.resolve(); ARGS.web = ARGS.web.resolve()
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(FileDockTests)
    started = time.monotonic()
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if ARGS.report:
        ARGS.report.parent.mkdir(parents=True, exist_ok=True)
        ARGS.report.write_text(json.dumps({"tests_run": result.testsRun, "failures": len(result.failures), "errors": len(result.errors), "passed": result.wasSuccessful(), "duration_seconds": round(time.monotonic() - started, 3), "python": sys.version.split()[0], "platform": sys.platform}, indent=2) + "\n", encoding="utf-8")
    sys.exit(0 if result.wasSuccessful() else 1)
