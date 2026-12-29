#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import argparse
import base64
import concurrent.futures
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path

ACK_REPO_URL = "https://android.googlesource.com/kernel/common"
ACK_BRANCH = "android17-6.18"
LABEL_NAME = "upstream-watch"
LABEL_COLOR = "1d76db"
LABEL_DESC = "Automated upstream GKI, LineageOS, crDroid, and patch compatibility alerts"
FINGERPRINT_RE = re.compile(r"<!--\s*upstream-watch-fingerprint:\s*([0-9a-f]{64})\s*-->")
PATCH_NAME_RE = re.compile(r"^(.+)-(\d{4})-.+\.patch$")

LOCAL_MANIFEST_PROJECTS = {
    "hardware/mediatek": ("LineageOS/android_hardware_mediatek", "lineage-24.0"),
    "device/mediatek/sepolicy_vndr": ("LineageOS/android_device_mediatek_sepolicy_vndr", "lineage-24.0"),
}

MANIFEST_SOURCES = {
    "lineage": ("LineageOS/android", "lineage-24.0"),
    "crdroid": ("crdroidandroid/android", "17.0"),
}


_RAW_FILE_CACHE = {}
_RAW_FILE_LOCK = threading.Lock()


def _url_host(url):
    return (urllib.parse.urlparse(url or "").hostname or "").lower()


def _is_googlesource(url):
    host = _url_host(url)
    return host == "googlesource.com" or host.endswith(".googlesource.com")


def _is_gitlab(url):
    host = _url_host(url)
    return host == "gitlab.com" or host.endswith(".gitlab.com") or "gitlab" in host.split(".")


def http_get(url, headers=None, timeout=25, retries=4):
    req_headers = {"User-Agent": "mindone-upstream-watch/1.0"}
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if token and _url_host(url) in ("api.github.com", "raw.githubusercontent.com"):
        req_headers["Authorization"] = f"Bearer {token}"
    if headers:
        req_headers.update(headers)
    for attempt in range(retries + 1):
        req = urllib.request.Request(url, headers=req_headers)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return resp.read()
        except urllib.error.HTTPError as exc:
            if exc.code in (429, 502, 503, 504) and attempt < retries:
                retry_after = exc.headers.get("Retry-After") if exc.headers else None
                try:
                    delay = float(retry_after) if retry_after else 1.5 * (2 ** attempt)
                except ValueError:
                    delay = 1.5 * (2 ** attempt)
                time.sleep(min(delay, 20.0))
                continue
            raise


def github_api(method, path, payload=None):
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if not token:
        raise RuntimeError("GITHUB_TOKEN or GH_TOKEN is required for GitHub API writes")
    url = f"https://api.github.com{path}"
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    headers = {
        "Accept": "application/vnd.github+json",
        "Authorization": f"Bearer {token}",
        "User-Agent": "mindone-upstream-watch/1.0",
        "X-GitHub-Api-Version": "2022-11-28",
    }
    if data is not None:
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=25) as resp:
        raw = resp.read()
        return json.loads(raw.decode("utf-8")) if raw else {}


def parse_kernel_makefile_version(text):
    vals = {}
    for key in ("VERSION", "PATCHLEVEL", "SUBLEVEL"):
        m = re.search(rf"^{key}\s*=\s*(\d+)\s*$", text, re.M)
        if m:
            vals[key] = int(m.group(1))
    if len(vals) == 3:
        return (vals["VERSION"], vals["PATCHLEVEL"], vals["SUBLEVEL"])
    return None


def fetch_ack_makefile_version(ref):
    url = f"{ACK_REPO_URL}/+/{urllib.parse.quote(ref, safe='/')}/Makefile?format=TEXT"
    decoded = base64.b64decode(http_get(url)).decode("utf-8", errors="replace")
    return parse_kernel_makefile_version(decoded)


def parse_monthly_tag(tag):
    m = re.fullmatch(r"android17-6\.18-(\d{4})-(\d{2})_r(\d+)", tag)
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)))


def parse_lts_tag(tag):
    m = re.fullmatch(r"android17-6\.18\.(\d+)_r(\d+)", tag)
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)))


