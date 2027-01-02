"""U14 benchmark and numerical comparison harness: FUSION2 vs. Lazuli.

Reads directly from K:/c_archive/fusion_lapis_runoff/input:
  - laz_region (36 NAIP3D LAZ files, 6.18 GB)
  - laz_tile   (1 NAIP3D LAZ file, 180 MB, 17.1M points)
  - dtm/dtm_m.tif
Plus the repo's multi-return lidar test file:
  - lazuli/src/test/testdata/real_data.laz + real_data_left.tif

Measures exact process-tree elapsed time, peak memory (PeakJobMemoryUsed),
CPU time (TotalUserTime + TotalKernelTime), and average busy cores using a
Windows Job Object via ctypes. Each completed trial is saved atomically to
<out_dir>/results.json and skipped on rerun.

Modes:
  correctness  Fast band-by-band comparison on laz_tile and real_data.laz
               (safe to run even while another build is active).
  timing       Quiet-machine timings (--repeats 3, with 1 warmup per config)
               for B1 (single tile), B2 (36-file region: FUSION2 file-parallel,
               FUSION2 tiled, Lazuli), and B3 (multi-product pass).
  raster-io    Writes COG vs. standard GeoTIFF vs. VRT and measures sizes and
               rasterio full-band read times.
  all          Runs correctness, timing, and raster-io.

Usage:
  python tests/python/u14_benchmark.py --bin-dir <bin> --out-dir <out> --mode correctness
"""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import time

import numpy as np
import rasterio

# ---- Windows Job Object accounting ----

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

JobObjectBasicAccountingInformation = 1
JobObjectExtendedLimitInformation = 9
JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000


class JOBOBJECT_BASIC_ACCOUNTING_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("TotalUserTime", ctypes.c_int64),
        ("TotalKernelTime", ctypes.c_int64),
        ("ThisPeriodTotalUserTime", ctypes.c_int64),
        ("ThisPeriodTotalKernelTime", ctypes.c_int64),
        ("TotalPageFaultCount", wintypes.DWORD),
        ("TotalProcesses", wintypes.DWORD),
        ("ActiveProcesses", wintypes.DWORD),
        ("TotalTerminatedProcesses", wintypes.DWORD),
    ]


class IO_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("ReadOperationCount", ctypes.c_uint64),
        ("WriteOperationCount", ctypes.c_uint64),
        ("OtherOperationCount", ctypes.c_uint64),
        ("ReadTransferCount", ctypes.c_uint64),
        ("WriteTransferCount", ctypes.c_uint64),
        ("OtherTransferCount", ctypes.c_uint64),
    ]


class JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("PerProcessUserTimeLimit", ctypes.c_int64),
        ("PerJobUserTimeLimit", ctypes.c_int64),
        ("LimitFlags", wintypes.DWORD),
        ("MinimumWorkingSetSize", ctypes.c_size_t),
        ("MaximumWorkingSetSize", ctypes.c_size_t),
        ("ActiveProcessLimit", wintypes.DWORD),
        ("Affinity", ctypes.c_size_t),
        ("PriorityClass", wintypes.DWORD),
        ("SchedulingClass", wintypes.DWORD),
    ]


class JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("BasicLimitInformation", JOBOBJECT_BASIC_LIMIT_INFORMATION),
        ("IoInfo", IO_COUNTERS),
        ("ProcessMemoryLimit", ctypes.c_size_t),
        ("JobMemoryLimit", ctypes.c_size_t),
        ("PeakProcessMemoryUsed", ctypes.c_size_t),
        ("PeakJobMemoryUsed", ctypes.c_size_t),
    ]


kernel32.CreateJobObjectW.argtypes = [wintypes.LPVOID, wintypes.LPCWSTR]
kernel32.CreateJobObjectW.restype = wintypes.HANDLE
kernel32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
kernel32.AssignProcessToJobObject.restype = wintypes.BOOL
kernel32.QueryInformationJobObject.argtypes = [
    wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
]
kernel32.QueryInformationJobObject.restype = wintypes.BOOL
kernel32.SetInformationJobObject.argtypes = [
    wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD,
]
kernel32.SetInformationJobObject.restype = wintypes.BOOL
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.CloseHandle.restype = wintypes.BOOL
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE

