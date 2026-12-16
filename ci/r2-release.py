#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import argparse
import datetime
import hashlib
import hmac
import http.client
import json
import os
import sys
import tempfile
import time
import urllib.parse
import xml.etree.ElementTree as ET
from pathlib import Path
from xml.sax.saxutils import escape as xml_escape

EMPTY_SHA256 = hashlib.sha256(b"").hexdigest()
MIN_PART_SIZE = 5 * 1024 * 1024
CONTENT_TYPES = {
    ".zip": "application/zip",
    ".img": "application/octet-stream",
    ".json": "application/json",
    ".py": "text/x-python; charset=utf-8",
    ".md": "text/markdown; charset=utf-8",
    ".txt": "text/plain; charset=utf-8",
}


def usage_env():
    account_id = os.environ.get("R2_ACCOUNT_ID", "").strip()
    bucket = os.environ.get("R2_BUCKET", "").strip()
    access_key = os.environ.get("R2_ACCESS_KEY_ID", "").strip()
    secret_key = os.environ.get("R2_SECRET_ACCESS_KEY", "").strip()
    endpoint = os.environ.get("R2_ENDPOINT", "").strip()
    if not endpoint and account_id:
        endpoint = f"https://{account_id}.r2.cloudflarestorage.com"
    missing = [
        name
        for name, val in (
            ("R2_ACCOUNT_ID/R2_ENDPOINT", endpoint),
            ("R2_BUCKET", bucket),
            ("R2_ACCESS_KEY_ID", access_key),
            ("R2_SECRET_ACCESS_KEY", secret_key),
        )
        if not val
    ]
    if missing:
        raise SystemExit(f"FATAL: missing R2 environment variables: {', '.join(missing)}")
    return endpoint, bucket, access_key, secret_key


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def hmac_sha256(key, msg):
    return hmac.new(key, msg.encode("utf-8"), hashlib.sha256).digest()


def signing_key(secret_key, datestamp, region="auto", service="s3"):
    k_date = hmac_sha256(("AWS4" + secret_key).encode("utf-8"), datestamp)
    k_region = hmac_sha256(k_date, region)
    k_service = hmac_sha256(k_region, service)
    return hmac_sha256(k_service, "aws4_request")


def quote_path(path):
    return urllib.parse.quote(path, safe="/~-._")


def canonical_query(params):
    pairs = []
    for k, v in params:
        ek = urllib.parse.quote(str(k), safe="~-._")
        ev = urllib.parse.quote(str(v), safe="~-._")
        pairs.append((ek, ev))
    pairs.sort()
    return "&".join(f"{k}={v}" for k, v in pairs)


def sign_headers(method, host, path, query_params, headers, payload_hash, access_key, secret_key, now=None):
    now = now or datetime.datetime.now(datetime.timezone.utc)
    amz_date = now.strftime("%Y%m%dT%H%M%SZ")
    datestamp = now.strftime("%Y%m%d")
    region = "auto"
    service = "s3"

    signed_map = {
        "host": host,
        "x-amz-content-sha256": payload_hash,
        "x-amz-date": amz_date,
    }
    for k, v in headers.items():
        lk = k.lower().strip()
        if lk in ("content-type", "cache-control", "content-disposition", "content-md5"):
            signed_map[lk] = " ".join(str(v).strip().split())

    sorted_keys = sorted(signed_map.keys())
    canonical_headers = "".join(f"{k}:{signed_map[k]}\n" for k in sorted_keys)
    signed_headers = ";".join(sorted_keys)
    cq = canonical_query(query_params)
    canonical_request = "\n".join([
        method,
        quote_path(path),
        cq,
        canonical_headers,
        signed_headers,
        payload_hash,
    ])
    scope = f"{datestamp}/{region}/{service}/aws4_request"
    string_to_sign = "\n".join([
        "AWS4-HMAC-SHA256",
        amz_date,
        scope,
        hashlib.sha256(canonical_request.encode("utf-8")).hexdigest(),
    ])
    signature = hmac.new(
        signing_key(secret_key, datestamp, region, service),
        string_to_sign.encode("utf-8"),
        hashlib.sha256,
    ).hexdigest()

    out = dict(headers)
    out["Host"] = host
    out["x-amz-date"] = amz_date
    out["x-amz-content-sha256"] = payload_hash
    out["Authorization"] = (
        f"AWS4-HMAC-SHA256 Credential={access_key}/{scope}, "
        f"SignedHeaders={signed_headers}, Signature={signature}"
    )
    return out, cq