def check_gki(kernel_repo, kernel_branch, kernel_gki_base):
    if kernel_gki_base:
        pin = json.loads(Path(kernel_gki_base).read_text(encoding="utf-8"))
        pin_source = str(kernel_gki_base)
    elif kernel_repo:
        url = f"https://raw.githubusercontent.com/{kernel_repo}/{kernel_branch}/mindone/gki-base.json"
        pin = json.loads(http_get(url).decode("utf-8"))
        pin_source = f"{kernel_repo}@{kernel_branch}"
    else:
        raise ValueError("Either --kernel-repo or --kernel-gki-base must be provided")

    pinned_tag = pin["ack_tag"]
    pinned_build = str(pin["gki_build_id"])

    proc = subprocess.run(
        ["git", "ls-remote", "--tags", "--refs", ACK_REPO_URL, "refs/tags/android17-6.18*"],
        check=True,
        capture_output=True,
        text=True,
        timeout=30,
    )
    monthly = []
    lts = []
    for line in proc.stdout.splitlines():
        parts = line.split("\t")
        if len(parts) != 2:
            continue
        sha, ref = parts
        tag = ref.removeprefix("refs/tags/")
        mp = parse_monthly_tag(tag)
        if mp:
            monthly.append((mp, tag, sha))
            continue
        lp = parse_lts_tag(tag)
        if lp:
            lts.append((lp, tag, sha))

    monthly.sort()
    lts.sort()
    latest_monthly_key, latest_monthly_tag, latest_monthly_sha = monthly[-1] if monthly else (None, "", "")
    latest_lts_key, latest_lts_tag, _ = lts[-1] if lts else (None, "", "")

    pinned_ver = fetch_ack_makefile_version(f"refs/tags/{pinned_tag}")
    head_ver = fetch_ack_makefile_version(f"refs/heads/{ACK_BRANCH}")
    latest_tag_ver = fetch_ack_makefile_version(f"refs/tags/{latest_monthly_tag}") if latest_monthly_tag else None

    pinned_key = parse_monthly_tag(pinned_tag)
    status = "UP_TO_DATE"
    actions = []
    notes = []

    if latest_monthly_key and pinned_key and latest_monthly_key[:2] > pinned_key[:2]:
        status = "ACTION"
        actions.append(f"gki:month:{pinned_tag}->{latest_monthly_tag}")
        notes.append(f"New monthly ACK release tag `{latest_monthly_tag}` (pinned `{pinned_tag}`).")
    if pinned_ver and latest_tag_ver and latest_tag_ver > pinned_ver:
        status = "ACTION"
        actions.append(f"gki:tag-sublevel:{pinned_ver}->{latest_tag_ver}")
        notes.append(
            f"ACK release tag `{latest_monthly_tag}` moved to Linux `{'.'.join(map(str, latest_tag_ver))}` "
            f"(pinned `{'.'.join(map(str, pinned_ver))}`)."
        )
    if pinned_ver and head_ver and head_ver > pinned_ver:
        status = "ACTION"
        actions.append(f"gki:head-sublevel:{pinned_ver}->{head_ver}")
        notes.append(
            f"ACK `{ACK_BRANCH}` HEAD moved to Linux `{'.'.join(map(str, head_ver))}` "
            f"(pinned `{'.'.join(map(str, pinned_ver))}`)."
        )
    if not actions and latest_monthly_tag and latest_monthly_tag != pinned_tag:
        status = "INFO"
        notes.append(
            f"Same-month ACK point revision `{latest_monthly_tag}` exists "
            f"(still Linux `{'.'.join(map(str, latest_tag_ver or pinned_ver or (0, 0, 0)))}`)."
        )

    return {
        "status": status,
        "pin_source": pin_source,
        "pinned_tag": pinned_tag,
        "pinned_build_id": pinned_build,
        "pinned_linux": ".".join(map(str, pinned_ver)) if pinned_ver else "unknown",
        "latest_monthly_tag": latest_monthly_tag,
        "latest_monthly_sha": latest_monthly_sha[:12],
        "latest_tag_linux": ".".join(map(str, latest_tag_ver)) if latest_tag_ver else "unknown",
        "head_linux": ".".join(map(str, head_ver)) if head_ver else "unknown",
        "latest_lts_tag": latest_lts_tag,
        "actions": actions,
        "notes": notes,
    }