PROCESS_SET_QUOTA = 0x0100
PROCESS_TERMINATE = 0x0001
CREATE_SUSPENDED = 0x00000004


def run_measured(cmd, log_path):
    """Run cmd inside a Windows Job Object and measure elapsed, peak memory, CPU."""
    log_path = Path(log_path)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    job = kernel32.CreateJobObjectW(None, None)
    if not job:
        raise OSError(ctypes.get_last_error(), "CreateJobObjectW failed")

    try:
        # Ensure child processes remain associated and clean up if interrupted.
        ext = JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
        ext.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        kernel32.SetInformationJobObject(
            job, JobObjectExtendedLimitInformation, ctypes.byref(ext), ctypes.sizeof(ext)
        )

        with open(log_path, "w", encoding="utf-8", errors="replace") as log_file:
            t0 = time.perf_counter()
            proc = subprocess.Popen(
                [str(x) for x in cmd],
                stdout=log_file,
                stderr=subprocess.STDOUT,
            )
            hproc = kernel32.OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, False, proc.pid)
            assigned = False
            if hproc:
                assigned = bool(kernel32.AssignProcessToJobObject(job, hproc))
                kernel32.CloseHandle(hproc)
            rc = proc.wait()
            elapsed = time.perf_counter() - t0

        peak_bytes = 0
        cpu_sec = 0.0
        if assigned:
            acct = JOBOBJECT_BASIC_ACCOUNTING_INFORMATION()
            ret_len = wintypes.DWORD(0)
            if kernel32.QueryInformationJobObject(
                job, JobObjectBasicAccountingInformation, ctypes.byref(acct), ctypes.sizeof(acct), ctypes.byref(ret_len)
            ):
                cpu_sec = (acct.TotalUserTime + acct.TotalKernelTime) / 1e7

            ext_q = JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
            if kernel32.QueryInformationJobObject(
                job, JobObjectExtendedLimitInformation, ctypes.byref(ext_q), ctypes.sizeof(ext_q), ctypes.byref(ret_len)
            ):
                peak_bytes = max(int(ext_q.PeakJobMemoryUsed), int(ext_q.PeakProcessMemoryUsed))

        return {
            "exit_code": rc,
            "elapsed_sec": round(elapsed, 3),
            "peak_memory_gb": round(peak_bytes / (1024 ** 3), 3),
            "peak_memory_mb": round(peak_bytes / (1024 ** 2), 1),
            "cpu_sec": round(cpu_sec, 3),
            "avg_busy_cores": round(cpu_sec / elapsed, 2) if elapsed > 0 else 0.0,
            "job_assigned": assigned,
            "log_path": str(log_path),
        }
    finally:
        kernel32.CloseHandle(job)


# ---- atomic JSON persistence ----

def load_results(path):
    if path.exists():
        return json.loads(path.read_text(encoding="utf-8"))
    return {"trials": {}, "comparisons": {}, "raster_io": {}, "meta": {}}


def save_results(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(data, indent=2), encoding="utf-8")
    os.replace(tmp, path)


# ---- Lazuli .ini writer ----

def write_lazuli_ini(path, las_path, dem_path, out_dir, cell_size, threads, extra_lines=None, xorigin=0, yorigin=0):
    lines = [
        f"las={Path(las_path)}",
        f"dem={Path(dem_path)}",
        f"output={Path(out_dir)}",
        "user-units=meters",
        f"xres={cell_size}",
        f"yres={cell_size}",
        f"xorigin={xorigin}",
        f"yorigin={yorigin}",
        "minht=-1000",
        "maxht=1000",
        "canopy=2",
        "strata=0.5,2,5,10,20,30",
        f"thread={threads}",
    ]
    if extra_lines:
        lines.extend(extra_lines)
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_text("\n".join(lines) + "\n", encoding="utf-8")
    return path


# ---- band-by-band comparison ----

