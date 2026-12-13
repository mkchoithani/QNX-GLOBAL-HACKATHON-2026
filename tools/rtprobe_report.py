#!/usr/bin/env python3
"""rtprobe_report - turn rtprobe JSON results into a report or a CI gate.

    rtprobe_report.py idle.json load.json -o report.html
    rtprobe_report.py run.json --budget timer:p999=50 --budget msg:max=20
    rtprobe_report.py run.json --markdown >> "$GITHUB_STEP_SUMMARY"

Several files are compared side by side: each test gets one latency CDF with a
line per file, so "idle vs. under load" or "QNX vs. Linux" reads at a glance.

Exit status: 0 = all budgets met, 1 = a budget was exceeded, 2 = bad input.
Standard library only, so it runs on any host with Python 3.8+.
"""
from __future__ import annotations

import argparse
import html
import json
import math
import sys
from dataclasses import dataclass
from pathlib import Path

METRICS = {
    "min": "min_ns",
    "p50": "p50_ns",
    "p90": "p90_ns",
    "p99": "p99_ns",
    "p999": "p999_ns",
    "p9999": "p9999_ns",
    "max": "max_ns",
    "mean": "mean_ns",
}

PALETTE = ["#2563eb", "#dc2626", "#059669", "#d97706", "#7c3aed", "#0891b2", "#db2777"]


class ReportError(Exception):
    pass


@dataclass
class Budget:
    test: str
    metric: str
    limit_us: float

    @classmethod
    def parse(cls, text: str) -> "Budget":
        try:
            lhs, limit = text.split("=", 1)
            test, metric = lhs.split(":", 1)
            limit_us = float(limit)
        except ValueError:
            raise ReportError(f"bad budget '{text}', expected TEST:METRIC=MICROSECONDS")
        if metric not in METRICS:
            raise ReportError(f"bad metric '{metric}' in '{text}', use one of {', '.join(METRICS)}")
        if limit_us <= 0:
            raise ReportError(f"budget limit must be positive in '{text}'")
        return cls(test, metric, limit_us)


@dataclass
class Result:
    name: str
    data: dict

    @property
    def label(self) -> str:
        return self.data.get("label") or self.name

    def runs(self) -> dict:
        return {r["test"]: r for r in self.data.get("runs", [])}


def load(path: str) -> Result:
    try:
        data = json.loads(Path(path).read_text())
    except (OSError, json.JSONDecodeError) as e:
        raise ReportError(f"{path}: {e}")
    if data.get("tool") != "rtprobe" or not isinstance(data.get("runs"), list):
        raise ReportError(f"{path}: not an rtprobe result file")
    for r in data["runs"]:
        if not {"test", "stats", "histogram"} <= r.keys():
            raise ReportError(f"{path}: run is missing test/stats/histogram")
    return Result(Path(path).stem, data)


def us(ns: float) -> str:
    v = ns / 1000.0
    if v >= 100:
        return f"{v:,.0f}"
    if v >= 10:
        return f"{v:.1f}"
    return f"{v:.2f}"


# ---------------------------------------------------------------- budgets

@dataclass
class Verdict:
    budget: Budget
    result: str
    actual_us: float | None

    @property
    def ok(self) -> bool:
        return self.actual_us is not None and self.actual_us <= self.budget.limit_us


def check_budgets(results: list[Result], budgets: list[Budget]) -> list[Verdict]:
    verdicts = []
    for res in results:
        runs = res.runs()
        for b in budgets:
            run = runs.get(b.test)
            actual = None
            if run is not None:
                actual = run["stats"][METRICS[b.metric]] / 1000.0
                # a quantile that fell in the overflow bucket is only known to be
                # above the histogram range: judge it by the worst sample instead
                if _quantile_in_overflow(run, b.metric):
                    actual = run["stats"]["max_ns"] / 1000.0
            verdicts.append(Verdict(b, res.label, actual))
    return verdicts


QUANTILES = {"p50": 0.5, "p90": 0.9, "p99": 0.99, "p999": 0.999, "p9999": 0.9999}


def _quantile_in_overflow(run: dict, metric: str) -> bool:
    if metric not in QUANTILES:
        return False
    n = run["stats"]["samples"]
    return bool(n) and run["stats"].get("overflow", 0) > n * (1 - QUANTILES[metric])


# ---------------------------------------------------------------- markdown