def fetch_spl(repo, branch):
    url = f"https://api.github.com/repos/{repo}/contents/release/flag_values?ref={urllib.parse.quote(branch, safe='')}"
    entries = json.loads(http_get(url, headers={"Accept": "application/vnd.github+json"}).decode("utf-8"))
    dirs = sorted(e["name"] for e in entries if e.get("type") == "dir")
    for name in reversed(dirs):
        raw_url = (
            f"https://raw.githubusercontent.com/{repo}/{urllib.parse.quote(branch, safe='')}"
            f"/release/flag_values/{urllib.parse.quote(name, safe='')}/RELEASE_PLATFORM_SECURITY_PATCH.textproto"
        )
        try:
            text = http_get(raw_url).decode("utf-8", errors="replace")
        except urllib.error.HTTPError as exc:
            if exc.code == 404:
                continue
            raise
        m = re.search(r'string_value:\s*"([0-9]{4}-[0-9]{2}-[0-9]{2})"', text)
        if m:
            return m.group(1), name
    return "unknown", ""


def fetch_manifest_aosp_tag(repo, branch):
    url = f"https://raw.githubusercontent.com/{repo}/{urllib.parse.quote(branch, safe='')}/default.xml"
    root = ET.fromstring(http_get(url).decode("utf-8"))
    for el in root:
        if el.tag == "remote" and el.attrib.get("name") == "aosp":
            return strip_ref_prefix(el.attrib.get("revision", ""))
    return "unknown"


def fetch_crdroid_version():
    url = "https://raw.githubusercontent.com/crdroidandroid/android_vendor_crdroid/17.0/config/version.mk"
    text = http_get(url).decode("utf-8", errors="replace")
    m = re.search(r"^\s*CR_VERSION\s*:?=\s*([0-9]+(?:\.[0-9]+)*)", text, re.M)
    return m.group(1) if m else "unknown"


def fetch_latest_release(repo):
    url = f"https://api.github.com/repos/{repo}/releases/latest"
    data = json.loads(http_get(url, headers={"Accept": "application/vnd.github+json"}).decode("utf-8"))
    return {
        "tag": data.get("tag_name", "unknown"),
        "published_at": data.get("published_at", ""),
        "url": data.get("html_url", ""),
    }


def fetch_branch_head(repo, branch):
    url = f"https://api.github.com/repos/{repo}/commits/{urllib.parse.quote(branch, safe='')}"
    data = json.loads(http_get(url, headers={"Accept": "application/vnd.github+json"}).decode("utf-8"))
    sha = data.get("sha", "")[:12]
    date = data.get("commit", {}).get("committer", {}).get("date", "")
    msg = (data.get("commit", {}).get("message", "") or "").splitlines()[0][:80]
    return {"sha": sha, "date": date, "subject": msg}


def read_published_feeds(device_root):
    result = {"lineage_spl": None, "lineage_file": None, "crdroid_version": None, "crdroid_file": None}
    los_path = device_root / "updater/lineageos.json"
    if los_path.is_file():
        data = json.loads(los_path.read_text(encoding="utf-8"))
        if isinstance(data, list) and data:
            files = data[0].get("files") or []
            if files:
                result["lineage_spl"] = files[0].get("os_patch_level") or data[0].get("os_patch_level")
                result["lineage_file"] = files[0].get("filename")
    cr_path = device_root / "updater/crdroid.json"
    if cr_path.is_file():
        data = json.loads(cr_path.read_text(encoding="utf-8"))
        resp = data.get("response") if isinstance(data, dict) else None
        if isinstance(resp, list) and resp:
            result["crdroid_version"] = resp[0].get("version")
            result["crdroid_file"] = resp[0].get("filename")
    return result