class R2Client:
    def __init__(self, endpoint, bucket, access_key, secret_key, retries=4):
        parsed = urllib.parse.urlparse(endpoint)
        is_loopback = parsed.hostname in ("127.0.0.1", "localhost", "::1")
        if parsed.scheme not in (("https", "http") if is_loopback else ("https",)) or not parsed.netloc:
            raise ValueError(f"invalid endpoint: {endpoint}")
        self.scheme = parsed.scheme
        self.host = parsed.netloc
        self.hostname = parsed.hostname
        self.port = parsed.port or (443 if parsed.scheme == "https" else 80)
        self.bucket = bucket
        self.access_key = access_key
        self.secret_key = secret_key
        self.retries = retries

    def _connect(self, timeout=300):
        if self.scheme == "https":
            return http.client.HTTPSConnection(self.hostname, self.port, timeout=timeout)
        return http.client.HTTPConnection(self.hostname, self.port, timeout=timeout)

    def request(self, method, key="", query=None, body=b"", headers=None, expected=(200,)):
        query = list(query or [])
        headers = dict(headers or {})
        path = f"/{self.bucket}" + (f"/{key.lstrip('/')}" if key else "")
        payload_hash = hashlib.sha256(body).hexdigest() if body else EMPTY_SHA256
        last_err = None
        for attempt in range(1, self.retries + 1):
            signed, cq = sign_headers(
                method,
                self.host,
                path,
                query,
                headers,
                payload_hash,
                self.access_key,
                self.secret_key,
            )
            signed["Content-Length"] = str(len(body))
            target = quote_path(path) + (f"?{cq}" if cq else "")
            conn = None
            try:
                conn = self._connect()
                conn.request(method, target, body=body, headers=signed)
                resp = conn.getresponse()
                data = resp.read()
                resp_headers = {k.lower(): v for k, v in resp.getheaders()}
                if resp.status in expected:
                    return resp.status, resp_headers, data
                if resp.status in (429, 500, 502, 503, 504) and attempt < self.retries:
                    time.sleep(min(2 ** attempt, 15))
                    continue
                snippet = data[:400].decode("utf-8", errors="replace")
                raise RuntimeError(f"R2 {method} {target} failed: HTTP {resp.status}: {snippet}")
            except (http.client.HTTPException, OSError) as exc:
                last_err = exc
                if attempt < self.retries:
                    time.sleep(min(2 ** attempt, 15))
                    continue
                raise RuntimeError(f"R2 {method} {target} transport error: {exc}") from exc
            finally:
                if conn is not None:
                    conn.close()
        raise RuntimeError(f"R2 {method} failed after retries: {last_err}")

    def head_object(self, key):
        status, headers, _ = self.request("HEAD", key=key, expected=(200, 404))
        if status == 404:
            return None
        return headers

    def put_object_bytes(self, key, data, content_type="application/octet-stream", cache_control=None, extra_headers=None):
        headers = {"Content-Type": content_type}
        if cache_control:
            headers["Cache-Control"] = cache_control
        if extra_headers:
            headers.update(extra_headers)
        self.request("PUT", key=key, body=data, headers=headers, expected=(200,))

    def put_file(self, key, path, content_type, cache_control, part_size, sha256_hex=None):
        extra = {"x-amz-meta-sha256": sha256_hex} if sha256_hex else None
        size = path.stat().st_size
        if size <= part_size:
            data = path.read_bytes()
            self.put_object_bytes(key, data, content_type=content_type, cache_control=cache_control, extra_headers=extra)
            return 1
        return self.put_file_multipart(key, path, content_type, cache_control, part_size, extra_headers=extra)

    def put_file_multipart(self, key, path, content_type, cache_control, part_size, extra_headers=None):
        if part_size < MIN_PART_SIZE:
            raise ValueError(f"part_size {part_size} < {MIN_PART_SIZE}")
        headers = {"Content-Type": content_type}
        if cache_control:
            headers["Cache-Control"] = cache_control
        if extra_headers:
            headers.update(extra_headers)
        _, _, init_xml = self.request("POST", key=key, query=[("uploads", "")], headers=headers, expected=(200,))
        root = ET.fromstring(init_xml)
        upload_id = None
        for elem in root.iter():
            if elem.tag.endswith("UploadId") and elem.text:
                upload_id = elem.text.strip()
                break
        if not upload_id:
            raise RuntimeError(f"R2 CreateMultipartUpload returned no UploadId for {key}")
        etags = []
        try:
            with open(path, "rb") as f:
                part_num = 1
                while True:
                    chunk = f.read(part_size)
                    if not chunk:
                        break
                    _, resp_headers, _ = self.request(
                        "PUT",
                        key=key,
                        query=[("partNumber", str(part_num)), ("uploadId", upload_id)],
                        body=chunk,
                        expected=(200,),
                    )
                    etag = resp_headers.get("etag")
                    if not etag:
                        raise RuntimeError(f"R2 UploadPart {part_num} missing ETag for {key}")
                    etags.append((part_num, etag))
                    part_num += 1
            parts_xml = "".join(
                f"<Part><PartNumber>{num}</PartNumber><ETag>{xml_escape(etag)}</ETag></Part>"
                for num, etag in etags
            )
            complete_body = f"<CompleteMultipartUpload>{parts_xml}</CompleteMultipartUpload>".encode("utf-8")
            self.request(
                "POST",
                key=key,
                query=[("uploadId", upload_id)],
                body=complete_body,
                headers={"Content-Type": "application/xml"},
                expected=(200,),
            )
            return len(etags)
        except Exception:
            try:
                self.request("DELETE", key=key, query=[("uploadId", upload_id)], expected=(200, 204, 404))
            except Exception:
                pass
            raise

    def list_objects(self, prefix=""):
        items = []
        token = None
        while True:
            query = [("list-type", "2")]
            if prefix:
                query.append(("prefix", prefix))
            if token:
                query.append(("continuation-token", token))
            _, _, xml_bytes = self.request("GET", key="", query=query, expected=(200,))
            root = ET.fromstring(xml_bytes)
            for node in root.iter():
                if not node.tag.endswith("Contents"):
                    continue
                entry = {}
                for child in node:
                    name = child.tag.split("}", 1)[-1]
                    entry[name] = (child.text or "").strip()
                if "Key" in entry:
                    items.append({
                        "key": entry["Key"],
                        "size": int(entry.get("Size", "0")),
                        "last_modified": entry.get("LastModified", ""),
                    })
            truncated = False
            next_token = None
            for node in root.iter():
                name = node.tag.split("}", 1)[-1]
                if name == "IsTruncated" and (node.text or "").strip().lower() == "true":
                    truncated = True
                elif name == "NextContinuationToken" and node.text:
                    next_token = node.text.strip()
            if not truncated or not next_token:
                break
            token = next_token
        return items

    def delete_object(self, key):
        self.request("DELETE", key=key, expected=(200, 204, 404))


