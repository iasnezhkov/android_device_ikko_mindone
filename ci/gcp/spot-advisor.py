#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 MindOne Contributors
# SPDX-License-Identifier: Apache-2.0

import argparse
import concurrent.futures
import datetime
import json
import math
import subprocess
import sys
import urllib.error
import urllib.request
from zoneinfo import ZoneInfo

REGION_INFO = {
    "us-central1": {"tz": "America/Chicago", "zones": ["us-central1-a", "us-central1-b", "us-central1-c", "us-central1-f"], "price_mult": 1.00},
    "us-west1": {"tz": "America/Los_Angeles", "zones": ["us-west1-a", "us-west1-b", "us-west1-c"], "price_mult": 1.00},
    "us-east1": {"tz": "America/New_York", "zones": ["us-east1-b", "us-east1-c", "us-east1-d"], "price_mult": 1.00},
    "us-east4": {"tz": "America/New_York", "zones": ["us-east4-a", "us-east4-b", "us-east4-c"], "price_mult": 1.12},
    "europe-west4": {"tz": "Europe/Amsterdam", "zones": ["europe-west4-a", "europe-west4-b", "europe-west4-c"], "price_mult": 1.10},
    "europe-west1": {"tz": "Europe/Brussels", "zones": ["europe-west1-b", "europe-west1-c", "europe-west1-d"], "price_mult": 1.10},
    "asia-northeast1": {"tz": "Asia/Tokyo", "zones": ["asia-northeast1-a", "asia-northeast1-b", "asia-northeast1-c"], "price_mult": 1.25},
    "asia-southeast1": {"tz": "Asia/Singapore", "zones": ["asia-southeast1-a", "asia-southeast1-b", "asia-southeast1-c"], "price_mult": 1.20},
}

BASE_DURATIONS_MIN = {
    "kernel_only": {"hot": 14, "cold": 25},
    "rom_only": {"hot": 88, "cold": 145},
    "kernel_and_rom": {"hot": 102, "cold": 160},
    "both": {"hot": 165, "cold": 220},
}

MACHINE_PROFILES = {
    "c2d-standard-32": {"speed_mult": 1.00, "std_usd_hr": 1.45, "spot_usd_hr": 0.47},
    "c3-standard-22": {"speed_mult": 1.20, "std_usd_hr": 1.22, "spot_usd_hr": 0.40},
    "n2-standard-32": {"speed_mult": 1.06, "std_usd_hr": 1.56, "spot_usd_hr": 0.50},
    "n2d-standard-32": {"speed_mult": 1.06, "std_usd_hr": 1.39, "spot_usd_hr": 0.45},
}

URGENCY_LIMITS = {
    "urgent": {"max_preempt": 0.22, "min_savings_usd": 0.35},
    "normal": {"max_preempt": 0.35, "min_savings_usd": 0.15},
    "budget": {"max_preempt": 0.50, "min_savings_usd": 0.05},
}

CCACHE_OBJECTS = {
    "lineage": "ccache/los24-mindone.tar.zst",
    "crdroid": "ccache/crdroid13-mindone.tar.zst",
}


def run_cmd(cmd: list[str], timeout: int = 15) -> tuple[int, str, str]:
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    return proc.returncode, proc.stdout.strip(), proc.stderr.strip()


def detect_gcp_project(explicit: str) -> str:
    if explicit:
        return explicit
    rc, out, _ = run_cmd(["gcloud", "config", "get-value", "project"])
    if rc == 0 and out and out != "(unset)":
        return out
    return "mindone-ci"


def get_access_token() -> str:
    rc, out, err = run_cmd(["gcloud", "auth", "print-access-token"])
    if rc != 0 or not out:
        raise RuntimeError(f"gcloud auth print-access-token failed: {err}")
    return out