def markdown(results: list[Result], verdicts: list[Verdict]) -> str:
    lines = ["| run | test | samples | min | p50 | p99 | p99.9 | max (us) |",
             "|---|---|---:|---:|---:|---:|---:|---:|"]
    for res in results:
        for test, run in res.runs().items():
            s = run["stats"]
            lines.append(f"| {res.label} | {test} | {s['samples']:,} | {us(s['min_ns'])} | "
                         f"{us(s['p50_ns'])} | {us(s['p99_ns'])} | {us(s['p999_ns'])} | "
                         f"{us(s['max_ns'])} |")
    if verdicts:
        lines += ["", "| budget | run | actual (us) | limit (us) | result |",
                  "|---|---|---:|---:|---|"]
        for v in verdicts:
            actual = "missing" if v.actual_us is None else f"{v.actual_us:.2f}"
            lines.append(f"| {v.budget.test}:{v.budget.metric} | {v.result} | {actual} | "
                         f"{v.budget.limit_us:g} | {'PASS' if v.ok else '**FAIL**'} |")
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------- svg charts

def cdf_points(run: dict) -> list[tuple[float, float]]:
    """(latency_us, exceedance fraction) for a 1-CDF plot on log axes."""
    h = run["histogram"]
    n = run["stats"]["samples"]
    if not n:
        return []
    width = h["bucket_ns"]
    pts = []
    cum = 0
    for idx, count in sorted(h["buckets"]):
        cum += count
        edge_ns = run["stats"]["max_ns"] if idx >= h["nbuckets"] else (idx + 1) * width
        edge_ns = min(edge_ns, run["stats"]["max_ns"])
        remaining = (n - cum) / n
        pts.append((max(edge_ns, 1) / 1000.0, max(remaining, 0.5 / n)))
    return pts


def svg_cdf(test: str, series: list[tuple[str, str, dict]]) -> str:
    """Exceedance plot: x = latency (log), y = fraction of samples slower (log).

    A deterministic system shows a near-vertical cliff; a long tail shows as a
    line that keeps crawling to the right.
    """
    W, H, L, R, T, B = 720, 340, 64, 20, 20, 48
    all_pts = [p for _, _, run in series for p in cdf_points(run)]
    if not all_pts:
        return "<p>No samples.</p>"
    xmin = 10 ** math.floor(math.log10(min(p[0] for p in all_pts)))
    xmax = 10 ** math.ceil(math.log10(max(p[0] for p in all_pts) * 1.0001))
    if xmax <= xmin:
        xmax = xmin * 10
    ymin = 10 ** math.floor(math.log10(min(p[1] for p in all_pts)))
    ymin = min(ymin, 1e-4)

    def X(v):
        return L + (math.log10(v) - math.log10(xmin)) / (math.log10(xmax) - math.log10(xmin)) * (W - L - R)

    def Y(v):
        return T + (0 - math.log10(v)) / (0 - math.log10(ymin)) * (H - T - B)

    out = [f'<svg viewBox="0 0 {W} {H}" role="img" aria-label="{html.escape(test)} latency exceedance">']
    # grid
    d = xmin
    while d <= xmax * 1.0001:
        x = X(d)
        out.append(f'<line x1="{x:.1f}" y1="{T}" x2="{x:.1f}" y2="{H-B}" class="grid"/>')
        out.append(f'<text x="{x:.1f}" y="{H-B+16}" class="tick" text-anchor="middle">{d:g}</text>')
        d *= 10
    e = 0
    while 10 ** -e >= ymin * 0.9999:
        y = Y(10 ** -e)
        label = "all" if e == 0 else f"1e-{e}"
        out.append(f'<line x1="{L}" y1="{y:.1f}" x2="{W-R}" y2="{y:.1f}" class="grid"/>')
        out.append(f'<text x="{L-6}" y="{y+4:.1f}" class="tick" text-anchor="end">{label}</text>')
        e += 1
    out.append(f'<text x="{(L+W-R)/2}" y="{H-8}" class="axis" text-anchor="middle">latency (µs, log)</text>')
    out.append(f'<text x="14" y="{(T+H-B)/2}" class="axis" text-anchor="middle" '
               f'transform="rotate(-90 14 {(T+H-B)/2})">fraction slower</text>')
    for label, color, run in series:
        pts = cdf_points(run)
        if not pts:
            continue
        # step line starting at the minimum with 100% of samples "slower"
        first_x = max(run["stats"]["min_ns"], 1) / 1000.0
        path = [f"M{X(max(first_x, xmin)):.1f},{Y(1):.1f}"]
        for x, y in pts:
            path.append(f"H{X(x):.1f}V{Y(y):.1f}")
        out.append(f'<path d="{"".join(path)}" fill="none" stroke="{color}" stroke-width="2">'
                   f'<title>{html.escape(label)}</title></path>')
    out.append("</svg>")
    return "".join(out)


