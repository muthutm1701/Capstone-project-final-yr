#!/usr/bin/env python3
"""plot_results.py - paper figures (PNG, 300 dpi) and summary tables
(results/summary.md) from the experiment CSVs in results/.

  python tools/plot_results.py [--results results]

Simulation inputs (make -C sim powercut ablation):
  sim_sweep_good.csv, sim_random_good*.csv, sim_strat_{good,buggy}*.csv,
  sim_abl_<design>_strat_{good,buggy}.csv
Hardware inputs, used when present (tools/powercut_hw.py, rig=hw rows only):
  hw_cut_update.csv, hw_cut_trial.csv, hw_bench.csv
"""
import argparse
import csv
import math
from collections import Counter, OrderedDict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

# Reference palette (dataviz skill), light mode, validated with
# validate_palette.js: adjacent order BRICKED | OLD | NEW passes all checks.
SURFACE, INK, INK2, MUTED, GRID, AXIS = "#fcfcfb", "#0b0b0b", "#52514e", "#898781", "#e1e0d9", "#c3c2b7"
C_OLD, C_NEW, C_BRICKED = "#2a78d6", "#eb6834", "#d03b3b"   # slot 1, slot 2, status critical
SERIES = ["#2a78d6", "#eb6834"]                               # slot 1, slot 2
OUTCOMES = [("BRICKED", C_BRICKED, "Bricked"), ("BOOTED_OLD", C_OLD, "Booted old image"),
            ("BOOTED_NEW", C_NEW, "Booted new image")]
CAT_SHORT = {"ERASE_SLOT": "Erase\nslot", "WRITE_SLOT": "Slot\nwrites", "ERASE_META": "",
             "WRITE_META": "Pending\nflag", "TRIAL_COUNTER": "Trial\ncounter", "CONFIRM": "Confirm"}
CAT_ORDER = ["ERASE_SLOT", "WRITE_SLOT", "ERASE_META", "WRITE_META", "TRIAL_COUNTER", "ROLLBACK", "CONFIRM"]
CAT_LABEL = {"ERASE_SLOT": "Erase slot", "WRITE_SLOT": "Write slot", "ERASE_META": "Erase metadata",
             "WRITE_META": "Write metadata (pending)", "TRIAL_COUNTER": "Trial counter",
             "ROLLBACK": "Rollback record", "CONFIRM": "Confirm"}
DESIGNS = [("full", "Full design"), ("single_meta", "Single metadata copy"),
           ("no_meta_crc", "No metadata CRC"), ("naive_order", "Naive order, no boot verify")]


def style():
    plt.rcParams.update({
        "font.family": "sans-serif",
        "font.sans-serif": ["Segoe UI", "Helvetica", "Arial", "DejaVu Sans"],
        "font.size": 8, "axes.titlesize": 8.5, "axes.labelsize": 8,
        "axes.edgecolor": AXIS, "axes.labelcolor": INK2, "axes.titlecolor": INK,
        "axes.spines.top": False, "axes.spines.right": False,
        "axes.grid": False, "grid.color": GRID, "grid.linewidth": 0.6, "grid.linestyle": "-",
        "xtick.color": MUTED, "ytick.color": MUTED, "xtick.labelcolor": INK2, "ytick.labelcolor": INK2,
        "figure.facecolor": SURFACE, "axes.facecolor": SURFACE, "savefig.facecolor": SURFACE,
        "legend.frameon": False, "legend.fontsize": 7.5,
    })