def read_raster_bands(path):
    with rasterio.open(path) as src:
        names = [n if n else f"band_{i + 1}" for i, n in enumerate(src.descriptions)]
        data = src.read(masked=True).filled(np.nan).astype(np.float64)
        return names, data, src.transform, src.crs


def collect_lazuli_bands(out_dir):
    """Gather all metric bands written by Lazuli under out_dir/PointMetrics."""
    bands = {}
    info = None
    pm_dir = Path(out_dir) / "PointMetrics"
    if not pm_dir.exists():
        return bands, info
    for tif in sorted(pm_dir.rglob("*.tif")):
        names, data, transform, crs = read_raster_bands(tif)
        if len(names) == 1 and names[0] == "band_1":
            continue
        for i, name in enumerate(names):
            # Prefer exact match on lowercase name
            key = name.strip().lower()
            if key not in bands:
                bands[key] = (data[i], transform, crs, str(tif.relative_to(pm_dir)))
            if info is None:
                info = (transform, crs)
    return bands, info


def compare_fusion_and_lazuli(fusion_tif, lazuli_dir, cell_size, label, tol=1e-4, trim_edge=0, trim_right=0):
    """Compare all shared band names between a FUSION2 raster and Lazuli output."""
    f_names, f_data, f_tr, f_crs = read_raster_bands(fusion_tif)
    l_bands, l_info = collect_lazuli_bands(lazuli_dir)
    if not l_bands:
        return {"label": label, "error": f"No Lazuli metric bands found under {lazuli_dir}"}

    # Map FUSION2 band names to Lazuli band names
    f_map = {n.strip().lower(): i for i, n in enumerate(f_names)}
    matched = []
    diffs = []
    max_overall = 0.0
    worst_band = ""
    total_one_sided = 0
    total_compared = 0
    n_exceeding_tol = 0

    for fname_lc, fi in f_map.items():
        if fname_lc not in l_bands:
            continue
        l_arr, l_tr, _, l_src = l_bands[fname_lc]
        f_arr = f_data[fi]

        # Align overlapping window in world coordinates
        f_left, f_top = f_tr.c, f_tr.f
        f_right = f_left + f_arr.shape[1] * f_tr.a
        f_bottom = f_top + f_arr.shape[0] * f_tr.e
        l_left, l_top = l_tr.c, l_tr.f
        l_right = l_left + l_arr.shape[1] * l_tr.a
        l_bottom = l_top + l_arr.shape[0] * l_tr.e

        left = max(f_left, l_left) + trim_edge * cell_size
        right = min(f_right, l_right) - (trim_edge + trim_right) * cell_size
        top = min(f_top, l_top) - trim_edge * cell_size
        bottom = max(f_bottom, l_bottom) + trim_edge * cell_size
        if right <= left or top <= bottom:
            continue

        fc0 = int(round((left - f_left) / cell_size))
        fc1 = int(round((right - f_left) / cell_size))
        fr0 = int(round((f_top - top) / cell_size))
        fr1 = int(round((f_top - bottom) / cell_size))

        lc0 = int(round((left - l_left) / cell_size))
        lc1 = int(round((right - l_left) / cell_size))
        lr0 = int(round((l_top - top) / cell_size))
        lr1 = int(round((l_top - bottom) / cell_size))

        fa = f_arr[fr0:fr1, fc0:fc1]
        la = l_arr[lr0:lr1, lc0:lc1]
        if fa.shape != la.shape or fa.size == 0:
            continue

        f_nan = np.isnan(fa)
        l_nan = np.isnan(la)
        one_sided = int(np.sum(f_nan != l_nan))
        both_ok = (~f_nan) & (~l_nan)
        n_ok = int(np.sum(both_ok))
        total_one_sided += one_sided
        total_compared += n_ok

        if n_ok > 0:
            d = np.abs(fa[both_ok] - la[both_ok])
            mx = float(d.max())
            med = float(np.median(d))
            rmse = float(np.sqrt(np.mean(d * d)))
            n_bad = int(np.sum(d > tol))
        else:
            mx = 0.0
            med = 0.0
            rmse = 0.0
            n_bad = 0

        if mx > max_overall:
            max_overall = mx
            worst_band = fname_lc
        if n_bad > 0 or one_sided > 0:
            n_exceeding_tol += 1
            diffs.append({
                "band": fname_lc,
                "lazuli_file": l_src,
                "n_compared": n_ok,
                "one_sided_nan": one_sided,
                "n_over_tol": n_bad,
                "median_abs_diff": round(med, 8),
                "rmse": round(rmse, 8),
                "max_abs_diff": round(mx, 8),
            })
        matched.append(fname_lc)

    # Sort diffs by max_abs_diff descending
    diffs.sort(key=lambda r: (r["max_abs_diff"], r["one_sided_nan"]), reverse=True)
    return {
        "label": label,
        "fusion_bands": len(f_names),
        "lazuli_bands_found": len(l_bands),
        "matched_bands": len(matched),
        "bands_with_diff_over_tol": n_exceeding_tol,
        "tolerance": tol,
        "total_cells_compared": total_compared,
        "total_one_sided_nan": total_one_sided,
        "max_abs_diff_overall": round(max_overall, 8),
        "worst_band": worst_band,
        "top_diffs": diffs[:20],
    }