def check_roms(device_root):
    feeds = read_published_feeds(device_root)
    los_spl, los_cfg = fetch_spl("LineageOS/android_vendor_lineage", "lineage-24.0")
    cr_spl, cr_cfg = fetch_spl("crdroidandroid/android_vendor_crdroid", "17.0")
    los_aosp = fetch_manifest_aosp_tag("LineageOS/android", "lineage-24.0")
    cr_aosp = fetch_manifest_aosp_tag("crdroidandroid/android", "17.0")
    cr_ver = fetch_crdroid_version()

    repo_heads = {}
    targets = [
        ("LineageOS/android", "lineage-24.0"),
        ("LineageOS/android_hardware_mediatek", "lineage-24.0"),
        ("LineageOS/android_device_mediatek_sepolicy_vndr", "lineage-24.0"),
        ("crdroidandroid/android", "17.0"),
    ]
    with concurrent.futures.ThreadPoolExecutor(max_workers=5) as pool:
        futs = {pool.submit(fetch_branch_head, repo, branch): f"{repo}@{branch}" for repo, branch in targets}
        gapps_fut = pool.submit(fetch_latest_release, "MindTheGapps/17.0.0-arm64")
        for fut, key in futs.items():
            try:
                repo_heads[key] = fut.result()
            except Exception as exc:
                repo_heads[key] = {"sha": "error", "date": "", "subject": str(exc)[:80]}
        try:
            gapps_release = gapps_fut.result()
        except Exception as exc:
            gapps_release = {"tag": "error", "published_at": "", "url": str(exc)[:80]}

    actions = []
    notes = []
    pub_spl = feeds["lineage_spl"]
    if pub_spl and los_spl != "unknown" and los_spl > pub_spl:
        actions.append(f"lineage:spl:{pub_spl}->{los_spl}")
        notes.append(f"LineageOS 24.0 SPL advanced to `{los_spl}` (published feed is `{pub_spl}`).")
    if pub_spl and cr_spl != "unknown" and cr_spl > pub_spl:
        actions.append(f"crdroid:spl:{pub_spl}->{cr_spl}")
        notes.append(f"crDroid 17.0 SPL advanced to `{cr_spl}` (published LineageOS baseline is `{pub_spl}`).")
    pub_cr = feeds["crdroid_version"]
    if pub_cr and cr_ver != "unknown" and cr_ver != pub_cr:
        actions.append(f"crdroid:version:{pub_cr}->{cr_ver}")
        notes.append(f"crDroid 17.0 version changed to `{cr_ver}` (published feed is `{pub_cr}`).")

    return {
        "status": "ACTION" if actions else "UP_TO_DATE",
        "published": feeds,
        "lineage_spl": los_spl,
        "lineage_release_cfg": los_cfg,
        "lineage_aosp_tag": los_aosp,
        "crdroid_spl": cr_spl,
        "crdroid_release_cfg": cr_cfg,
        "crdroid_aosp_tag": cr_aosp,
        "crdroid_version": cr_ver,
        "mindthegapps": gapps_release,
        "repo_heads": repo_heads,
        "actions": actions,
        "notes": notes,
    }


def strip_ref_prefix(rev):
    if not rev:
        return ""
    for prefix in ("refs/heads/", "refs/tags/"):
        if rev.startswith(prefix):
            return rev[len(prefix):]
    return rev


def parse_manifest(repo, branch):
    remotes = {}
    default_remote = None
    default_rev = None
    projects = {}

    def walk(xml_text):
        nonlocal default_remote, default_rev
        root = ET.fromstring(xml_text)
        for el in root:
            if el.tag == "remote":
                remotes[el.attrib["name"]] = {
                    "fetch": el.attrib.get("fetch", ""),
                    "revision": el.attrib.get("revision", ""),
                }
            elif el.tag == "default":
                default_remote = el.attrib.get("remote")
                default_rev = el.attrib.get("revision")
            elif el.tag == "include":
                inc_name = el.attrib["name"]
                inc_url = f"https://raw.githubusercontent.com/{repo}/{branch}/{inc_name}"
                walk(http_get(inc_url).decode("utf-8"))
            elif el.tag == "remove-project":
                name = el.attrib["name"]
                for p, info in list(projects.items()):
                    if info[0] == name:
                        del projects[p]
            elif el.tag == "project":
                name = el.attrib["name"]
                path = el.attrib.get("path", name)
                rem = el.attrib.get("remote", default_remote)
                rem_rev = remotes.get(rem, {}).get("revision", "")
                rev = el.attrib.get("revision") or rem_rev or default_rev or ""
                projects[path] = (name, rem, strip_ref_prefix(rev))

    root_url = f"https://raw.githubusercontent.com/{repo}/{branch}/default.xml"
    walk(http_get(root_url).decode("utf-8"))
    for local_path, (gh_repo, gh_branch) in LOCAL_MANIFEST_PROJECTS.items():
        projects[local_path] = (gh_repo, "github", gh_branch)
    return remotes, projects


