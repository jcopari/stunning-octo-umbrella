#!/usr/bin/env python3
"""Parseia bench.out, perf stat CSV e log do Cachegrind e valida contra perf/budget.json."""

import json
import re
import sys
from pathlib import Path


def parse_bench(path: Path) -> dict[str, dict[str, float]]:
    results: dict[str, dict[str, float]] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        m = re.match(r"^BENCH\s+(\S+)\s+median_ns=([0-9.]+)\s+gib_s=([0-9.]+)$", line)
        if m:
            results[m.group(1)] = {
                "median_ns": float(m.group(2)),
                "gib_s": float(m.group(3)),
            }
    return results


def parse_perf_stat(path: Path) -> dict[str, float]:
    core: dict[str, float] = {}
    atom: dict[str, float] = {}
    generic: dict[str, float] = {}
    if not path.exists():
        return core
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        parts = line.split(",")
        if len(parts) < 3:
            continue
        val_str, _, event = parts[0].strip(), parts[1].strip(), parts[2].strip()
        if not val_str or val_str == "<not supported>":
            continue
        try:
            val = float(val_str)
        except ValueError:
            continue
        # Em PMU hibrido Intel (cpu_core / cpu_atom), evita double-counting independente da ordem.
        if event.startswith("cpu_core/"):
            short = re.sub(r"^cpu_core/([^/]+)/.*$", r"\1", event)
            core[short] = val
        elif event.startswith("cpu_atom/"):
            short = re.sub(r"^cpu_atom/([^/]+)/.*$", r"\1", event)
            atom[short] = val
        else:
            generic[event] = val
    metrics: dict[str, float] = {}
    for key in set(core) | set(generic) | set(atom):
        if key in core:
            metrics[key] = core[key]
        elif key in generic:
            metrics[key] = generic[key]
        else:
            metrics[key] = atom[key]
    cycles = metrics.get("cycles", 0.0)
    insns = metrics.get("instructions", 0.0)
    if cycles > 0 and insns > 0:
        metrics["ipc"] = insns / cycles
    return metrics


def parse_num(text: str) -> int:
    return int(text.replace(",", "").replace(".", ""))


def parse_cachegrind(path: Path) -> dict[str, float]:
    cg: dict[str, float] = {}
    if not path.exists():
        return cg
    text = path.read_text(encoding="utf-8")
    patterns = {
        "ir": r"I\s+refs:\s+([\d,.]+)",
        "d_refs": r"D\s+refs:\s+([\d,.]+)",
        "d1_misses": r"D1\s+misses:\s+([\d,.]+)",
        "d1_miss_rate": r"D1\s+miss rate:\s+([0-9.]+)%",
        "ll_misses": r"LL\s+misses:\s+([\d,.]+)",
        "ll_miss_rate": r"LL\s+miss rate:\s+([0-9.]+)%",
        "branches": r"Branches:\s+([\d,.]+)",
        "mispredicts": r"Mispredicts:\s+([\d,.]+)",
        "branch_mispredict_rate": r"Mispred rate:\s+([0-9.]+)%",
    }
    for key, pat in patterns.items():
        m = re.search(pat, text)
        if m:
            raw = m.group(1)
            cg[key] = float(raw) if key.endswith("_rate") else float(parse_num(raw))
    return cg


def print_summary(
    bench: dict[str, dict[str, float]],
    perf: dict[str, float],
    cg: dict[str, float],
) -> None:
    print(f"{'Benchmark':<24} {'median_ns':>12} {'GiB/s':>10}")
    print("-" * 48)
    for name, vals in bench.items():
        print(f"{name:<24} {vals['median_ns']:>12.3f} {vals['gib_s']:>10.4f}")
    if perf:
        print("\nperf stat (quick):")
        for key in ("cycles", "instructions", "ipc", "branches", "branch-misses", "cache-references", "cache-misses"):
            if key in perf:
                fmt = f"{perf[key]:.3f}" if key == "ipc" else f"{int(perf[key])}"
                print(f"  {key:<18} {fmt}")
    if cg:
        print("\ncachegrind (quick, deterministic):")
        for key in ("ir", "d_refs", "d1_misses", "d1_miss_rate", "ll_misses", "ll_miss_rate", "branches", "mispredicts", "branch_mispredict_rate"):
            if key in cg:
                suffix = "%" if key.endswith("_rate") else ""
                fmt = f"{cg[key]:.2f}{suffix}" if key.endswith("_rate") else f"{int(cg[key])}"
                print(f"  {key:<24} {fmt}")