def content_type_for(path):
    if path.name == "SHA256SUMS":
        return "text/plain; charset=utf-8"
    return CONTENT_TYPES.get(path.suffix.lower(), "application/octet-stream")


def verify_public_object(public_base_url, key, local_path):
    url = f"{public_base_url.rstrip('/')}/{quote_path(key.lstrip('/'))}"
    parsed = urllib.parse.urlparse(url)
    expected_size = local_path.stat().st_size
    for attempt in range(1, 5):
        conn = (
            http.client.HTTPSConnection(parsed.hostname, parsed.port or 443, timeout=30)
            if parsed.scheme == "https"
            else http.client.HTTPConnection(parsed.hostname, parsed.port or 80, timeout=30)
        )
        try:
            conn.request("HEAD", parsed.path)
            resp = conn.getresponse()
            resp.read()
            if resp.status == 200:
                cl = int(resp.getheader("Content-Length", "-1"))
                if cl != expected_size:
                    raise RuntimeError(f"HEAD size mismatch for {url}: got {cl}, expected {expected_size}")
                break
            if attempt < 4:
                time.sleep(2 * attempt)
                continue
            raise RuntimeError(f"HEAD {url} returned HTTP {resp.status}")
        finally:
            conn.close()

    if expected_size > 0 and (local_path.suffix.lower() in (".zip", ".bin") or expected_size >= 4096):
        end = min(4095, expected_size - 1)
        expected_prefix = local_path.read_bytes()[: end + 1]
        for attempt in range(1, 5):
            conn = (
                http.client.HTTPSConnection(parsed.hostname, parsed.port or 443, timeout=30)
                if parsed.scheme == "https"
                else http.client.HTTPConnection(parsed.hostname, parsed.port or 80, timeout=30)
            )
            try:
                conn.request("GET", parsed.path, headers={"Range": f"bytes=0-{end}"})
                resp = conn.getresponse()
                if resp.status != 206:
                    resp.read(4096)
                    if attempt < 4:
                        time.sleep(2 * attempt)
                        continue
                    raise RuntimeError(f"Range GET {url} returned HTTP {resp.status}, expected 206")
                got = resp.read()
                cr = resp.getheader("Content-Range", "")
                want_cr = f"bytes 0-{end}/{expected_size}"
                if cr != want_cr:
                    raise RuntimeError(f"Content-Range mismatch for {url}: got {cr!r}, expected {want_cr!r}")
                if got != expected_prefix:
                    raise RuntimeError(f"Range payload mismatch for {url}")
                break
            finally:
                conn.close()