def resolve_project_path(prefix, all_paths):
    best = None
    best_len = -1
    for p in all_paths:
        key = p.replace("/", "_")
        if key == prefix or prefix.startswith(key + "_"):
            if len(key) > best_len:
                best = p
                best_len = len(key)
    return best


def extract_patch_touched_files(patch_text):
    existing = set()
    created = set()
    current_old = None
    for line in patch_text.splitlines():
        if line.startswith("--- "):
            token = line[4:].split("\t", 1)[0].strip()
            current_old = token
            if token != "/dev/null":
                existing.add(token[2:] if token.startswith("a/") else token)
        elif line.startswith("+++ "):
            token = line[4:].split("\t", 1)[0].strip()
            if token != "/dev/null":
                path = token[2:] if token.startswith("b/") else token
                if current_old == "/dev/null":
                    created.add(path)
                else:
                    existing.add(path)
    return existing - created, created


def collect_flavor_patches(patch_dir, flavor):
    entries = []
    for directory in (patch_dir, patch_dir / flavor):
        if directory.is_dir():
            for p in directory.glob("*.patch"):
                entries.append((p.name, p))
    entries.sort(key=lambda item: item[0])
    groups = {}
    for name, path in entries:
        m = PATCH_NAME_RE.match(name)
        if not m:
            continue
        prefix = m.group(1)
        groups.setdefault(prefix, []).append(path)
    return groups


def fetch_raw_file(remote_fetch, repo_name, rev, rel_path):
    cache_key = (remote_fetch or "", repo_name, rev, rel_path)
    with _RAW_FILE_LOCK:
        cached = _RAW_FILE_CACHE.get(cache_key)
    if cached is not None:
        return cached
    if _is_googlesource(remote_fetch):
        base = remote_fetch.rstrip("/")
        url = (
            f"{base}/{repo_name}/+/"
            f"{urllib.parse.quote(rev, safe='/')}/{urllib.parse.quote(rel_path, safe='/')}?format=TEXT"
        )
        data = base64.b64decode(http_get(url))
    elif _is_gitlab(remote_fetch):
        base = remote_fetch.rstrip("/")
        url = (
            f"{base}/{repo_name}/-/raw/"
            f"{urllib.parse.quote(rev, safe='/')}/{urllib.parse.quote(rel_path, safe='/')}"
        )
        data = http_get(url)
    else:
        url = (
            f"https://raw.githubusercontent.com/{repo_name}/"
            f"{urllib.parse.quote(rev, safe='')}/{urllib.parse.quote(rel_path, safe='/')}"
        )
        data = http_get(url)
    with _RAW_FILE_LOCK:
        _RAW_FILE_CACHE[cache_key] = data
    return data