def detect_cache_state(cache_arg: str, rom_flavor: str, assets_bucket: str, offline: bool) -> tuple[str, str]:
    if cache_arg in ("hot", "cold"):
        return cache_arg, f"explicit:{cache_arg}"
    if offline:
        return "hot", "offline-default:hot"
    targets = [CCACHE_OBJECTS["lineage"], CCACHE_OBJECTS["crdroid"]] if rom_flavor == "both" else [CCACHE_OBJECTS[rom_flavor]]
    present = []
    for obj in targets:
        rc, out, _ = run_cmd(["gcloud", "storage", "ls", "-l", f"gs://{assets_bucket}/{obj}"], timeout=20)
        if rc == 0 and obj in out:
            present.append(obj)
    if len(present) == len(targets):
        return "hot", f"gcs-found:{','.join(present)}"
    if present:
        return "hot", f"gcs-partial:{','.join(present)}"
    return "cold", f"gcs-missing:{','.join(targets)}"


def parse_uptime_seconds(raw: str | None) -> int | None:
    if not raw or not isinstance(raw, str):
        return None
    if raw.endswith("s"):
        try:
            return int(float(raw[:-1]))
        except ValueError:
            return None
    return None


def query_capacity_advice(project: str, region: str, zone: str, machine_type: str, token: str) -> dict:
    url = f"https://compute.googleapis.com/compute/beta/projects/{project}/regions/{region}/advice/capacity"
    payload = {
        "instanceProperties": {"scheduling": {"provisioningModel": "SPOT"}},
        "instanceFlexibilityPolicy": {"instanceSelections": {"s1": {"machineTypes": [machine_type]}}},
        "size": 1,
        "distributionPolicy": {
            "targetShape": "ANY_SINGLE_ZONE",
            "zones": [{"zone": f"zones/{zone}"}],
        },
    }
    req = urllib.request.Request(
        url,
        data=json.dumps(payload).encode("utf-8"),
        headers={"Authorization": f"Bearer {token}", "Content-Type": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=12) as resp:
            data = json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        body = exc.read().decode("utf-8", errors="replace")[:200]
        return {"zone": zone, "api_ok": False, "error": f"HTTP {exc.code}: {body}", "obtainability": None, "estimated_uptime_sec": None}
    except Exception as exc:
        return {"zone": zone, "api_ok": False, "error": str(exc), "obtainability": None, "estimated_uptime_sec": None}

    recs = data.get("recommendations") or []
    if not recs:
        return {"zone": zone, "api_ok": True, "obtainability": 0.0, "estimated_uptime_sec": 0}
    scores = recs[0].get("scores") or {}
    obt = scores.get("obtainability")
    up_sec = parse_uptime_seconds(scores.get("estimatedUptime"))
    return {
        "zone": zone,
        "api_ok": True,
        "obtainability": float(obt) if obt is not None else 0.0,
        "estimated_uptime_sec": up_sec if up_sec is not None else 0,
    }


def local_time_multiplier(dt_local: datetime.datetime) -> tuple[float, str]:
    if dt_local.weekday() >= 5:
        return 0.65, "weekend"
    h = dt_local.hour
    if 0 <= h < 6:
        return 0.70, "local-night"
    if 6 <= h < 8 or 21 <= h < 24:
        return 0.95, "off-peak"
    if 8 <= h < 9 or 18 <= h < 21:
        return 1.15, "shoulder"
    return 1.45, "business-peak"


def base_hazard_from_api(api_row: dict) -> tuple[float, str]:
    if not api_row.get("api_ok"):
        return 0.18, "prior-no-api"
    obt = api_row.get("obtainability") or 0.0
    up_sec = api_row.get("estimated_uptime_sec") or 0
    if obt < 0.4:
        return 1.20, "api-scarce"
    if up_sec >= 3600:
        if obt >= 0.85:
            return 0.08, "api-green"
        if obt >= 0.60:
            return 0.14, "api-ok"
        return 0.24, "api-tight"
    if up_sec >= 600:
        return 0.38 if obt >= 0.70 else 0.55, "api-amber"
    return 0.95, "api-red"


def compute_window_metrics(
    now_utc: datetime.datetime,
    duration_min: float,
    region_tz_name: str,
    api_row: dict,
) -> dict:
    tz = ZoneInfo(region_tz_name)
    pt_tz = ZoneInfo("America/Los_Angeles")
    base_rate, api_tier = base_hazard_from_api(api_row)

    step_min = 15.0
    steps = max(1, int(math.ceil(duration_min / step_min)))
    slice_min = duration_min / steps
    slice_hr = slice_min / 60.0

    total_hazard = 0.0
    mult_sum = 0.0
    labels = []
    crosses_midnight_pt = False
    crosses_midnight_utc = False
    prev_pt_date = now_utc.astimezone(pt_tz).date()
    prev_utc_date = now_utc.date()

    for i in range(steps):
        mid_utc = now_utc + datetime.timedelta(minutes=(i + 0.5) * slice_min)
        mid_local = mid_utc.astimezone(tz)
        mult, label = local_time_multiplier(mid_local)
        mult_sum += mult
        total_hazard += base_rate * mult * slice_hr
        if label not in labels:
            labels.append(label)
        cur_pt_date = mid_utc.astimezone(pt_tz).date()
        cur_utc_date = mid_utc.date()
        if cur_pt_date != prev_pt_date:
            crosses_midnight_pt = True
            prev_pt_date = cur_pt_date
        if cur_utc_date != prev_utc_date:
            crosses_midnight_utc = True
            prev_utc_date = cur_utc_date

    if crosses_midnight_pt:
        total_hazard += 0.03
    if crosses_midnight_utc:
        total_hazard += 0.02

    p_preempt = min(0.95, max(0.02, 1.0 - math.exp(-total_hazard)))
    avg_time_mult = mult_sum / steps
    return {
        "api_tier": api_tier,
        "base_hazard_hr": round(base_rate, 3),
        "avg_time_mult": round(avg_time_mult, 2),
        "window_labels": labels,
        "crosses_midnight_pt": crosses_midnight_pt,
        "crosses_midnight_utc": crosses_midnight_utc,
        "p_preempt": round(p_preempt, 3),
        "p_success": round(1.0 - p_preempt, 3),
    }


def next_optimal_window(now_utc: datetime.datetime, region_tz_name: str, display_tz_name: str) -> dict:
    reg_tz = ZoneInfo(region_tz_name)
    disp_tz = ZoneInfo(display_tz_name)
    reg_now = now_utc.astimezone(reg_tz)
    if reg_now.weekday() >= 5 or (0 <= reg_now.hour < 6):
        start_reg = reg_now
        end_reg = reg_now.replace(hour=6, minute=0, second=0, microsecond=0)
        if end_reg <= start_reg:
            end_reg = start_reg + datetime.timedelta(hours=6)
        in_window = True
    else:
        next_day = reg_now.date() + datetime.timedelta(days=1)
        start_reg = datetime.datetime(next_day.year, next_day.month, next_day.day, 0, 0, tzinfo=reg_tz)
        end_reg = datetime.datetime(next_day.year, next_day.month, next_day.day, 6, 0, tzinfo=reg_tz)
        in_window = False
    return {
        "currently_optimal": in_window,
        "region_local_now": reg_now.strftime("%Y-%m-%d %H:%M %Z (%a)"),
        "window_region": f"{start_reg.strftime('%H:%M')}–{end_reg.strftime('%H:%M %Z')}",
        "window_display": f"{start_reg.astimezone(disp_tz).strftime('%H:%M')}–{end_reg.astimezone(disp_tz).strftime('%H:%M %Z')}",
    }


def estimate_duration_min(build_mode: str, cache_state: str, machine_type: str, override_min: float | None) -> float:
    if override_min is not None:
        return float(override_min)
    base = BASE_DURATIONS_MIN[build_mode][cache_state]
    speed = MACHINE_PROFILES[machine_type]["speed_mult"]
    return round(base * speed, 1)


def evaluate_build(
    now_utc: datetime.datetime,
    region: str,
    machine_type: str,
    build_mode: str,
    cache_state: str,
    duration_min: float,
    urgency: str,
    zone_api_rows: list[dict],
    display_tz_name: str = "Asia/Tokyo",
) -> dict:
    reg = REGION_INFO[region]
    mprof = MACHINE_PROFILES[machine_type]
    pmult = reg["price_mult"]
    rate_std = mprof["std_usd_hr"] * pmult
    rate_spot = mprof["spot_usd_hr"] * pmult
    t_hr = duration_min / 60.0
    cost_std = rate_std * t_hr
    cost_spot_win = rate_spot * t_hr

    scored_zones = []
    for row in zone_api_rows:
        wm = compute_window_metrics(now_utc, duration_min, reg["tz"], row)
        p_pre = wm["p_preempt"]
        p_ok = wm["p_success"]
        exp_cost_spot = cost_spot_win * p_ok + (0.55 * cost_spot_win + cost_std) * p_pre
        exp_savings = cost_std - exp_cost_spot
        exp_time_min = duration_min + p_pre * (0.55 * duration_min)
        scored_zones.append({
            "zone": row["zone"],
            "api_ok": row.get("api_ok", False),
            "obtainability": row.get("obtainability"),
            "estimated_uptime_sec": row.get("estimated_uptime_sec"),
            "error": row.get("error"),
            **wm,
            "expected_cost_spot_then_std_usd": round(exp_cost_spot, 2),
            "expected_savings_usd": round(exp_savings, 2),
            "expected_time_spot_min": round(exp_time_min, 1),
        })

    scored_zones.sort(
        key=lambda z: (
            1 if (z["api_ok"] and (z["estimated_uptime_sec"] or 0) >= 3600 and (z["obtainability"] or 0) >= 0.7) else 0,
            z["estimated_uptime_sec"] or 0,
            z["obtainability"] or 0.0,
            -z["p_preempt"],
        ),
        reverse=True,
    )
    best = scored_zones[0]
    limits = URGENCY_LIMITS[urgency]
    reasons = []
    recommend_standard = False

    if best["api_ok"]:
        if (best["obtainability"] or 0.0) < 0.7:
            recommend_standard = True
            reasons.append(f"low obtainability ({best['obtainability']:.2f} < 0.70)")
        if (best["estimated_uptime_sec"] or 0) < 3600 and duration_min >= 45:
            recommend_standard = True
            reasons.append(f"short estimatedUptime ({best['estimated_uptime_sec']}s) for {duration_min:.0f}m build")
    if best["p_preempt"] > limits["max_preempt"]:
        recommend_standard = True
        reasons.append(f"preemption risk {best['p_preempt']*100:.0f}% > {limits['max_preempt']*100:.0f}% ({urgency} limit)")
    if best["expected_savings_usd"] < limits["min_savings_usd"]:
        recommend_standard = True
        reasons.append(f"expected net savings ${best['expected_savings_usd']:.2f} < ${limits['min_savings_usd']:.2f}")
    if cache_state == "cold" and duration_min >= 130 and best["avg_time_mult"] >= 1.25:
        recommend_standard = True
        reasons.append(f"cold-cache {duration_min:.0f}m build during business peak ({best['avg_time_mult']}x)")

    rec_model = "STANDARD" if recommend_standard else "SPOT"
    if not reasons:
        reasons.append(
            f"best zone {best['zone']} has {best['p_success']*100:.0f}% est. completion and ${best['expected_savings_usd']:.2f} expected savings"
        )

    return {
        "timestamp_utc": now_utc.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "region": region,
        "region_tz": reg["tz"],
        "machine_type": machine_type,
        "build_mode": build_mode,
        "cache_state": cache_state,
        "estimated_duration_min": duration_min,
        "urgency": urgency,
        "recommendation": rec_model,
        "best_zone": best["zone"],
        "reasons": reasons,
        "cost_standard_usd": round(cost_std, 2),
        "cost_spot_clean_usd": round(cost_spot_win, 2),
        "best_zone_summary": best,
        "optimal_window": next_optimal_window(now_utc, reg["tz"], display_tz_name),
        "zones": scored_zones,
    }


def format_report(result: dict, rom_flavor: str, cache_source: str, fx_jpy: float) -> str:
    best = result["best_zone_summary"]
    opt = result["optimal_window"]
    lines = [
        f"GCP Spot Advisor — {result['region']} ({opt['region_local_now']})",
        f"Build: mode={result['build_mode']} flavor={rom_flavor} machine={result['machine_type']} cache={result['cache_state']} ({cache_source}) est={result['estimated_duration_min']:.0f} min urgency={result['urgency']}",
        f"Recommendation: {result['recommendation']} (best zone: {result['best_zone']})",
        f"Reasons: {'; '.join(result['reasons'])}",
        (
            f"Economics (est.): STANDARD ~${result['cost_standard_usd']:.2f} (~¥{result['cost_standard_usd']*fx_jpy:.0f}) | "
            f"SPOT clean ~${result['cost_spot_clean_usd']:.2f} (~¥{result['cost_spot_clean_usd']*fx_jpy:.0f}) | "
            f"E[SPOT+fallback] ~${best['expected_cost_spot_then_std_usd']:.2f} "
            f"(net save ~${best['expected_savings_usd']:.2f} / ¥{best['expected_savings_usd']*fx_jpy:.0f}, "
            f"E[time] ~{best['expected_time_spot_min']:.0f}m)"
        ),
        (
            f"Optimal Spot window ({result['region']}): {opt['window_display']} ({opt['window_region']}) "
            f"[{'IN WINDOW NOW' if opt['currently_optimal'] else 'WAIT / USE STANDARD'}]"
        ),
        "",
        f"{'ZONE':16s} {'API':9s} {'OBT':5s} {'UPTIME':7s} {'TIME_X':6s} {'P(FAIL)':8s} {'P(OK)':7s} {'E[SPOT]':8s}",
    ]
    for z in result["zones"]:
        obt_s = f"{z['obtainability']:.2f}" if z["obtainability"] is not None else "n/a"
        up_s = f"{z['estimated_uptime_sec']}s" if z["estimated_uptime_sec"] is not None else "n/a"
        lines.append(
            f"{z['zone']:16s} {z['api_tier']:9s} {obt_s:5s} {up_s:7s} {z['avg_time_mult']:5.2f}x "
            f"{z['p_preempt']*100:6.1f}%  {z['p_success']*100:5.1f}%  ${z['expected_cost_spot_then_std_usd']:6.2f}"
        )
    return "\n".join(lines)


def run_self_test() -> None:
    night_utc = datetime.datetime(2026, 12, 14, 7, 0, tzinfo=datetime.timezone.utc)
    peak_utc = datetime.datetime(2026, 12, 14, 17, 0, tzinfo=datetime.timezone.utc)

    green_rows = [
        {"zone": "us-central1-a", "api_ok": True, "obtainability": 0.9, "estimated_uptime_sec": 3600},
        {"zone": "us-central1-b", "api_ok": True, "obtainability": 0.9, "estimated_uptime_sec": 600},
        {"zone": "us-central1-c", "api_ok": True, "obtainability": 0.9, "estimated_uptime_sec": 3600},
    ]
    r_hot_night = evaluate_build(night_utc, "us-central1", "c2d-standard-32", "rom_only", "hot", 88.0, "normal", green_rows)
    assert r_hot_night["recommendation"] == "SPOT", r_hot_night
    assert r_hot_night["best_zone"] in ("us-central1-a", "us-central1-c")
    assert r_hot_night["best_zone_summary"]["p_preempt"] < 0.20, r_hot_night["best_zone_summary"]

    amber_rows = [
        {"zone": "us-central1-a", "api_ok": True, "obtainability": 0.9, "estimated_uptime_sec": 600},
        {"zone": "us-central1-b", "api_ok": True, "obtainability": 0.5, "estimated_uptime_sec": 60},
    ]
    r_amber = evaluate_build(night_utc, "us-central1", "c2d-standard-32", "rom_only", "hot", 88.0, "normal", amber_rows)
    assert r_amber["recommendation"] == "STANDARD", r_amber

    r_cold_peak = evaluate_build(peak_utc, "us-central1", "c2d-standard-32", "rom_only", "cold", 145.0, "normal", green_rows)
    assert r_cold_peak["recommendation"] == "STANDARD", r_cold_peak

    r_kernel_peak = evaluate_build(peak_utc, "us-central1", "c2d-standard-32", "kernel_only", "hot", 14.0, "normal", amber_rows)
    assert r_kernel_peak["recommendation"] == "SPOT", r_kernel_peak

    r_urgent_both = evaluate_build(peak_utc, "us-central1", "c2d-standard-32", "both", "hot", 165.0, "urgent", green_rows)
    assert r_urgent_both["recommendation"] == "STANDARD", r_urgent_both

    out = format_report(r_hot_night, "crdroid", "self-test", 155.0)
    assert "Recommendation: SPOT" in out
    print("PASS spot-advisor self-test (5/5 scenarios verified)")


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Pre-flight GCP Spot vs STANDARD advisor using live Compute Capacity Advisor API, build duration, regional local time, and expected retry cost."
    )
    ap.add_argument("--build-mode", choices=tuple(BASE_DURATIONS_MIN.keys()), default="rom_only")
    ap.add_argument("--rom-flavor", choices=("lineage", "crdroid", "both"), default="lineage")
    ap.add_argument("--cache", choices=("auto", "hot", "cold"), default="auto")
    ap.add_argument("--duration-min", type=float, default=None, help="Override estimated build duration in minutes")
    ap.add_argument("--machine-type", choices=tuple(MACHINE_PROFILES.keys()), default="c2d-standard-32")
    ap.add_argument("--region", choices=tuple(REGION_INFO.keys()), default="us-central1")
    ap.add_argument("--zones", default="", help="Comma-separated zone list override")
    ap.add_argument("--project", default="")
    ap.add_argument("--assets-bucket", default="mindone-ci-assets")
    ap.add_argument("--urgency", choices=tuple(URGENCY_LIMITS.keys()), default="normal")
    ap.add_argument("--display-tz", default="Asia/Tokyo")
    ap.add_argument("--fx-jpy", type=float, default=155.0)
    ap.add_argument("--offline", action="store_true", help="Skip live GCP API calls and use schedule/duration model only")
    ap.add_argument("--json", action="store_true", help="Emit JSON output")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()

    if args.self_test:
        run_self_test()
        return 0

    if args.rom_flavor == "both" and args.build_mode == "rom_only":
        args.build_mode = "both"

    now_utc = datetime.datetime.now(datetime.timezone.utc)
    cache_state, cache_source = detect_cache_state(args.cache, args.rom_flavor, args.assets_bucket, args.offline)
    duration_min = estimate_duration_min(args.build_mode, cache_state, args.machine_type, args.duration_min)
    zones = [z.strip() for z in args.zones.split(",") if z.strip()] if args.zones else list(REGION_INFO[args.region]["zones"])

    if args.offline:
        api_rows = [{"zone": z, "api_ok": False, "obtainability": None, "estimated_uptime_sec": None} for z in zones]
    else:
        project = detect_gcp_project(args.project)
        token = get_access_token()
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(zones)) as pool:
            api_rows = list(pool.map(lambda z: query_capacity_advice(project, args.region, z, args.machine_type, token), zones))

    result = evaluate_build(
        now_utc=now_utc,
        region=args.region,
        machine_type=args.machine_type,
        build_mode=args.build_mode,
        cache_state=cache_state,
        duration_min=duration_min,
        urgency=args.urgency,
        zone_api_rows=api_rows,
        display_tz_name=args.display_tz,
    )
    result["cache_source"] = cache_source
    result["rom_flavor"] = args.rom_flavor

    if args.json:
        print(json.dumps(result, indent=2))
    else:
        print(format_report(result, args.rom_flavor, cache_source, args.fx_jpy))
    return 0


if __name__ == "__main__":
    sys.exit(main())