def collect_release_files(release_dir):
    manifest_path = release_dir / "release-manifest.json"
    sums_path = release_dir / "SHA256SUMS"
    if not sums_path.is_file():
        raise SystemExit(f"FATAL: missing {sums_path}")
    expected_hashes = {}
    for raw in sums_path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line:
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            raise SystemExit(f"FATAL: malformed SHA256SUMS line: {raw!r}")
        digest, rel = parts[0].lower(), parts[1].lstrip("*").strip()
        expected_hashes[rel] = digest

    files = []
    root_resolved = release_dir.resolve()
    for rel, want_sha in expected_hashes.items():
        if "/" in rel or "\\" in rel or rel in (".", "..") or ".." in Path(rel).parts:
            raise SystemExit(f"FATAL: invalid relative path in SHA256SUMS: {rel!r}")
        path = release_dir / rel
        if path.is_symlink() or not path.resolve().is_relative_to(root_resolved):
            raise SystemExit(f"FATAL: unsafe path in SHA256SUMS: {rel!r}")
        if not path.is_file():
            raise SystemExit(f"FATAL: SHA256SUMS references missing file {path}")
        got_sha = sha256_file(path)
        if got_sha != want_sha:
            raise SystemExit(f"FATAL: SHA-256 mismatch for {rel}: got {got_sha}, expected {want_sha}")
        files.append(path)

    for extra in (sums_path, manifest_path, release_dir / "RELEASE-NOTES.md"):
        if extra.is_file() and extra not in files:
            files.append(extra)
    return files


def extract_protected_tags(feed_path, prefix):
    protected = set()
    if not feed_path or not feed_path.is_file():
        return protected
    data = json.loads(feed_path.read_text(encoding="utf-8"))
    if isinstance(data, dict):
        entries = data.get("response", [])
    elif isinstance(data, list):
        entries = data
    else:
        entries = []
    pref = prefix.strip("/")
    marker = f"/{pref}/" if pref else "/"
    for entry in entries:
        urls = [str(item.get("url", "")) for item in entry.get("files", [])]
        for key in ("download", "url"):
            if entry.get(key):
                urls.append(str(entry[key]))
        for url in urls:
            if marker in url:
                tail = url.split(marker, 1)[1]
                tag = tail.split("/", 1)[0].strip()
                if tag:
                    protected.add(tag)
    return protected


def group_tags(objects, prefix):
    pref = prefix.strip("/")
    head = f"{pref}/" if pref else ""
    groups = {}
    for obj in objects:
        key = obj["key"]
        if head and not key.startswith(head):
            continue
        rel = key[len(head):]
        if "/" not in rel:
            continue
        tag = rel.split("/", 1)[0]
        info = groups.setdefault(tag, {"objects": [], "size": 0, "latest": ""})
        info["objects"].append(obj)
        info["size"] += obj["size"]
        if obj["last_modified"] > info["latest"]:
            info["latest"] = obj["last_modified"]
    return groups