def test_project_patch_series(flavor, proj_path, remote_fetch, gh_repo, gh_branch, patch_paths):
    needed = set()
    created_in_series = set()
    for pp in patch_paths:
        existing, created = extract_patch_touched_files(pp.read_text(encoding="utf-8", errors="replace"))
        needed.update(existing - created_in_series)
        created_in_series.update(created)

    fetched = {}
    fetch_errors = {}
    workers = 2 if _is_googlesource(remote_fetch) else 8
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        futs = {pool.submit(fetch_raw_file, remote_fetch, gh_repo, gh_branch, rel): rel for rel in sorted(needed)}
        for fut, rel in futs.items():
            try:
                fetched[rel] = fut.result()
            except urllib.error.HTTPError as exc:
                if exc.code == 404:
                    fetch_errors[rel] = f"404 not found at {gh_repo}@{gh_branch}:{rel}"
                else:
                    fetch_errors[rel] = f"HTTP {exc.code} fetching {gh_repo}@{gh_branch}:{rel}"
            except Exception as exc:
                fetch_errors[rel] = str(exc)

    results = []
    if fetch_errors:
        detail = "; ".join(f"{k}: {v}" for k, v in sorted(fetch_errors.items()))
        for pp in patch_paths:
            results.append({
                "flavor": flavor,
                "project": proj_path,
                "upstream": f"{gh_repo}@{gh_branch}",
                "patch": pp.name,
                "status": "CONFLICT",
                "detail": detail,
            })
        return results

    with tempfile.TemporaryDirectory(prefix="upstream-watch-patch-") as tmp:
        repo_dir = Path(tmp)
        subprocess.run(["git", "init", "-q"], cwd=repo_dir, check=True)
        for rel, content in fetched.items():
            dest = repo_dir / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(content)
        subprocess.run(["git", "add", "."], cwd=repo_dir, check=True)
        env = {
            **os.environ,
            "GIT_AUTHOR_NAME": "upstream-watch",
            "GIT_AUTHOR_EMAIL": "upstream-watch@localhost",
            "GIT_COMMITTER_NAME": "upstream-watch",
            "GIT_COMMITTER_EMAIL": "upstream-watch@localhost",
        }
        subprocess.run(["git", "commit", "-q", "-m", "base"], cwd=repo_dir, env=env, check=True)

        series_broken = False
        for pp in patch_paths:
            if series_broken:
                results.append({
                    "flavor": flavor,
                    "project": proj_path,
                    "upstream": f"{gh_repo}@{gh_branch}",
                    "patch": pp.name,
                    "status": "SKIPPED",
                    "detail": "blocked by earlier conflict in same project series",
                })
                continue
            proc = subprocess.run(
                ["git", "apply", "--whitespace=nowarn", str(pp)],
                cwd=repo_dir,
                capture_output=True,
                text=True,
            )
            if proc.returncode == 0:
                results.append({
                    "flavor": flavor,
                    "project": proj_path,
                    "upstream": f"{gh_repo}@{gh_branch}",
                    "patch": pp.name,
                    "status": "OK",
                    "detail": "",
                })
            else:
                series_broken = True
                err_lines = [ln.strip() for ln in proc.stderr.splitlines() if ln.strip()]
                results.append({
                    "flavor": flavor,
                    "project": proj_path,
                    "upstream": f"{gh_repo}@{gh_branch}",
                    "patch": pp.name,
                    "status": "CONFLICT",
                    "detail": " | ".join(err_lines[:4]) or f"git apply exited {proc.returncode}",
                })
    return results


def check_patches(device_root):
    patch_dir = device_root / "patches"
    if not patch_dir.is_dir():
        return {"status": "UP_TO_DATE", "total": 0, "ok": 0, "conflicts": [], "skipped": [], "actions": []}

    all_results = []
    for flavor, (manifest_repo, manifest_branch) in MANIFEST_SOURCES.items():
        remotes, projects = parse_manifest(manifest_repo, manifest_branch)
        groups = collect_flavor_patches(patch_dir, flavor)
        all_paths = list(projects.keys())
        by_project = {}
        unresolved = []
        for prefix, pfiles in sorted(groups.items()):
            resolved = resolve_project_path(prefix, all_paths)
            if not resolved:
                unresolved.append((prefix, pfiles))
                continue
            by_project.setdefault(resolved, []).extend(pfiles)

        for prefix, pfiles in unresolved:
            for pp in pfiles:
                all_results.append({
                    "flavor": flavor,
                    "project": prefix,
                    "upstream": f"{manifest_repo}@{manifest_branch}",
                    "patch": pp.name,
                    "status": "CONFLICT",
                    "detail": f"project prefix '{prefix}' not found in {manifest_repo}@{manifest_branch}",
                })

        tasks = []
        for proj_path, pfiles in sorted(by_project.items()):
            pfiles.sort(key=lambda p: p.name)
            gh_repo, rem_name, gh_branch = projects[proj_path]
            remote_fetch = remotes.get(rem_name, {}).get("fetch", "")
            tasks.append((flavor, proj_path, remote_fetch, gh_repo, gh_branch, pfiles))

        with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
            futs = [pool.submit(test_project_patch_series, *t) for t in tasks]
            for fut in futs:
                all_results.extend(fut.result())

    conflicts = [r for r in all_results if r["status"] == "CONFLICT"]
    skipped = [r for r in all_results if r["status"] == "SKIPPED"]
    ok_count = sum(r["status"] == "OK" for r in all_results)
    actions = [f"patch:{r['flavor']}:{r['patch']}" for r in conflicts]
    return {
        "status": "ACTION" if conflicts else "UP_TO_DATE",
        "total": len(all_results),
        "ok": ok_count,
        "conflicts": conflicts,
        "skipped": skipped,
        "actions": sorted(actions),
    }