def svg_hist(run: dict, color: str) -> str:
    """Compact histogram of where the bulk of samples fall (log count)."""
    h = run["histogram"]
    buckets = sorted(h["buckets"])
    if not buckets:
        return ""
    W, H, pad = 340, 90, 4
    lo, hi = buckets[0][0], buckets[-1][0]
    span = max(hi - lo + 1, 1)
    maxc = max(c for _, c in buckets)
    bw = (W - 2 * pad) / span
    bars = []
    for idx, c in buckets:
        hgt = (math.log10(c) + 1) / (math.log10(maxc) + 1) * (H - 2 * pad)
        x = pad + (idx - lo) * bw
        bars.append(f'<rect x="{x:.2f}" y="{H-pad-hgt:.2f}" width="{max(bw, 1):.2f}" '
                    f'height="{hgt:.2f}" fill="{color}"/>')
    width_us = h["bucket_ns"] / 1000.0
    return (f'<svg viewBox="0 0 {W} {H+14}" class="hist">{"".join(bars)}'
            f'<text x="{pad}" y="{H+12}" class="tick">{lo*width_us:g} µs</text>'
            f'<text x="{W-pad}" y="{H+12}" class="tick" text-anchor="end">'
            f'{(hi+1)*width_us:g} µs</text></svg>')


# ---------------------------------------------------------------- html

CSS = """
:root{--fg:#0f172a;--muted:#64748b;--line:#e2e8f0;--bg:#fff;--card:#f8fafc}
@media (prefers-color-scheme:dark){:root{--fg:#e2e8f0;--muted:#94a3b8;--line:#334155;--bg:#0b1120;--card:#111827}}
body{font:15px/1.5 system-ui,-apple-system,Segoe UI,sans-serif;color:var(--fg);background:var(--bg);margin:0}
main{max-width:980px;margin:0 auto;padding:32px 20px 64px}
h1{font-size:26px;margin:0 0 4px}h2{font-size:19px;margin:36px 0 8px}
.sub{color:var(--muted);margin:0 0 24px}
table{border-collapse:collapse;width:100%;margin:8px 0 16px;font-variant-numeric:tabular-nums}
th,td{padding:6px 10px;border-bottom:1px solid var(--line);text-align:right}
th:first-child,td:first-child,th:nth-child(2),td:nth-child(2){text-align:left}
th{color:var(--muted);font-weight:600;font-size:13px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:16px;margin:12px 0}
svg{width:100%;height:auto}svg .grid{stroke:var(--line)}svg .tick{fill:var(--muted);font-size:11px}
svg .axis{fill:var(--muted);font-size:12px}
.legend span{display:inline-flex;align-items:center;margin-right:16px;font-size:13px}
.legend i{width:14px;height:3px;margin-right:6px;display:inline-block}
.pass{color:#059669;font-weight:600}.fail{color:#dc2626;font-weight:600}
.hists{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:12px}
.hists div{font-size:13px;color:var(--muted)}
td{white-space:nowrap}.tw{overflow-x:auto}
.env{font-size:13px;color:var(--muted)}code{font-size:13px}
"""