def load(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def wilson(k, n, z=1.959963984540054):
    if n == 0:
        return 0.0, 0.0
    p = k / n
    den = 1 + z * z / n
    c = (p + z * z / (2 * n)) / den
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / den
    return max(0.0, c - h), min(1.0, c + h)


def summarize(rows):
    c = Counter(r["outcome"] for r in rows)
    n = len(rows)
    ok = c["BOOTED_OLD"] + c["BOOTED_NEW"]
    lo, hi = wilson(ok, n)
    bad_inv = sum(1 for r in rows if r.get("invariants_ok", "1") == "0")
    return {"n": n, "old": c["BOOTED_OLD"], "new": c["BOOTED_NEW"], "bricked": n - ok,
            "rec": 100 * ok / n if n else 0, "lo": 100 * lo, "hi": 100 * hi, "inv": bad_inv}


def save(fig, out, name):
    p = out / name
    fig.savefig(p, dpi=300, bbox_inches="tight")
    plt.close(fig)
    print("  wrote", p)


# --------------------------------------------------------------------------- figures

def stacked_outcomes(ax, groups, title):
    """groups: OrderedDict label -> rows. Horizontal 100% stacked bars."""
    labels = list(groups)
    y = list(range(len(labels)))[::-1]
    for yi, lab in zip(y, labels):
        rows = groups[lab]
        n = len(rows)
        cnt = Counter(r["outcome"] for r in rows)
        left = 0.0
        for key, color, _ in OUTCOMES:
            share = 100.0 * cnt.get(key, 0) / n if n else 0
            if share > 0:
                ax.barh(yi, share, left=left, height=0.56, color=color, edgecolor=SURFACE, linewidth=1.2)
                if share >= 14:          # direct label only where it fits
                    ax.text(left + share / 2, yi, f"{share:.0f}%", ha="center", va="center",
                            color="white", fontsize=7, fontweight="bold")
            left += share
        ax.text(101.5, yi, f"n={n}", va="center", ha="left", color=MUTED, fontsize=7)
    ax.set_yticks(y)
    ax.set_yticklabels(labels)
    ax.set_xlim(0, 100)
    ax.set_xlabel("Share of trials (%)")
    ax.set_title(title, loc="left")
    ax.tick_params(axis="y", length=0)
    ax.xaxis.grid(True)
    ax.set_axisbelow(True)


def outcome_legend(fig, y=1.02):
    handles = [plt.Rectangle((0, 0), 1, 1, color=c) for _, c, _ in OUTCOMES]
    fig.legend(handles, [lab for _, _, lab in OUTCOMES], loc="lower center", ncol=3,
               bbox_to_anchor=(0.5, y), handlelength=1.0, columnspacing=1.6)


def by_category(rows):
    g = OrderedDict()
    for cat in CAT_ORDER:
        sel = [r for r in rows if r["category"] == cat]
        if sel:
            g[CAT_LABEL[cat]] = sel
    return g


def fig_outcome_by_operation(res, out):
    good, buggy = res / "sim_strat_good.csv", res / "sim_strat_buggy.csv"
    if not (good.exists() and buggy.exists()):
        return
    fig, axes = plt.subplots(1, 2, figsize=(7.16, 2.3), sharex=True)
    stacked_outcomes(axes[0], by_category(load(good)), "Good update (confirms itself)")
    stacked_outcomes(axes[1], by_category(load(buggy)), "Buggy update (never confirms)")
    outcome_legend(fig)
    fig.tight_layout(w_pad=4)
    save(fig, out, "fig_sim_outcome_by_operation.png")


def fig_ablation(res, out):
    data = []
    for key, label in DESIGNS:
        prefix = "sim_strat" if key == "full" else f"sim_abl_{key}_strat"
        g, b = res / f"{prefix}_good.csv", res / f"{prefix}_buggy.csv"
        if g.exists() and b.exists():
            data.append((label, summarize(load(g)), summarize(load(b))))
    if len(data) < 2:
        return
    fig, axes = plt.subplots(1, 2, figsize=(7.16, 2.6), sharey=True)
    y = list(range(len(data)))[::-1]
    names = ["Good update", "Buggy update"]
    for ax, metric, title in ((axes[0], "rec", "Recovered: device boots a valid image"),
                              (axes[1], "inv", "Security invariant violated")):
        for si, (off, color) in enumerate(zip((0.17, -0.17), SERIES)):
            for yi, (label, g, b) in zip(y, data):
                s = (g, b)[si]
                if metric == "rec":
                    v, lo, hi = s["rec"], s["lo"], s["hi"]
                else:
                    lo_, hi_ = wilson(s["inv"], s["n"])
                    v, lo, hi = 100 * s["inv"] / s["n"], 100 * lo_, 100 * hi_
                ax.plot([lo, hi], [yi + off, yi + off], color=color, linewidth=1.5, solid_capstyle="round")
                ax.plot(v, yi + off, "o", color=color, markersize=5, markeredgecolor=SURFACE, clip_on=False,
                        markeredgewidth=1.2, label=names[si] if yi == y[0] else None)
                ax.text(103, yi + off, f"{v:.1f}%", va="center", fontsize=6.5, color=INK2)
        ax.set_xlim(0, 100)
        ax.set_title(title, loc="left")
        ax.set_xlabel("Share of trials (%), 95% Wilson CI")
        ax.xaxis.grid(True)
        ax.set_axisbelow(True)
        ax.tick_params(axis="y", length=0)
    axes[0].set_yticks(y)
    axes[0].set_yticklabels([d[0] for d in data])
    axes[0].legend(loc="lower center", bbox_to_anchor=(1.1, 1.12), ncol=2)
    fig.tight_layout(w_pad=5)
    save(fig, out, "fig_sim_ablation.png")


def runs(seq):
    """[(start, length, value)] for runs of equal consecutive values."""
    out, start = [], 0
    for i in range(1, len(seq) + 1):
        if i == len(seq) or seq[i] != seq[start]:
            out.append((start, i - start, seq[start]))
            start = i
    return out


def fig_sweep(res, out):
    p = res / "sim_sweep_good.csv"
    if not p.exists():
        return
    rows = sorted(load(p), key=lambda r: int(r["cut_k"]))
    ks = [int(r["cut_k"]) for r in rows]
    outc = [r["outcome"] for r in rows]
    cats = [r["category"] for r in rows]
    color = {k: c for k, c, _ in OUTCOMES}
    total = len(rows)
    zoom_from = next(i for i, c in enumerate(cats) if c not in ("ERASE_SLOT", "WRITE_SLOT")) - 5

    fig, axes = plt.subplots(1, 2, figsize=(7.16, 1.7), gridspec_kw={"width_ratios": [1, 1]})
    for ax, lo, hi, title in ((axes[0], 0, total, f"Every flash operation of one update ({total} cuts)"),
                              (axes[1], zoom_from, total, "Zoom: metadata writes at the end")):
        for s, ln, v in runs(outc[lo:hi]):
            ax.broken_barh([(ks[lo + s] - 0.5, ln)], (0.15, 0.7), color=color[v], linewidth=0)
        ax.set_xlim(ks[lo] - 0.5, ks[hi - 1] + 0.5)
        ax.set_ylim(-1.0, 1.0)
        ax.set_yticks([])
        ax.spines["left"].set_visible(False)
        ax.set_xlabel("Power cut at flash operation #")
        ax.set_title(title, loc="left")
        for s, ln, v in runs(cats[lo:hi]):           # phase brackets under the strip
            x0, x1 = ks[lo + s] - 0.5, ks[lo + s + ln - 1] + 0.5
            ax.plot([x0 + 0.2, x1 - 0.2], [-0.05, -0.05], color=AXIS, linewidth=1)
            if (x1 - x0) / (ax.get_xlim()[1] - ax.get_xlim()[0]) > 0.08 and CAT_SHORT.get(v):
                ax.text((x0 + x1) / 2, -0.2, CAT_SHORT[v], ha="center", va="top", fontsize=6.5,
                        color=INK2, linespacing=1.0)
    outcome_legend(fig, y=1.0)
    fig.tight_layout(w_pad=2)
    save(fig, out, "fig_sim_sweep_timeline.png")


def fig_hw(res, out):
    groups = OrderedDict()
    for name, label in (("hw_cut_update.csv", "During update"), ("hw_cut_trial.csv", "Trial boot / confirm")):
        p = res / name
        if p.exists():
            rows = [r for r in load(p) if r.get("rig") == "hw"]
            for phase in ("START", "DATA", "END", "AFTER_END"):
                sel = [r for r in rows if r["phase"] == phase]
                if sel:
                    groups[f"{label}: {phase.replace('_', ' ').lower()}"] = sel
    if groups:
        fig, ax = plt.subplots(figsize=(3.5, 0.45 * len(groups) + 0.8))
        stacked_outcomes(ax, groups, "Hardware power cuts by update phase")
        outcome_legend(fig)
        fig.tight_layout()
        save(fig, out, "fig_hw_outcome_by_phase.png")

    p = res / "hw_bench.csv"
    rows = [r for r in load(p) if r.get("rig") == "hw"] if p.exists() else []
    if not rows:
        return
    sizes = sorted({int(r["body_size"]) for r in rows})
    kb = [s / 1024 for s in sizes]

    def series(col):
        return [[float(r[col]) for r in rows if int(r["body_size"]) == s and r[col]] for s in sizes]

    for col, ylabel, fname, scale in (("update_s", "Update time (s)", "fig_hw_update_time.png", 1),
                                      ("energy_uJ", "Energy per update (mJ)", "fig_hw_update_energy.png", 1e-3)):
        vals = series(col)
        if not any(vals):
            continue
        fig, ax = plt.subplots(figsize=(3.5, 2.0))
        means = [sum(v) * scale / len(v) if v else float("nan") for v in vals]
        for x, v in zip(kb, vals):
            ax.plot([x] * len(v), [e * scale for e in v], "o", color=SERIES[0], alpha=0.35, markersize=4,
                    markeredgewidth=0)
        ax.plot(kb, means, "-o", color=SERIES[0], linewidth=2, markersize=6, markeredgecolor=SURFACE,
                markeredgewidth=1.5)
        ax.set_xlabel("Image body size (KB)")
        ax.set_ylabel(ylabel)
        ax.set_ylim(bottom=0)
        ax.yaxis.grid(True)
        ax.set_axisbelow(True)
        save(fig, out, fname)

    sig, hsh = series("boot_sig_us"), series("boot_hash_us")
    if any(sig) and any(hsh):
        fig, ax = plt.subplots(figsize=(3.5, 1.8))
        y = list(range(len(sizes)))[::-1]
        for yi, s, h, x in zip(y, sig, hsh, kb):
            ms = sum(s) / len(s) / 1000 if s else 0
            mh = sum(h) / len(h) / 1000 if h else 0
            ax.barh(yi, ms, height=0.5, color=SERIES[0], edgecolor=SURFACE, linewidth=1.2)
            ax.barh(yi, mh, left=ms, height=0.5, color=SERIES[1], edgecolor=SURFACE, linewidth=1.2)
            ax.text(ms + mh, yi, f"  {ms + mh:.1f} ms", va="center", fontsize=7, color=INK2)
        ax.set_yticks(y)
        ax.set_yticklabels([f"{x:.0f} KB" for x in kb])
        ax.set_xlabel("Boot verification time (ms)")
        ax.legend([plt.Rectangle((0, 0), 1, 1, color=c) for c in SERIES],
                  ["Ed25519 signature (header)", "SHA-512 (body)"], loc="lower center",
                  bbox_to_anchor=(0.5, 1.0), ncol=2)
        ax.xaxis.grid(True)
        ax.set_axisbelow(True)
        ax.tick_params(axis="y", length=0)
        save(fig, out, "fig_hw_boot_verify.png")


# --------------------------------------------------------------------------- tables

def table_row(label, s):
    return (f"| {label} | {s['n']} | {s['old']} | {s['new']} | {s['bricked']} | "
            f"{s['rec']:.2f} ({s['lo']:.2f}-{s['hi']:.2f}) | {s['inv']} |")


def write_summary(res):
    lines = ["# Results summary", "",
             "Generated by `tools/plot_results.py` from the CSV files in this folder. "
             "Recovery = trials where the device settled on a valid image (old or new). "
             "Intervals are 95% Wilson score intervals. *Invariant violations* = booted below the "
             "anti-rollback floor, invalid metadata afterwards, damaged old image, a buggy image "
             "confirmed, or an image that fails verification was started.", ""]
    head = ["| Setting | Trials | Booted old | Booted new | Bricked | Recovery % (95% CI) | Invariant violations |",
            "|---|---|---|---|---|---|---|"]

    sims = [("sim_sweep_good.csv", "Sim, sweep: cut at every flash op (good update)"),
            ("sim_random_good.csv", "Sim, random op (good update)"),
            ("sim_random_good_erasernd.csv", "Sim, random op, random-bit erase model"),
            ("sim_strat_good.csv", "Sim, stratified by operation (good update)"),
            ("sim_strat_buggy.csv", "Sim, stratified by operation (buggy update)"),
            ("sim_strat_good_double.csv", "Sim, stratified + second cut during recovery")]
    rows = [table_row(lab, summarize(load(res / f))) for f, lab in sims if (res / f).exists()]
    hw = [("hw_cut_update.csv", "Hardware, random time during update"),
          ("hw_cut_trial.csv", "Hardware, random time during trial boot / confirm")]
    for f, lab in hw:
        if (res / f).exists():
            hr = [r for r in load(res / f) if r.get("rig") == "hw"]
            if hr:
                rows.append(table_row(lab, summarize(hr)))
    lines += ["## Table A - Power-cut recovery", ""] + head + rows
    if not any(r.startswith("| Hardware") for r in rows):
        lines += ["", "_Hardware rows: not measured yet (Phase 6, needs the board and the tester)._"]

    for fname, title in (("sim_strat_good.csv", "good update"), ("sim_strat_buggy.csv", "buggy update")):
        p = res / fname
        if not p.exists():
            continue
        data = load(p)
        lines += ["", f"## Table B - Cuts by interrupted operation (simulation, stratified, {title})", "",
                  "| Operation | Ops in sequence | Trials | Booted old | Booted new | Bricked |", "|---|---|---|---|---|---|"]
        sweep = load(res / "sim_sweep_good.csv") if (res / "sim_sweep_good.csv").exists() and title == "good update" else []
        for cat in CAT_ORDER:
            sel = [r for r in data if r["category"] == cat]
            if not sel:
                continue
            s = summarize(sel)
            ops = sum(1 for r in sweep if r["category"] == cat) if sweep else "-"
            lines.append(f"| {CAT_LABEL[cat]} | {ops} | {s['n']} | {s['old']} | {s['new']} | {s['bricked']} |")

    lines += ["", "## Table C - Ablations (simulation, stratified cuts)", "",
              "Each row removes one safety mechanism from the full design.", "",
              "| Design | Scenario | Trials | Bricked | Recovery % (95% CI) | Invariant violations |",
              "|---|---|---|---|---|---|"]
    for key, label in DESIGNS:
        prefix = "sim_strat" if key == "full" else f"sim_abl_{key}_strat"
        for scen in ("good", "buggy"):
            p = res / f"{prefix}_{scen}.csv"
            if p.exists():
                s = summarize(load(p))
                lines.append(f"| {label} | {scen} | {s['n']} | {s['bricked']} | "
                             f"{s['rec']:.2f} ({s['lo']:.2f}-{s['hi']:.2f}) | {s['inv']} |")
    sweep_abl = [(label, res / ("sim_sweep_good.csv" if key == "full" else f"sim_abl_{key}_sweep_good.csv"))
                 for key, label in DESIGNS]
    lines += ["", "Sweep (cut at every operation, good update):", "",
              "| Design | Cuts | Bricked | Invariant violations |", "|---|---|---|---|"]
    for label, p in sweep_abl:
        if p.exists():
            s = summarize(load(p))
            lines.append(f"| {label} | {s['n']} | {s['bricked']} | {s['inv']} |")

    p = res / "sim_strat_good.csv"
    if p.exists():
        c = Counter(int(r["boots"]) for r in load(p))
        lines += ["", "## Boots needed to settle after a cut (sim, stratified, good update)", "",
                  "| Boots | Trials |", "|---|---|"] + [f"| {b} | {c[b]} |" for b in sorted(c)]

    p = res / "hw_bench.csv"
    hb = [r for r in load(p) if r.get("rig") == "hw"] if p.exists() else []
    lines += ["", "## Table D - Overheads (hardware)", ""]
    if hb:
        lines += ["| Body size (B) | Reps | Update time (s) | Throughput (B/s) | Energy (mJ) | Boot verify (ms) |",
                  "|---|---|---|---|---|---|"]
        for size in sorted({int(r["body_size"]) for r in hb}):
            sel = [r for r in hb if int(r["body_size"]) == size]

            def mean(col, scale=1.0, sel=sel):
                v = [float(r[col]) * scale for r in sel if r[col]]
                return f"{sum(v) / len(v):.2f}" if v else "-"
            lines.append(f"| {size} | {len(sel)} | {mean('update_s')} | {mean('throughput_Bps')} | "
                         f"{mean('energy_uJ', 1e-3)} | {mean('boot_verify_us', 1e-3)} |")
    else:
        lines += ["_Not measured yet (Phase 6/7 on the board). Bootloader footprint from the build: "
                  "see docs/results_notes.md._"]

    (res / "summary.md").write_text("\n".join(lines) + "\n", newline="\n")
    print("  wrote", res / "summary.md")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--results", default=str(Path(__file__).resolve().parent.parent / "results"))
    a = ap.parse_args()
    res = Path(a.results)
    out = res / "figures"
    out.mkdir(parents=True, exist_ok=True)
    style()
    fig_outcome_by_operation(res, out)
    fig_ablation(res, out)
    fig_sweep(res, out)
    fig_hw(res, out)
    write_summary(res)


if __name__ == "__main__":
    main()