def build_fingerprint(action_items):
    canonical = "\n".join(sorted(set(action_items)))
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def render_markdown(gki, roms, patches, action_items, fingerprint):
    today = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    lines = [
        "## MindOne Upstream Watch Report",
        "",
        f"Checked: `{today}`",
        "",
        "### Summary",
        "",
        "| Component | Status | Current / Pinned | Upstream |",
        "|---|---|---|---|",
        (
            f"| **Google ACK / GKI 6.18** | `{gki['status']}` | "
            f"`{gki['pinned_tag']}` (Linux `{gki['pinned_linux']}`, CI `{gki['pinned_build_id']}`) | "
            f"`{gki['latest_monthly_tag']}` (Linux `{gki['latest_tag_linux']}`), "
            f"HEAD `{gki['head_linux']}`, LTS `{gki['latest_lts_tag']}` |"
        ),
        (
            f"| **LineageOS 24.0** | `{'ACTION' if any(a.startswith('lineage:') for a in roms['actions']) else 'UP_TO_DATE'}` | "
            f"SPL `{roms['published']['lineage_spl'] or 'unknown'}` | "
            f"SPL `{roms['lineage_spl']}` (`{roms['lineage_aosp_tag']}`) |"
        ),
        (
            f"| **crDroid 17.0** | `{'ACTION' if any(a.startswith('crdroid:') for a in roms['actions']) else 'UP_TO_DATE'}` | "
            f"v`{roms['published']['crdroid_version'] or 'unknown'}` | "
            f"v`{roms['crdroid_version']}`, SPL `{roms['crdroid_spl']}` (`{roms['crdroid_aosp_tag']}`) |"
        ),
        (
            f"| **MindTheGapps 17.0** | `INFO` | optional companion | "
            f"`{roms['mindthegapps']['tag']}` (`{roms['mindthegapps']['published_at'][:10]}`) |"
        ),
        (
            f"| **ROM Patches (LineageOS + crDroid)** | `{patches['status']}` | "
            f"`{patches['total']}` flavor-patch checks | "
            f"`{patches['ok']}` OK, `{len(patches['conflicts'])}` conflict, `{len(patches['skipped'])}` skipped |"
        ),
        "",
    ]

    all_notes = gki["notes"] + roms["notes"]
    if all_notes or patches["conflicts"]:
        lines.append("### Action Items & Notices")
        lines.append("")
        for note in all_notes:
            lines.append(f"- {note}")
        for conflict in patches["conflicts"]:
            lines.append(
                f"- Patch conflict (`{conflict['flavor']}` / `{conflict['upstream']}`): "
                f"`{conflict['patch']}` — `{conflict['detail']}`"
            )
        lines.append("")

    lines.append("<details>")
    lines.append("<summary>Tracked upstream branch HEADs</summary>")
    lines.append("")
    lines.append("| Repository | HEAD | Date | Subject |")
    lines.append("|---|---|---|---|")
    for repo_ref, info in sorted(roms["repo_heads"].items()):
        lines.append(f"| `{repo_ref}` | `{info['sha']}` | `{info['date']}` | {info['subject']} |")
    lines.append("")
    lines.append("</details>")
    lines.append("")
    lines.append(f"<!-- upstream-watch-fingerprint: {fingerprint} -->")
    return "\n".join(lines) + "\n"