def html_report(results: list[Result], verdicts: list[Verdict], title: str) -> str:
    colors = {r.name: PALETTE[i % len(PALETTE)] for i, r in enumerate(results)}
    tests: list[str] = []
    for r in results:
        for t in r.runs():
            if t not in tests:
                tests.append(t)

    parts = [f"<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
             f"<meta name='viewport' content='width=device-width,initial-scale=1'>"
             f"<title>{html.escape(title)}</title><style>{CSS}</style></head><body><main>",
             f"<h1>{html.escape(title)}</h1>",
             "<p class='sub'>Latency in microseconds. The exceedance plot shows what fraction of "
             "samples were slower than each latency: a hard real-time system drops off a cliff, "
             "a best-effort one trails off to the right.</p>"]

    # environment table
    parts.append("<h2>Runs</h2><div class='tw'><table><tr><th>run</th><th>OS</th><th>CPUs</th><th>clock</th>"
                 "<th>tick</th><th>priority</th><th>load threads</th></tr>")
    for r in results:
        p, s = r.data.get("platform", {}), r.data.get("setup", {})
        prio = f"FIFO {s.get('priority')}" if s.get("priority_applied") else "default"
        tick = f"{p['tick_ns']/1000:g} µs" if p.get("tick_ns") else "–"
        parts.append(
            f"<tr><td><span style='color:{colors[r.name]}'>●</span> {html.escape(r.label)}</td>"
            f"<td>{html.escape(str(p.get('os','')))} {html.escape(str(p.get('release','')))} "
            f"{html.escape(str(p.get('machine','')))}</td><td>{p.get('cpus','')}</td>"
            f"<td>{html.escape(str(p.get('clock','')))}</td><td>{tick}</td><td>{prio}</td>"
            f"<td>{s.get('load_threads', 0)}</td></tr>")
    parts.append("</table></div>")

    if verdicts:
        failed = sum(not v.ok for v in verdicts)
        status = "<span class='pass'>all budgets met</span>" if not failed else \
            f"<span class='fail'>{failed} budget(s) exceeded</span>"
        parts.append(f"<h2>Latency budgets</h2><p>{status}</p><div class='tw'><table><tr><th>budget</th><th>run</th>"
                     "<th>actual µs</th><th>limit µs</th><th>result</th></tr>")
        for v in verdicts:
            actual = "missing" if v.actual_us is None else f"{v.actual_us:.2f}"
            res = "<span class='pass'>PASS</span>" if v.ok else "<span class='fail'>FAIL</span>"
            parts.append(f"<tr><td>{v.budget.test}:{v.budget.metric}</td><td>{html.escape(v.result)}</td>"
                         f"<td>{actual}</td><td>{v.budget.limit_us:g}</td><td>{res}</td></tr>")
        parts.append("</table></div>")

    for t in tests:
        series = [(r.label, colors[r.name], r.runs()[t]) for r in results if t in r.runs()]
        desc = series[0][2].get("description", "")
        parts.append(f"<h2>{html.escape(t)}</h2><p class='sub'>{html.escape(desc)}</p>")
        parts.append("<div class='tw'><table><tr><th>run</th><th></th><th>samples</th><th>min</th><th>p50</th>"
                     "<th>p99</th><th>p99.9</th><th>p99.99</th><th>max</th><th>stddev</th></tr>")
        for label, color, run in series:
            s = run["stats"]
            warn = " ⚠ overflow" if s.get("overflow") else ""
            parts.append(
                f"<tr><td><span style='color:{color}'>●</span> {html.escape(label)}</td><td>{warn}</td>"
                f"<td>{s['samples']:,}</td><td>{us(s['min_ns'])}</td><td>{us(s['p50_ns'])}</td>"
                f"<td>{us(s['p99_ns'])}</td><td>{us(s['p999_ns'])}</td><td>{us(s['p9999_ns'])}</td>"
                f"<td>{us(s['max_ns'])}</td><td>{us(s['stddev_ns'])}</td></tr>")
        parts.append("</table></div>")
        legend = "".join(f"<span><i style='background:{c}'></i>{html.escape(l)}</span>"
                         for l, c, _ in series)
        parts.append(f"<div class='card'><div class='legend'>{legend}</div>{svg_cdf(t, series)}</div>")
        parts.append("<div class='hists'>")
        for label, color, run in series:
            parts.append(f"<div class='card'><div>{html.escape(label)} — histogram (log count)</div>"
                         f"{svg_hist(run, color)}</div>")
        parts.append("</div>")

    parts.append("<p class='env'>Generated by <code>rtprobe_report.py</code>.</p></main></body></html>")
    return "".join(parts)


# ---------------------------------------------------------------- cli

def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("results", nargs="+", help="rtprobe JSON result files")
    ap.add_argument("-o", "--output", help="write an HTML report to this file")
    ap.add_argument("--title", default="rtprobe latency report")
    ap.add_argument("--budget", action="append", default=[], metavar="TEST:METRIC=US",
                    help="fail if METRIC of TEST exceeds US microseconds, e.g. timer:p999=50 "
                         f"(metrics: {', '.join(METRICS)})")
    ap.add_argument("--markdown", action="store_true", help="print a Markdown summary to stdout")
    args = ap.parse_args(argv)

    try:
        budgets = [Budget.parse(b) for b in args.budget]
        results = [load(p) for p in args.results]
    except ReportError as e:
        print(f"rtprobe_report: {e}", file=sys.stderr)
        return 2

    verdicts = check_budgets(results, budgets)
    if args.output:
        Path(args.output).write_text(html_report(results, verdicts, args.title))
        print(f"wrote {args.output}", file=sys.stderr)
    if args.markdown:
        sys.stdout.write(markdown(results, verdicts))
    elif not args.output:
        sys.stdout.write(markdown(results, verdicts))

    failed = [v for v in verdicts if not v.ok]
    for v in failed:
        actual = "missing" if v.actual_us is None else f"{v.actual_us:.2f} us"
        print(f"FAIL {v.result}: {v.budget.test}:{v.budget.metric} = {actual} "
              f"> {v.budget.limit_us:g} us", file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