def cmd_upload(args, client):
    release_dir = Path(args.release_dir).resolve()
    files = collect_release_files(release_dir)
    prefix = f"{args.prefix.strip('/')}/{args.release_tag}".strip("/")
    part_size = args.part_mb * 1024 * 1024
    cache_control = "public, max-age=31536000, immutable"

    for path in files:
        key = f"{prefix}/{path.name}"
        size = path.stat().st_size
        local_sha = sha256_file(path)
        if args.skip_existing:
            existing = client.head_object(key)
            existing_sha = (existing or {}).get("x-amz-meta-sha256", "").strip().lower()
            if existing and int(existing.get("content-length", "-1")) == size and existing_sha == local_sha:
                print(f"SKIP {key} ({size} bytes, sha256 verified)")
                if args.public_base_url:
                    verify_public_object(args.public_base_url, key, path)
                continue
        ct = content_type_for(path)
        t0 = time.monotonic()
        parts = client.put_file(key, path, ct, cache_control, part_size, sha256_hex=local_sha)
        dt = time.monotonic() - t0
        print(f"PUT  {key} ({size} bytes, {parts} part(s), {dt:.1f}s)")
        if args.public_base_url:
            verify_public_object(args.public_base_url, key, path)
            print(f"VERIFIED {args.public_base_url.rstrip('/')}/{key}")


def cmd_list(args, client):
    objects = client.list_objects(prefix=args.prefix)
    groups = group_tags(objects, args.prefix)
    if not groups:
        print(f"No release tags found under {args.prefix!r}")
        return
    total_bytes = 0
    for tag, info in sorted(groups.items(), key=lambda kv: kv[1]["latest"], reverse=True):
        total_bytes += info["size"]
        mib = info["size"] / (1024 * 1024)
        print(f"{tag:36s}  {len(info['objects']):3d} files  {mib:8.1f} MiB  {info['latest']}")
    print(f"TOTAL: {len(groups)} tags, {total_bytes / (1024 * 1024):.1f} MiB")


def tag_flavor(tag):
    low = tag.lower()
    if low.startswith("crdroid"):
        return "crdroid"
    if low.startswith("lineage"):
        return "lineage"
    return "other"


def compute_prune_plan(groups, keep_latest, keep_tags, protected_tags, per_flavor=False):
    protected = set(keep_tags) | set(protected_tags)
    ordered = sorted(groups.items(), key=lambda kv: kv[1]["latest"], reverse=True)
    kept = set()
    to_delete = []
    non_protected_kept = {}
    for tag, info in ordered:
        if tag in protected:
            kept.add(tag)
            continue
        bucket = tag_flavor(tag) if per_flavor else "all"
        count = non_protected_kept.get(bucket, 0)
        if count < keep_latest:
            kept.add(tag)
            non_protected_kept[bucket] = count + 1
        else:
            to_delete.append((tag, info))
    return kept, to_delete


def cmd_prune(args, client):
    objects = client.list_objects(prefix=args.prefix)
    groups = group_tags(objects, args.prefix)
    feed_tags = set()
    for feed in args.feed or []:
        if feed:
            feed_tags |= extract_protected_tags(Path(feed), args.prefix)
    kept, to_delete = compute_prune_plan(
        groups,
        args.keep_latest,
        args.keep_tag or [],
        feed_tags,
        per_flavor=args.per_flavor,
    )
    print(f"Protected/kept tags ({len(kept)}): {', '.join(sorted(kept)) or '(none)'}")
    if not to_delete:
        print("Nothing to prune.")
        return
    reclaimed = 0
    for tag, info in to_delete:
        mib = info["size"] / (1024 * 1024)
        reclaimed += info["size"]
        action = "DRY-RUN DELETE" if not args.yes else "DELETE"
        print(f"{action} {tag} ({len(info['objects'])} files, {mib:.1f} MiB, last={info['latest']})")
        if args.yes:
            for obj in info["objects"]:
                client.delete_object(obj["key"])
    print(f"Reclaimable: {reclaimed / (1024 * 1024):.1f} MiB ({'deleted' if args.yes else 'dry-run'})")