def ensure_label(github_repo):
    try:
        github_api("GET", f"/repos/{github_repo}/labels/{urllib.parse.quote(LABEL_NAME, safe='')}")
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            github_api(
                "POST",
                f"/repos/{github_repo}/labels",
                {"name": LABEL_NAME, "color": LABEL_COLOR, "description": LABEL_DESC},
            )
        else:
            raise


def find_open_tracker_issue(github_repo):
    q = urllib.parse.urlencode({"state": "open", "labels": LABEL_NAME, "per_page": "5"})
    issues = github_api("GET", f"/repos/{github_repo}/issues?{q}")
    for issue in issues:
        if "pull_request" not in issue:
            return issue
    return None


def sync_github_issue(github_repo, report_md, action_items, fingerprint, force_issue=False):
    ensure_label(github_repo)
    existing = find_open_tracker_issue(github_repo)
    today = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")

    if not action_items and not force_issue:
        if existing:
            num = existing["number"]
            github_api(
                "POST",
                f"/repos/{github_repo}/issues/{num}/comments",
                {"body": f"All upstream watch checks are now green as of `{today}`.\n\n{report_md}"},
            )
            github_api("PATCH", f"/repos/{github_repo}/issues/{num}", {"state": "closed"})
            return f"closed tracker issue #{num}"
        return "no action items; silent run"

    if existing:
        num = existing["number"]
        m = FINGERPRINT_RE.search(existing.get("body") or "")
        prev_fp = m.group(1) if m else ""
        if prev_fp == fingerprint and not force_issue:
            return f"unchanged fingerprint on open issue #{num}; skipped notification"
        github_api(
            "PATCH",
            f"/repos/{github_repo}/issues/{num}",
            {"title": f"Upstream updates detected ({today})", "body": report_md},
        )
        github_api(
            "POST",
            f"/repos/{github_repo}/issues/{num}/comments",
            {"body": f"Upstream watch state changed on `{today}`:\n\n" + "\n".join(f"- `{a}`" for a in action_items)},
        )
        return f"updated and commented on issue #{num}"

    created = github_api(
        "POST",
        f"/repos/{github_repo}/issues",
        {
            "title": f"Upstream updates detected ({today})" if action_items else f"Upstream watch snapshot ({today})",
            "body": report_md,
            "labels": [LABEL_NAME],
        },
    )
    return f"created issue #{created['number']}"


def main():
    parser = argparse.ArgumentParser(
        description="Check Google ACK/GKI 6.18, LineageOS 24.0, crDroid 17.0, and ROM patch compatibility"
    )
    parser.add_argument("--device-root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--kernel-repo", default="")
    parser.add_argument("--kernel-branch", default=ACK_BRANCH)
    parser.add_argument("--kernel-gki-base", default="")
    parser.add_argument("--github-repo", default="")
    parser.add_argument("--skip-patches", action="store_true")
    parser.add_argument("--force-issue", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--json-out", type=Path)
    args = parser.parse_args()

    device_root = args.device_root.resolve()
    gki = check_gki(args.kernel_repo, args.kernel_branch, args.kernel_gki_base)
    roms = check_roms(device_root)
    if args.skip_patches:
        patches = {"status": "SKIPPED", "total": 0, "ok": 0, "conflicts": [], "skipped": [], "actions": []}
    else:
        patches = check_patches(device_root)

    action_items = sorted(set(gki["actions"] + roms["actions"] + patches["actions"]))
    fingerprint = build_fingerprint(action_items)
    report_md = render_markdown(gki, roms, patches, action_items, fingerprint)

    summary_path = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary_path:
        with open(summary_path, "a", encoding="utf-8") as fh:
            fh.write(report_md)

    if args.json_out:
        args.json_out.write_text(
            json.dumps(
                {
                    "gki": gki,
                    "roms": roms,
                    "patches": patches,
                    "action_items": action_items,
                    "fingerprint": fingerprint,
                },
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )

    print(report_md)

    if args.github_repo and not args.dry_run:
        outcome = sync_github_issue(
            args.github_repo,
            report_md,
            action_items,
            fingerprint,
            force_issue=args.force_issue,
        )
        print(f"GitHub issue sync: {outcome}")
    elif args.dry_run:
        print(f"Dry run complete: {len(action_items)} action item(s), fingerprint={fingerprint[:12]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