def check_budgets(
    budget: dict,
    bench: dict[str, dict[str, float]],
    cg: dict[str, float],
    deterministic_only: bool = False,
) -> list[str]:
    failures: list[str] = []
    if not deterministic_only:
        for name, limits in budget.get("benchmarks", {}).items():
            if name not in bench:
                failures.append(f"benchmark ausente: {name}")
                continue
            actual_ns = bench[name]["median_ns"]
            max_ns = limits.get("max_median_ns")
            if max_ns is not None and actual_ns > max_ns:
                failures.append(f"{name}: median_ns={actual_ns:.3f} > max_median_ns={max_ns:.3f}")
    cg_limits = budget.get("cachegrind", {})
    for metric, limit_key in (
        ("d1_miss_rate", "max_d1_miss_rate_pct"),
        ("ll_miss_rate", "max_ll_miss_rate_pct"),
        ("branch_mispredict_rate", "max_branch_mispredict_rate_pct"),
        ("ir", "max_ir"),
        ("mispredicts", "max_mispredicts"),
    ):
        max_val = cg_limits.get(limit_key)
        if max_val is None:
            continue
        if metric not in cg:
            failures.append(f"cachegrind.{metric} ausente (exigido por {limit_key})")
            continue
        if cg[metric] > max_val:
            failures.append(f"cachegrind.{metric}={cg[metric]:.2f} > {limit_key}={max_val}")
    return failures


def parse_extra_flags(extra: list[str]) -> tuple[bool, bool, str | None] | None:
    record_json = False
    deterministic_only = False
    section: str | None = None
    i = 0
    while i < len(extra):
        arg = extra[i]
        if arg == "--record-json":
            record_json = True
        elif arg == "--deterministic-only":
            deterministic_only = True
        elif arg == "--section":
            if i + 1 >= len(extra) or not extra[i + 1] or extra[i + 1].startswith("--"):
                print("ERRO: flag --section exige nome da secao.")
                return None
            section = extra[i + 1]
            i += 1
        else:
            print(f"ERRO: flag desconhecida: {arg}")
            return None
        i += 1
    return record_json, deterministic_only, section


def main() -> int:
    if len(sys.argv) < 5:
        print(
            "uso: check_budget.py <bench.out> <perf.csv> <cachegrind.log> <budget.json> "
            "[--record-json | --section NAME] [--deterministic-only]"
        )
        return 2
    parsed = parse_extra_flags(sys.argv[5:])
    if parsed is None:
        return 2
    record_json, deterministic_only, section = parsed
    bench = parse_bench(Path(sys.argv[1]))
    perf = parse_perf_stat(Path(sys.argv[2]))
    cg = parse_cachegrind(Path(sys.argv[3]))
    budget_path = Path(sys.argv[4])
    print_summary(bench, perf, cg)
    if record_json:
        payload = {"bench": bench, "perf_stat": perf, "cachegrind": cg}
        budget_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        print(f"\nSnapshot salvo em {budget_path}")
        return 0
    if not budget_path.exists():
        print(f"\nAVISO: {budget_path} ausente (sem validacao de orcamento).")
        return 0
    budget = json.loads(budget_path.read_text(encoding="utf-8"))
    if section is not None:
        if section not in budget:
            print(f"\nFAIL [eq-perf budget]: secao '{section}' ausente em {budget_path}.")
            return 1
        budget = budget[section]
    failures = check_budgets(budget, bench, cg, deterministic_only=deterministic_only)
    label = f" ({section})" if section else ""
    mode = " [deterministic-only]" if deterministic_only else ""
    if failures:
        print(f"\nFAIL [eq-perf budget{label}{mode}]:")
        for f in failures:
            print(f"  - {f}")
        return 1
    print(f"\nPASS [eq-perf budget{label}{mode}]: todas as metricas dentro do orcamento.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
