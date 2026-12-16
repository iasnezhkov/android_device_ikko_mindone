#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import hashlib
import http.server
import importlib.util
import json
import socketserver
import tempfile
import threading
import urllib.parse
from pathlib import Path

MOD_PATH = Path(__file__).resolve().with_name("r2-release.py")
SPEC = importlib.util.spec_from_file_location("r2_release", MOD_PATH)
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class MockR2Server:
    def __init__(self):
        self.objects = {}
        self.uploads = {}
        self.counter = 0

    def start(self):
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):
                return

            def _split(self):
                parsed = urllib.parse.urlparse(self.path)
                qs = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)
                parts = parsed.path.lstrip("/").split("/", 1)
                bucket = parts[0]
                key = urllib.parse.unquote(parts[1]) if len(parts) > 1 else ""
                return bucket, key, qs

            def do_HEAD(self):
                bucket, key, _ = self._split()
                full = key if bucket != "pub" else key
                obj = store.objects.get(full)
                if obj is None:
                    self.send_response(404)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(obj["data"])))
                self.send_header("Accept-Ranges", "bytes")
                if obj.get("sha256"):
                    self.send_header("x-amz-meta-sha256", obj["sha256"])
                self.end_headers()

            def do_GET(self):
                bucket, key, qs = self._split()
                if bucket == "pub":
                    obj = store.objects.get(key)
                    if obj is None:
                        self.send_response(404)
                        self.end_headers()
                        return
                    data = obj["data"]
                    rng = self.headers.get("Range", "")
                    if rng.startswith("bytes="):
                        s, e = rng[6:].split("-", 1)
                        start, end = int(s), int(e)
                        chunk = data[start : end + 1]
                        self.send_response(206)
                        self.send_header("Content-Range", f"bytes {start}-{end}/{len(data)}")
                        self.send_header("Content-Length", str(len(chunk)))
                        self.end_headers()
                        self.wfile.write(chunk)
                        return
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return

                prefix = qs.get("prefix", [""])[0]
                rows = []
                for k, v in sorted(store.objects.items()):
                    if k.startswith(prefix):
                        rows.append(
                            f"<Contents><Key>{k}</Key><Size>{len(v['data'])}</Size>"
                            f"<LastModified>{v['lm']}</LastModified></Contents>"
                        )
                xml = (
                    '<?xml version="1.0" encoding="UTF-8"?>'
                    '<ListBucketResult xmlns="http://s3.amazonaws.com/doc/2006-03-01/">'
                    f"{''.join(rows)}<IsTruncated>false</IsTruncated></ListBucketResult>"
                ).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Length", str(len(xml)))
                self.end_headers()
                self.wfile.write(xml)

            def do_POST(self):
                _, key, qs = self._split()
                length = int(self.headers.get("Content-Length", "0"))
                _ = self.rfile.read(length) if length else b""
                if "uploads" in qs:
                    store.counter += 1
                    uid = f"u-{store.counter}"
                    store.uploads[uid] = {
                        "key": key,
                        "parts": {},
                        "sha256": self.headers.get("x-amz-meta-sha256", ""),
                    }
                    xml = f"<InitiateMultipartUploadResult><UploadId>{uid}</UploadId></InitiateMultipartUploadResult>".encode()
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(xml)))
                    self.end_headers()
                    self.wfile.write(xml)
                    return
                uid = qs.get("uploadId", [""])[0]
                up = store.uploads.pop(uid)
                merged = b"".join(up["parts"][k] for k in sorted(up["parts"]))
                store.objects[up["key"]] = {
                    "data": merged,
                    "lm": "2026-12-03T12:00:00.000Z",
                    "sha256": up.get("sha256", ""),
                }
                xml = b"<CompleteMultipartUploadResult></CompleteMultipartUploadResult>"
                self.send_response(200)
                self.send_header("Content-Length", str(len(xml)))
                self.end_headers()
                self.wfile.write(xml)

            def do_PUT(self):
                _, key, qs = self._split()
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length) if length else b""
                if "uploadId" in qs:
                    uid = qs["uploadId"][0]
                    pnum = int(qs["partNumber"][0])
                    store.uploads[uid]["parts"][pnum] = body
                    etag = f'"{hashlib.md5(body).hexdigest()}"'
                    self.send_response(200)
                    self.send_header("ETag", etag)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                store.objects[key] = {
                    "data": body,
                    "lm": "2026-12-03T12:00:00.000Z",
                    "sha256": self.headers.get("x-amz-meta-sha256", ""),
                }
                self.send_response(200)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def do_DELETE(self):
                _, key, qs = self._split()
                if "uploadId" in qs:
                    store.uploads.pop(qs["uploadId"][0], None)
                else:
                    store.objects.pop(key, None)
                self.send_response(204)
                self.end_headers()

        class ReusableTCPServer(socketserver.TCPServer):
            allow_reuse_address = True

        self.httpd = ReusableTCPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()
        return self

    def stop(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def test_prune_and_feed_protection():
    with tempfile.TemporaryDirectory() as td:
        feed = Path(td) / "lineageos.json"
        feed.write_text(
            json.dumps([
                {
                    "datetime": 1796267006,
                    "files": [
                        {
                            "url": "https://dl.nonbiri.dev/releases/lineage-24.0-20261201-rc1/lineage.zip"
                        }
                    ],
                }
            ]),
            encoding="utf-8",
        )
        protected = MOD.extract_protected_tags(feed, "releases/")
        assert protected == {"lineage-24.0-20261201-rc1"}, protected

        crdroid_feed = Path(td) / "crdroid.json"
        crdroid_feed.write_text(
            json.dumps({
                "response": [
                    {
                        "timestamp": 1796267006,
                        "download": "https://dl.nonbiri.dev/releases/crdroid-13.2-20261201/crDroidAndroid-17.0-20261201-mindone-v13.2.zip",
                    }
                ]
            }),
            encoding="utf-8",
        )
        cr_protected = MOD.extract_protected_tags(crdroid_feed, "releases/")
        assert cr_protected == {"crdroid-13.2-20261201"}, cr_protected
        all_protected = protected | cr_protected

        groups = {
            "lineage-24.0-20261201-rc1": {"objects": [], "size": 100, "latest": "2026-12-01T00:00:00Z"},
            "crdroid-13.2-20261201": {"objects": [], "size": 100, "latest": "2026-12-01T12:00:00Z"},
            "lineage-24.0-20261202-rc2": {"objects": [], "size": 100, "latest": "2026-12-02T00:00:00Z"},
            "lineage-24.0-20261203-rc3": {"objects": [], "size": 100, "latest": "2026-12-03T01:00:00Z"},
            "lineage-24.0-20261203-rc4": {"objects": [], "size": 100, "latest": "2026-12-03T04:00:00Z"},
            "lineage-24.0-20261203": {"objects": [], "size": 100, "latest": "2026-12-03T09:00:00Z"},
        }
        kept, drop = MOD.compute_prune_plan(groups, keep_latest=2, keep_tags=["lineage-24.0-20261203"], protected_tags=all_protected)
        assert kept == {
            "lineage-24.0-20261201-rc1",
            "crdroid-13.2-20261201",
            "lineage-24.0-20261203",
            "lineage-24.0-20261203-rc4",
            "lineage-24.0-20261203-rc3",
        }, kept
        assert [t for t, _ in drop] == ["lineage-24.0-20261202-rc2"], drop


def test_upload_multipart_verify_and_prune():
    srv = MockR2Server().start()
    try:
        client = MOD.R2Client(f"http://127.0.0.1:{srv.port}", "mindone-releases", "AKIAEXAMPLE", "SECRETEXAMPLE")
        pub_url = f"http://127.0.0.1:{srv.port}/pub"

        with tempfile.TemporaryDirectory() as td:
            rel = Path(td)
            zip_path = rel / "lineage-24.0-test.zip"
            img_path = rel / "boot.img"
            zip_bytes = (b"PK\x03\x04MINDONE" * 600000)[: MOD.MIN_PART_SIZE + 65536]
            img_bytes = b"ANDROID!" + b"\x00" * 8192
            zip_path.write_bytes(zip_bytes)
            img_path.write_bytes(img_bytes)
            sums = (
                f"{hashlib.sha256(zip_bytes).hexdigest()}  {zip_path.name}\n"
                f"{hashlib.sha256(img_bytes).hexdigest()}  {img_path.name}\n"
            )
            (rel / "SHA256SUMS").write_text(sums, encoding="utf-8")

            files = MOD.collect_release_files(rel)
            assert len(files) == 3

            for p in files:
                key = f"releases/test-tag/{p.name}"
                parts = client.put_file(key, p, MOD.content_type_for(p), "public, max-age=31536000", MOD.MIN_PART_SIZE)
                if p == zip_path:
                    assert parts == 2, parts
                MOD.verify_public_object(pub_url, key, p)

            assert srv.objects["releases/test-tag/lineage-24.0-test.zip"]["data"] == zip_bytes

            listed = client.list_objects(prefix="releases/")
            assert len(listed) == 3

            for o in listed:
                client.delete_object(o["key"])
            assert client.list_objects(prefix="releases/") == []

            zip_path.write_bytes(b"TAMPERED")
            try:
                MOD.collect_release_files(rel)
            except SystemExit:
                pass
            else:
                raise AssertionError("tampered file did not fail SHA256SUMS check")
    finally:
        srv.stop()


def main():
    test_prune_and_feed_protection()
    test_upload_multipart_verify_and_prune()
    print("PASS r2-release-check")


if __name__ == "__main__":
    main()