def cmd_delete_tag(args, client):
    pref = f"{args.prefix.strip('/')}/{args.tag.strip('/')}/"
    objects = client.list_objects(prefix=pref)
    if not objects:
        print(f"No objects found under {pref}")
        return
    total = sum(o["size"] for o in objects)
    print(f"Target {pref}: {len(objects)} objects, {total / (1024 * 1024):.1f} MiB")
    if not args.yes:
        print("Pass --yes to delete.")
        return
    for obj in objects:
        client.delete_object(obj["key"])
        print(f"DELETED {obj['key']}")


def cmd_probe(args, client):
    key = "_probe/multipart-check.bin"
    size = MIN_PART_SIZE + 1024 * 256
    data = (b"MINDONE-R2-MULTIPART-PROBE-0123456789abcdef\n" * ((size // 44) + 1))[:size]
    with tempfile.NamedTemporaryFile(prefix="mindone-r2-probe-", suffix=".bin", delete=False) as tf:
        tf.write(data)
        tmp = Path(tf.name)
    try:
        parts = client.put_file(key, tmp, "application/octet-stream", "no-store", MIN_PART_SIZE, sha256_hex=sha256_file(tmp))
        if parts < 2:
            raise RuntimeError(f"Expected multipart (>=2 parts), got {parts}")
        print(f"MULTIPART PUT OK: {key} ({size} bytes, {parts} parts)")
        if args.public_base_url:
            verify_public_object(args.public_base_url, key, tmp)
            print(f"PUBLIC 206 RANGE OK: {args.public_base_url.rstrip('/')}/{key}")
    finally:
        client.delete_object(key)
        tmp.unlink(missing_ok=True)
        print(f"CLEANED UP: {key}")


def build_parser():
    p = argparse.ArgumentParser(
        description="Upload, verify, list, and prune MindOne LineageOS release bundles on Cloudflare R2."
    )
    sub = p.add_subparsers(dest="cmd", required=True)

    u = sub.add_parser("upload", help="Verify local SHA256SUMS, upload bundle to R2, and check public HTTP 206")
    u.add_argument("--release-dir", required=True)
    u.add_argument("--release-tag", required=True)
    u.add_argument("--prefix", default="releases")
    u.add_argument("--public-base-url", default=os.environ.get("R2_PUBLIC_BASE_URL", ""))
    u.add_argument("--part-mb", type=int, default=32)
    u.add_argument("--skip-existing", action="store_true")

    ls = sub.add_parser("list", help="List release prefixes and storage usage in R2")
    ls.add_argument("--prefix", default="releases/")

    pr = sub.add_parser("prune", help="Prune old release prefixes while keeping latest N and active feed tags")
    pr.add_argument("--prefix", default="releases/")
    pr.add_argument("--keep-latest", type=int, default=2)
    pr.add_argument("--keep-tag", action="append", default=[])
    pr.add_argument("--feed", action="append", default=[])
    pr.add_argument("--per-flavor", action="store_true", help="Apply --keep-latest independently per ROM flavor prefix (lineage / crdroid / other)")
    pr.add_argument("--yes", action="store_true")

    dt = sub.add_parser("delete-tag", help="Delete one specific release tag prefix from R2")
    dt.add_argument("--tag", required=True)
    dt.add_argument("--prefix", default="releases/")
    dt.add_argument("--yes", action="store_true")

    pb = sub.add_parser("probe", help="Live 5.25 MiB multipart upload + public HTTP 206 Range + delete self-test")
    pb.add_argument("--public-base-url", default=os.environ.get("R2_PUBLIC_BASE_URL", ""))
    return p


def main():
    args = build_parser().parse_args()
    endpoint, bucket, access_key, secret_key = usage_env()
    client = R2Client(endpoint, bucket, access_key, secret_key)
    dispatch = {
        "upload": cmd_upload,
        "list": cmd_list,
        "prune": cmd_prune,
        "delete-tag": cmd_delete_tag,
        "probe": cmd_probe,
    }
    dispatch[args.cmd](args, client)


if __name__ == "__main__":
    main()