# ---- benchmark runner helpers ----

def run_trial_cached(results, results_path, trial_key, cmd, log_path, force=False):
    if not force and trial_key in results["trials"] and results["trials"][trial_key]["exit_code"] == 0:
        print(f"SKIP  {trial_key} (cached: {results['trials'][trial_key]['elapsed_sec']} s)")
        return results["trials"][trial_key]
    print(f"RUN   {trial_key} ...", flush=True)
    rec = run_measured(cmd, log_path)
    rec["command"] = [str(c) for c in cmd]
    results["trials"][trial_key] = rec
    save_results(results_path, results)
    print(
        f"DONE  {trial_key}: rc={rec['exit_code']} elapsed={rec['elapsed_sec']}s "
        f"peak={rec['peak_memory_gb']}GB cpu={rec['cpu_sec']}s cores={rec['avg_busy_cores']}",
        flush=True,
    )
    return rec


def summarize_repeats(trials):
    ok = [t for t in trials if t["exit_code"] == 0]
    if not ok:
        return {"ok_count": 0}
    return {
        "ok_count": len(ok),
        "elapsed_median_s": round(statistics.median(t["elapsed_sec"] for t in ok), 3),
        "elapsed_min_s": round(min(t["elapsed_sec"] for t in ok), 3),
        "elapsed_max_s": round(max(t["elapsed_sec"] for t in ok), 3),
        "peak_gb_median": round(statistics.median(t["peak_memory_gb"] for t in ok), 3),
        "peak_gb_max": round(max(t["peak_memory_gb"] for t in ok), 3),
        "cpu_median_s": round(statistics.median(t["cpu_sec"] for t in ok), 3),
        "cores_median": round(statistics.median(t["avg_busy_cores"] for t in ok), 2),
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin-dir", required=True, help="Folder containing built FUSION2 tools and Lazuli.exe")
    parser.add_argument("--out-dir", required=True, help="Folder for benchmark outputs and results.json")
    parser.add_argument("--input-root", default=r"K:\c_archive\fusion_lapis_runoff\input")
    parser.add_argument("--real-data-dir", default=r"C:\Users\Jacob\AppData\Local\national_scale\worktrees\FUSION2_unified\lazuli\src\test\testdata")
    parser.add_argument("--mode", choices=["correctness", "timing", "raster-io", "all"], default="correctness")
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--threads", type=int, default=24)
    args = parser.parse_args()

    bin_dir = Path(args.bin_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    results_path = out_dir / "results.json"
    results = load_results(results_path)

    input_root = Path(args.input_root)
    laz_region = input_root / "laz_region"
    laz_tile = input_root / "laz_tile" / "2024_hxip_california_albers_point_cloud_-88064_167936.laz"
    dtm_m = input_root / "dtm" / "dtm_m.tif"
    real_laz = Path(args.real_data_dir) / "real_data.laz"
    real_dtm = Path(args.real_data_dir) / "real_data_left.tif"

    gridmetrics_exe = bin_dir / "gridmetrics.exe"
    lazuli_exe = bin_dir / "Lazuli.exe"
    canopymodel_exe = bin_dir / "canopymodel.exe"
    canopystats_exe = bin_dir / "canopystats.exe"
    topometrics_exe = bin_dir / "topometrics.exe"
    qareport_exe = bin_dir / "qareport.exe"
    flightlines_exe = bin_dir / "flightlines.exe"
    intensity_exe = bin_dir / "intensityimage.exe"

    results["meta"] = {
        "bin_dir": str(bin_dir),
        "input_root": str(input_root),
        "threads": args.threads,
        "repeats": args.repeats,
        "laz_region_files": len(list(laz_region.glob("*.laz"))),
        "laz_region_gb": round(sum(p.stat().st_size for p in laz_region.glob("*.laz")) / (1024 ** 3), 3),
        "laz_tile_mb": round(laz_tile.stat().st_size / (1024 ** 2), 1),
        "dtm_mb": round(dtm_m.stat().st_size / (1024 ** 2), 1),
    }
    save_results(results_path, results)

    # ---- Correctness mode: laz_tile (NAIP3D) + real_data.laz (returns 1-7) ----
    if args.mode in ("correctness", "all"):
        print("=== Correctness comparisons ===", flush=True)
        # B1: NAIP3D single tile (17.1M points, 20 m cells)
        b1_f_dir = out_dir / "corr_b1_fusion"
        b1_l_dir = out_dir / "corr_b1_lazuli"
        b1_ini = out_dir / "corr_b1_lazuli.ini"
        write_lazuli_ini(b1_ini, laz_tile, dtm_m, b1_l_dir, 20, args.threads,
                         extra_lines=["skip-csm=", "skip-tao=", "skip-topo="])
        run_trial_cached(results, results_path, "corr_b1_fusion", [
            gridmetrics_exe, laz_tile, f"/ground:{dtm_m}", f"/outdir:{b1_f_dir}",
            "/cellsize:20", "/minht:2", "/strata:0.5,2,5,10,20,30", "/intstrata:0.5,2,5,10,20,30",
            "/strataraster", "/gridorigin:0,0", f"/threads:{args.threads}",
        ], out_dir / "logs" / "corr_b1_fusion.log")
        run_trial_cached(results, results_path, "corr_b1_lazuli", [
            lazuli_exe, "--nodefault", f"--ini-file={b1_ini}",
        ], out_dir / "logs" / "corr_b1_lazuli.log")
        f_tif = next(b1_f_dir.glob("*_gridmetrics.tif"))
        cmp_b1 = compare_fusion_and_lazuli(f_tif, b1_l_dir, 20.0, "B1_naip3d_tile_20m")
        results["comparisons"]["B1_naip3d_tile_20m"] = cmp_b1
        save_results(results_path, results)
        print(f"CMP   B1: matched={cmp_b1.get('matched_bands')} over_tol={cmp_b1.get('bands_with_diff_over_tol')} "
              f"max={cmp_b1.get('max_abs_diff_overall')} ({cmp_b1.get('worst_band')}) "
              f"one_sided_nan={cmp_b1.get('total_one_sided_nan')}", flush=True)

        # B4: real_data.laz (multi-return lidar, returns 1-7, 5 m cells)
        b4_f_dir = out_dir / "corr_b4_fusion"
        b4_l_dir = out_dir / "corr_b4_lazuli"
        b4_ini = out_dir / "corr_b4_lazuli.ini"
        write_lazuli_ini(b4_ini, real_laz, real_dtm, b4_l_dir, 5, args.threads,
                         extra_lines=["skip-csm=", "skip-tao=", "skip-topo="])
        run_trial_cached(results, results_path, "corr_b4_fusion", [
            gridmetrics_exe, real_laz, f"/ground:{real_dtm}", f"/outdir:{b4_f_dir}",
            "/cellsize:5", "/minht:2", "/strata:0.5,2,5,10,20,30", "/intstrata:0.5,2,5,10,20,30",
            "/strataraster", "/gridorigin:0,0", f"/threads:{args.threads}",
        ], out_dir / "logs" / "corr_b4_fusion.log")
        run_trial_cached(results, results_path, "corr_b4_lazuli", [
            lazuli_exe, "--nodefault", f"--ini-file={b4_ini}",
        ], out_dir / "logs" / "corr_b4_lazuli.log")
        f_tif4 = next(b4_f_dir.glob("*_gridmetrics.tif"))
        # real_data_left.tif covers only columns 0..9 (half of real_data.laz's 20 columns);
        # column 10 straddles the DTM edge where bilinear interpolation rules differ.
        cmp_b4 = compare_fusion_and_lazuli(f_tif4, b4_l_dir, 5.0, "B4_real_lidar_5m", trim_edge=0, trim_right=10)
        results["comparisons"]["B4_real_lidar_5m"] = cmp_b4
        save_results(results_path, results)
        print(f"CMP   B4: matched={cmp_b4.get('matched_bands')} over_tol={cmp_b4.get('bands_with_diff_over_tol')} "
              f"max={cmp_b4.get('max_abs_diff_overall')} ({cmp_b4.get('worst_band')}) "
              f"one_sided_nan={cmp_b4.get('total_one_sided_nan')}", flush=True)

    # ---- Quiet-machine timing mode: B1, B2 (36 files), B3 (multi-product) ----
    if args.mode in ("timing", "all"):
        print("=== Quiet-machine 3-repeat timings ===", flush=True)
        # B1: 1 warmup + N repeats
        for rep in range(0, args.repeats + 1):
            tag = "warmup" if rep == 0 else f"r{rep}"
            f_dir = out_dir / f"t_b1_f_{tag}"
            l_dir = out_dir / f"t_b1_l_{tag}"
            l_ini = out_dir / f"t_b1_l_{tag}.ini"
            write_lazuli_ini(l_ini, laz_tile, dtm_m, l_dir, 20, args.threads,
                             extra_lines=["skip-csm=", "skip-tao=", "skip-topo="])
            run_trial_cached(results, results_path, f"b1_fusion_{tag}", [
                gridmetrics_exe, laz_tile, f"/ground:{dtm_m}", f"/outdir:{f_dir}",
                "/cellsize:20", "/minht:2", "/strata:0.5,2,5,10,20,30", "/intstrata:0.5,2,5,10,20,30",
                "/strataraster", "/gridorigin:0,0", f"/threads:{args.threads}",
            ], out_dir / "logs" / f"b1_fusion_{tag}.log")
            run_trial_cached(results, results_path, f"b1_lazuli_{tag}", [
                lazuli_exe, "--nodefault", f"--ini-file={l_ini}",
            ], out_dir / "logs" / f"b1_lazuli_{tag}.log")

        # B2: 36-file region (6.18 GB, 20 m cells) -- warmup + N repeats
        for rep in range(0, args.repeats + 1):
            tag = "warmup" if rep == 0 else f"r{rep}"
            fp_dir = out_dir / f"t_b2_fp_{tag}"
            ti_dir = out_dir / f"t_b2_ti_{tag}"
            lz_dir = out_dir / f"t_b2_lz_{tag}"
            lz_ini = out_dir / f"t_b2_lz_{tag}.ini"
            write_lazuli_ini(lz_ini, laz_region, dtm_m, lz_dir, 20, args.threads,
                             extra_lines=["skip-csm=", "skip-tao=", "skip-topo="])
            # FUSION2 file-parallel (default maxmem 32 GB)
            run_trial_cached(results, results_path, f"b2_fusion_filepar_{tag}", [
                gridmetrics_exe, laz_region, f"/ground:{dtm_m}", f"/outdir:{fp_dir}",
                "/cellsize:20", "/minht:2", "/strata:0.5,2,5,10,20,30", "/intstrata:0.5,2,5,10,20,30",
                "/strataraster", f"/threads:{args.threads}",
            ], out_dir / "logs" / f"b2_fusion_filepar_{tag}.log")
            # FUSION2 tiled mode (matching December runoff parameters)
            run_trial_cached(results, results_path, f"b2_fusion_tiled_{tag}", [
                gridmetrics_exe, laz_region, f"/ground:{dtm_m}", f"/outdir:{ti_dir}",
                "/cellsize:20", "/minht:2", "/strata:0.5,2,5,10,20,30", "/intstrata:0.5,2,5,10,20,30",
                "/strataraster", "/tilesize:2040,2040", "/buffer:50", "/maxmem:0.000001",
                "/merge", f"/threads:{args.threads}",
            ], out_dir / "logs" / f"b2_fusion_tiled_{tag}.log")
            # Lazuli point metrics only
            run_trial_cached(results, results_path, f"b2_lazuli_{tag}", [
                lazuli_exe, "--nodefault", f"--ini-file={lz_ini}",
            ], out_dir / "logs" / f"b2_lazuli_{tag}.log")

        # Band-by-band comparison on 36-file region (r1)
        fp_tif = out_dir / "t_b2_fp_r1" / "project_gridmetrics.tif"
        if fp_tif.exists() and (out_dir / "t_b2_lz_r1").exists():
            cmp_b2 = compare_fusion_and_lazuli(fp_tif, out_dir / "t_b2_lz_r1", 20.0, "B2_naip3d_region_20m")
            results["comparisons"]["B2_naip3d_region_20m"] = cmp_b2
            save_results(results_path, results)
            print(f"CMP   B2: matched={cmp_b2.get('matched_bands')} over_tol={cmp_b2.get('bands_with_diff_over_tol')} "
                  f"max={cmp_b2.get('max_abs_diff_overall')} ({cmp_b2.get('worst_band')}) "
                  f"one_sided_nan={cmp_b2.get('total_one_sided_nan')}", flush=True)

        # B3: Multi-product pass on 17.1M-point laz_tile (1 run each)
        # (Lazuli one pass vs. FUSION2 separate tools for the same products)
        b3_lz_dir = out_dir / "t_b3_lazuli"
        b3_lz_ini = out_dir / "t_b3_lazuli.ini"
        write_lazuli_ini(b3_lz_ini, laz_tile, dtm_m, b3_lz_dir, 20, args.threads,
                         extra_lines=["csm-cellsize=1", "fine-int=", "skip-tao=", "qa-report=", "flightline-vector="])
        run_trial_cached(results, results_path, "b3_lazuli_all_in_one", [
            lazuli_exe, "--nodefault", f"--ini-file={b3_lz_ini}",
        ], out_dir / "logs" / "b3_lazuli_all_in_one.log")

        b3_f_dir = out_dir / "t_b3_fusion"
        b3_f_dir.mkdir(parents=True, exist_ok=True)
        b3_steps = [
            ("b3_fusion_gridmetrics", [
                gridmetrics_exe, laz_tile, f"/ground:{dtm_m}", f"/outdir:{b3_f_dir / 'gm'}",
                "/cellsize:20", "/minht:2", "/strata:0.5,2,5,10,20,30", "/intstrata:0.5,2,5,10,20,30",
                "/strataraster", "/gridorigin:0,0", f"/threads:{args.threads}",
            ]),
            ("b3_fusion_canopymodel", [
                canopymodel_exe, laz_tile, f"/ground:{dtm_m}", f"/output:{b3_f_dir / 'chm.tif'}",
                "/cellsize:1", "/gridorigin:0,0",
            ]),
            ("b3_fusion_canopystats", [
                canopystats_exe, b3_f_dir / "chm.tif", f"/output:{b3_f_dir / 'csm_stats.tif'}",
                "/cellsize:20",
            ]),
            ("b3_fusion_topometrics", [
                topometrics_exe, dtm_m, f"/output:{b3_f_dir / 'topo.tif'}",
                "/cellsize:20", "/metrics:elevation,slope,aspect,curvature,profile_curvature,plan_curvature,sri,tri,tpi",
                "/tpiradius:40,100,200",
            ]),
            ("b3_fusion_qareport", [
                qareport_exe, laz_tile, f"/outdir:{b3_f_dir / 'qa'}", f"/threads:{args.threads}",
            ]),
            ("b3_fusion_flightlines", [
                flightlines_exe, laz_tile, f"/output:{b3_f_dir / 'flightlines.gpkg'}", f"/threads:{args.threads}",
            ]),
            ("b3_fusion_intensityimage", [
                intensity_exe, laz_tile, f"/output:{b3_f_dir / 'fine_int.tif'}", "/cellsize:1",
                f"/threads:{args.threads}",
            ]),
        ]
        for key, cmd in b3_steps:
            run_trial_cached(results, results_path, key, cmd, out_dir / "logs" / f"{key}.log")

        # Save repeat summaries
        results["summaries"] = {}
        for prefix in ("b1_fusion", "b1_lazuli", "b2_fusion_filepar", "b2_fusion_tiled", "b2_lazuli"):
            reps = [results["trials"][f"{prefix}_r{r}"] for r in range(1, args.repeats + 1)
                    if f"{prefix}_r{r}" in results["trials"]]
            if reps:
                results["summaries"][prefix] = summarize_repeats(reps)
        save_results(results_path, results)

    # ---- Raster I/O comparison (B5): GeoTIFF vs COG vs VRT vs Lazuli ----
    if args.mode in ("raster-io", "all"):
        print("=== Raster I/O comparison (B5) ===", flush=True)
        cog_dir = out_dir / "b5_fusion_cog"
        run_trial_cached(results, results_path, "b5_fusion_cog", [
            gridmetrics_exe, laz_region, f"/ground:{dtm_m}", f"/outdir:{cog_dir}",
            "/cellsize:20", "/minht:2", "/strata:0.5,2,5,10,20,30", "/intstrata:0.5,2,5,10,20,30",
            "/strataraster", "/cog", f"/threads:{args.threads}",
        ], out_dir / "logs" / "b5_fusion_cog.log")

        candidates = {
            "fusion_filepar_gtiff": out_dir / "t_b2_fp_r1" / "project_gridmetrics.tif",
            "fusion_tiled_merged_gtiff": out_dir / "t_b2_ti_r1" / "project_gridmetrics_merged.tif",
            "fusion_tiled_vrt": out_dir / "t_b2_ti_r1" / "project_gridmetrics.vrt",
            "fusion_filepar_cog": cog_dir / "project_gridmetrics.tif",
        }
        lz_pm = out_dir / "t_b2_lz_r1" / "PointMetrics"
        if lz_pm.exists():
            lz_files = sorted(lz_pm.rglob("*.tif"))
            lz_total_mb = sum(p.stat().st_size for p in lz_files) / (1024 ** 2)
            t0 = time.perf_counter()
            for p in lz_files:
                with rasterio.open(p) as src:
                    _ = src.read()
            lz_read_s = time.perf_counter() - t0
            results["raster_io"]["lazuli_all_pointmetrics"] = {
                "file_count": len(lz_files),
                "size_mb": round(lz_total_mb, 2),
                "read_all_sec": round(lz_read_s, 3),
            }
        for label, path in candidates.items():
            if not path.exists():
                continue
            size_mb = path.stat().st_size / (1024 ** 2)
            if path.suffix.lower() == ".vrt":
                # Include underlying tile sizes for fair disk-footprint comparison.
                tile_bytes = sum(p.stat().st_size for p in path.parent.glob("tile_*.tif"))
                size_mb = tile_bytes / (1024 ** 2)
            t0 = time.perf_counter()
            with rasterio.open(path) as src:
                arr = src.read()
                band_count = src.count
                shape = list(src.shape)
            read_s = time.perf_counter() - t0
            results["raster_io"][label] = {
                "path": str(path),
                "bands": band_count,
                "shape": shape,
                "size_mb": round(size_mb, 2),
                "read_all_sec": round(read_s, 3),
            }
            print(f"IO    {label}: {band_count} bands, {size_mb:.2f} MB, read={read_s:.3f}s", flush=True)
        save_results(results_path, results)

    print(f"Results written to {results_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
