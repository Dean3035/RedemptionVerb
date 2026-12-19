#!/usr/bin/env python3
"""
RedemptionVerb Automated Offline QA Analyzer.

Strict dependency contract (per OpenSpec RV-QA-02 & design.md):
  - ONLY numpy and matplotlib (+ Python standard library); NO scipy.
  - Pure numpy.fft zero-phase 4th-order Butterworth bandpass filter foundation
    (500 Hz ~ 2 kHz) + ISO 3382 Schroeder T30 (-5 dB ~ -35 dB) RT60 estimator.
  - Outputs:
      * qa_report.json
      * spectrum_compare.png
      * envelope_rt60_duck.png
  - Returns exit code 0 ONLY if all stage assertions pass; non-zero otherwise.
"""

from __future__ import annotations

import argparse
import json
import math
import struct
import sys
from pathlib import Path
from typing import Any

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "SimHei", "DejaVu Sans"]
plt.rcParams["axes.unicode_minus"] = False


# ==============================================================================
# Pure NumPy WAV Reader (supports IEEE Float32 & PCM 16/24/32)
# ==============================================================================
def read_wav_float(path: Path) -> tuple[int, np.ndarray]:
    raw = path.read_bytes()
    if len(raw) < 12 or raw[0:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise ValueError(f"Invalid WAV header: {path}")

    pos = 12
    audio_format = None
    num_channels = None
    sample_rate = None
    bits_per_sample = None
    data_bytes = None

    while pos + 8 <= len(raw):
        chunk_id = raw[pos : pos + 4]
        chunk_size = struct.unpack_from("<I", raw, pos + 4)[0]
        chunk_start = pos + 8
        chunk_end = chunk_start + chunk_size
        if chunk_end > len(raw):
            raise ValueError(f"Truncated WAV chunk {chunk_id!r} in {path}")

        if chunk_id == b"fmt ":
            audio_format, num_channels, sample_rate, _, _, bits_per_sample = struct.unpack_from(
                "<HHIIHH", raw, chunk_start
            )
        elif chunk_id == b"data":
            data_bytes = raw[chunk_start:chunk_end]

        pos = chunk_end + (chunk_size & 1)

    if data_bytes is None or sample_rate is None or num_channels is None or bits_per_sample is None:
        raise ValueError(f"Missing fmt/data chunks in {path}")

    if audio_format == 3 and bits_per_sample == 32:
        samples = np.frombuffer(data_bytes, dtype="<f4").astype(np.float64)
    elif audio_format == 1 and bits_per_sample == 16:
        samples = np.frombuffer(data_bytes, dtype="<i2").astype(np.float64) / 32768.0
    elif audio_format == 1 and bits_per_sample == 32:
        samples = np.frombuffer(data_bytes, dtype="<i4").astype(np.float64) / 2147483648.0
    elif audio_format == 1 and bits_per_sample == 24:
        b = np.frombuffer(data_bytes, dtype=np.uint8).reshape(-1, 3)
        vals = (
            b[:, 0].astype(np.int32)
            | (b[:, 1].astype(np.int32) << 8)
            | (b[:, 2].astype(np.int32) << 16)
        )
        vals = np.where(vals >= 0x800000, vals - 0x1000000, vals)
        samples = vals.astype(np.float64) / 8388608.0
    else:
        raise ValueError(f"Unsupported WAV format={audio_format}, bits={bits_per_sample} in {path}")

    return int(sample_rate), samples.reshape(-1, int(num_channels))


# ==============================================================================
# Pure numpy.fft Zero-Phase 4th-Order Butterworth Bandpass Foundation
# ==============================================================================
def butterworth_bandpass_magnitude(
    freqs_hz: np.ndarray,
    low_hz: float = 500.0,
    high_hz: float = 2000.0,
    order: int = 4,
) -> np.ndarray:
    f = np.asarray(freqs_hz, dtype=np.float64)
    exp = 2 * order
    hp = np.zeros_like(f, dtype=np.float64)
    nonzero = f > 0.0
    with np.errstate(over="ignore", divide="ignore"):
        ratio_hp = np.minimum(low_hz / np.maximum(f[nonzero], 1e-12), 1e12)
        hp[nonzero] = 1.0 / np.sqrt(1.0 + np.power(ratio_hp, exp))
        ratio_lp = np.minimum(f / max(high_hz, 1e-12), 1e12)
        lp = 1.0 / np.sqrt(1.0 + np.power(ratio_lp, exp))
    return hp * lp


def butterworth_bandpass_zero_phase(
    signal: np.ndarray,
    sr: int,
    low_hz: float = 500.0,
    high_hz: float = 2000.0,
    order: int = 4,
) -> np.ndarray:
    x = np.asarray(signal, dtype=np.float64)
    if x.ndim == 2:
        return np.column_stack(
            [butterworth_bandpass_zero_phase(x[:, ch], sr, low_hz, high_hz, order) for ch in range(x.shape[1])]
        )

    n = x.shape[0]
    pad = min(n, sr)
    n_fft = 1 << int(math.ceil(math.log2(max(2, n + pad))))
    freqs = np.fft.rfftfreq(n_fft, d=1.0 / float(sr))
    h = butterworth_bandpass_magnitude(freqs, low_hz=low_hz, high_hz=high_hz, order=order)
    y = np.fft.irfft(np.fft.rfft(x, n=n_fft) * h, n=n_fft)
    return y[:n]


# ==============================================================================
# ISO 3382 Schroeder T30 (-5 dB ~ -35 dB) RT60 Estimator
# ==============================================================================
def estimate_rt60_schroeder_t30(
    ir: np.ndarray,
    sr: int,
    low_hz: float = 500.0,
    high_hz: float = 2000.0,
    order: int = 4,
) -> dict[str, Any]:
    mono = ir.mean(axis=1) if ir.ndim == 2 else np.asarray(ir, dtype=np.float64)
    filtered = butterworth_bandpass_zero_phase(mono, sr, low_hz=low_hz, high_hz=high_hz, order=order)

    # Start energy integration at earliest impulse arrival (>= 1% of peak) so early diffusion build-up isn't skipped
    peak_val = float(np.max(np.abs(filtered)))
    if peak_val <= 1e-12:
        return {"valid": False, "rt60_sec": 0.0, "edc_db": np.zeros(1), "t_sec": np.zeros(1)}
    onset_candidates = np.where(np.abs(filtered) >= peak_val * 0.05)[0]
    start_idx = int(onset_candidates[0]) if onset_candidates.size > 0 else int(np.argmax(np.abs(filtered)))

    tail = filtered[start_idx:]
    energy = tail * tail
    edc = np.cumsum(energy[::-1])[::-1]
    edc_max = float(edc[0]) if edc.size > 0 else 0.0
    if edc_max <= 1e-24:
        return {"valid": False, "rt60_sec": 0.0, "edc_db": np.zeros(1), "t_sec": np.zeros(1)}

    edc_db = 10.0 * np.log10(np.maximum(edc / edc_max, 1e-12))
    t_sec = np.arange(edc_db.size, dtype=np.float64) / float(sr)

    idx_m5 = np.where(edc_db <= -5.0)[0]
    idx_m35 = np.where(edc_db <= -35.0)[0]
    if idx_m5.size == 0 or idx_m35.size == 0 or idx_m35[0] <= idx_m5[0] + 10:
        return {"valid": False, "rt60_sec": 0.0, "edc_db": edc_db, "t_sec": t_sec}

    i0, i1 = int(idx_m5[0]), int(idx_m35[0])
    t_fit = t_sec[i0:i1]
    y_fit = edc_db[i0:i1]
    slope, intercept = np.polyfit(t_fit, y_fit, 1)
    if slope >= -1e-6:
        return {"valid": False, "rt60_sec": 0.0, "edc_db": edc_db, "t_sec": t_sec}

    rt60_sec = float(-60.0 / slope)
    return {
        "valid": True,
        "rt60_sec": rt60_sec,
        "slope_db_per_sec": float(slope),
        "intercept_db": float(intercept),
        "t_sec": t_sec,
        "edc_db": edc_db,
        "fit_range_sec": [float(t_sec[i0]), float(t_sec[i1])],
    }


def compute_spectrum_db(signal_2d: np.ndarray, sr: int, skip_sec: float = 0.0) -> tuple[np.ndarray, np.ndarray]:
    mono = signal_2d.mean(axis=1) if signal_2d.ndim == 2 else signal_2d
    start = int(round(skip_sec * sr))
    if start < mono.size - 8192:
        mono = mono[start:]
    n_fft = 8192
    hop = n_fft // 2
    if mono.size < n_fft:
        padded = np.zeros(n_fft, dtype=np.float64)
        padded[: mono.size] = mono
        frames = [padded]
    else:
        frames = [mono[i : i + n_fft] for i in range(0, mono.size - n_fft + 1, hop)]

    win = np.hanning(n_fft)
    win_norm = np.sum(win) / 2.0
    acc = np.zeros(n_fft // 2 + 1, dtype=np.float64)
    for fr in frames:
        mag = np.abs(np.fft.rfft(fr * win)) / win_norm
        acc += mag * mag
    acc /= max(1, len(frames))
    mag_db = 10.0 * np.log10(np.maximum(acc, 1e-18))
    freqs = np.fft.rfftfreq(n_fft, d=1.0 / float(sr))
    return freqs, mag_db


def band_mean_db(freqs: np.ndarray, spec_db: np.ndarray, f_lo: float, f_hi: float) -> float:
    mask = (freqs >= f_lo) & (freqs <= f_hi)
    if not np.any(mask):
        return -120.0
    lin = np.power(10.0, spec_db[mask] / 10.0)
    return float(10.0 * np.log10(max(float(np.mean(lin)), 1e-18)))


def compute_rms_envelope_db(signal_2d: np.ndarray, sr: int, win_ms: float = 20.0) -> tuple[np.ndarray, np.ndarray]:
    mono = signal_2d.mean(axis=1) if signal_2d.ndim == 2 else signal_2d
    win_n = max(1, int(round(sr * win_ms / 1000.0)))
    hop_n = max(1, win_n // 2)
    t_list = []
    db_list = []
    for start in range(0, mono.size - win_n + 1, hop_n):
        seg = mono[start : start + win_n]
        rms = math.sqrt(float(np.mean(seg * seg)))
        t_list.append((start + win_n * 0.5) / float(sr))
        db_list.append(20.0 * math.log10(max(rms, 1e-6)))
    return np.array(t_list, dtype=np.float64), np.array(db_list, dtype=np.float64)


def style_cyber_axes(fig: plt.Figure, axes: list[plt.Axes]) -> None:
    fig.patch.set_facecolor("#07090E")
    for ax in axes:
        ax.set_facecolor("#101520")
        ax.tick_params(colors="#93A4BD", labelsize=9)
        for spine in ax.spines.values():
            spine.set_color("#222C40")
        ax.grid(True, which="both", color="#162033", linewidth=0.6, alpha=0.9)


# ==============================================================================
# Stage: Phase 0 Verification & Plotting
# ==============================================================================
def analyze_phase0(out_dir: Path) -> int:
    checks: list[dict[str, Any]] = []

    def record(name: str, passed: bool, measured: float, threshold: str, detail: str) -> None:
        checks.append(
            {
                "name": name,
                "passed": bool(passed),
                "measured": float(measured),
                "threshold": threshold,
                "detail": detail,
            }
        )

    summary_path = out_dir / "tests_summary.json"
    if not summary_path.exists():
        print(f"[FAIL] Missing C++ test summary: {summary_path}", file=sys.stderr)
        return 1

    cpp_summary = json.loads(summary_path.read_text(encoding="utf-8"))
    cpp_passed = bool(cpp_summary.get("all_passed", False))
    cpp_avg_us = float(cpp_summary.get("avg_block_us_48k_256", 9999.0))
    record(
        "cpp_tests_summary_all_passed",
        cpp_passed and cpp_avg_us < 133.0,
        cpp_avg_us,
        "all_passed == true & avg_block_us < 133.0",
        f"cpp_all_passed={cpp_passed}, avg_block_us={cpp_avg_us:.3f}",
    )

    pairs = [
        ("sine", "phase0_sine_dry.wav", "phase0_sine_wet.wav"),
        ("pink", "phase0_pink_dry.wav", "phase0_pink_wet.wav"),
        ("vocal", "phase0_vocal_dry.wav", "phase0_vocal_wet.wav"),
        ("impulse", "phase0_impulse_dry.wav", "phase0_impulse_wet.wav"),
    ]
    wav_data: dict[str, tuple[int, np.ndarray, np.ndarray]] = {}
    for key, dry_name, wet_name in pairs:
        sr_d, dry = read_wav_float(out_dir / dry_name)
        sr_w, wet = read_wav_float(out_dir / wet_name)
        finite_ok = bool(np.all(np.isfinite(dry)) and np.all(np.isfinite(wet)))
        shape_ok = (sr_d == sr_w) and (dry.shape == wet.shape)
        max_err = float(np.max(np.abs(wet - dry))) if (finite_ok and shape_ok) else float("inf")
        record(
            f"wav_passthrough_{key}",
            finite_ok and shape_ok and max_err < 1e-6,
            max_err,
            "< 1e-6 & finite",
            f"sr={sr_w}, shape={list(wet.shape)}, max_abs_err={max_err:.3e}",
        )
        wav_data[key] = (sr_w, dry, wet)

    sr_m, m2s = read_wav_float(out_dir / "phase0_mono_to_stereo_out.wav")
    m2s_finite = bool(np.all(np.isfinite(m2s)))
    m2s_lr_diff = float(np.max(np.abs(m2s[:, 0] - m2s[:, 1]))) if m2s_finite else float("inf")
    m2s_rms_db = 20.0 * math.log10(max(float(np.sqrt(np.mean(m2s * m2s))), 1e-12))
    record(
        "wav_mono_to_stereo_symmetry",
        m2s_finite and m2s_lr_diff < 1e-6 and m2s_rms_db > -12.0,
        m2s_lr_diff,
        "L-R diff < 1e-6 & RMS > -12 dBFS",
        f"sr={sr_m}, lr_diff={m2s_lr_diff:.3e}, rms_db={m2s_rms_db:.2f}",
    )

    test_freqs = np.array([125.0, 500.0, 1000.0, 2000.0, 8000.0], dtype=np.float64)
    mag = butterworth_bandpass_magnitude(test_freqs, low_hz=500.0, high_hz=2000.0, order=4)
    mag_db = 20.0 * np.log10(np.maximum(mag, 1e-12))
    bw_ok = (
        abs(mag_db[1] - (-3.0103)) < 0.08
        and abs(mag_db[3] - (-3.0103)) < 0.08
        and abs(mag_db[2]) < 0.1
        and mag_db[0] < -45.0
        and mag_db[4] < -45.0
    )
    record(
        "butterworth_4th_zero_phase_selfcheck",
        bw_ok,
        float(mag_db[2]),
        "500Hz/2kHz=-3.01dB±0.08, 1kHz≈0dB, 125Hz/8kHz<-45dB",
        f"dB@[125,500,1k,2k,8k]={[round(float(v), 2) for v in mag_db]}",
    )

    sr_syn = 48000
    rng = np.random.default_rng(2026)
    t_syn = np.arange(int(sr_syn * 5.0), dtype=np.float64) / float(sr_syn)
    syn_ir = rng.standard_normal(t_syn.size) * np.power(10.0, -3.0 * t_syn / 2.0)
    rt60_res = estimate_rt60_schroeder_t30(syn_ir, sr_syn, low_hz=500.0, high_hz=2000.0, order=4)
    rt60_err_pct = abs(rt60_res["rt60_sec"] - 2.0) / 2.0 * 100.0 if rt60_res["valid"] else 999.0
    record(
        "schroeder_t30_rt60_selfcheck",
        rt60_res["valid"] and rt60_err_pct < 5.0,
        float(rt60_res["rt60_sec"]),
        "2.00 s ± 5%",
        f"measured_rt60={rt60_res['rt60_sec']:.4f} s, err={rt60_err_pct:.2f}%",
    )

    sr_pink, pink_dry, pink_wet = wav_data["pink"]
    freqs_p, dry_spec_db = compute_spectrum_db(pink_dry, sr_pink)
    _, wet_spec_db = compute_spectrum_db(pink_wet, sr_pink)

    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(10.5, 7.2), dpi=150)
    style_cyber_axes(fig, [ax1, ax2])
    valid_f = freqs_p >= 20.0
    ax1.semilogx(freqs_p[valid_f], dry_spec_db[valid_f], color="#00F0FF", linewidth=1.6, label="干声 Dry")
    ax1.semilogx(freqs_p[valid_f], wet_spec_db[valid_f], color="#FCEE0A", linewidth=1.3, linestyle="--", label="输出 Wet")
    ax1.set_title("RedemptionVerb Phase 0 · 干/湿声频谱对比", color="#F0F5FC", fontsize=12, fontweight="bold")
    ax1.set_xlim(20, 20000)
    ax1.set_ylim(-90, 0)
    ax1.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    f_grid = np.geomspace(20.0, 20000.0, 1200)
    bp_db = 20.0 * np.log10(np.maximum(butterworth_bandpass_magnitude(f_grid, 500.0, 2000.0, 4), 1e-6))
    ax2.semilogx(f_grid, bp_db, color="#2EF29B", linewidth=1.8, label="4 阶零相位 Butterworth 带通 (500Hz–2kHz)")
    ax2.set_xlim(20, 20000)
    ax2.set_ylim(-70, 5)
    ax2.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)
    fig.tight_layout(pad=1.6)
    spec_png = out_dir / "spectrum_compare.png"
    fig.savefig(spec_png, facecolor=fig.get_facecolor())
    plt.close(fig)

    sr_voc, voc_dry, voc_wet = wav_data["vocal"]
    t_env, dry_env_db = compute_rms_envelope_db(voc_dry, sr_voc)
    _, wet_env_db = compute_rms_envelope_db(voc_wet, sr_voc)
    fig2, (ax3, ax4) = plt.subplots(2, 1, figsize=(10.5, 7.2), dpi=150)
    style_cyber_axes(fig2, [ax3, ax4])
    ax3.plot(t_env, dry_env_db, color="#00F0FF", linewidth=1.6, label="模拟人声 Dry")
    ax3.plot(t_env, wet_env_db, color="#FCEE0A", linewidth=1.3, linestyle="--", label="Phase 0 输出")
    ax3.set_ylim(-95, 0)
    ax3.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)
    step = max(1, rt60_res["t_sec"].size // 1200)
    ax4.plot(rt60_res["t_sec"][::step], rt60_res["edc_db"][::step], color="#FCEE0A", linewidth=1.6, label=f"合成 2.00s EDC ({rt60_res['rt60_sec']:.3f}s)")
    ax4.set_xlim(0.0, 3.0)
    ax4.set_ylim(-70.0, 3.0)
    ax4.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)
    fig2.tight_layout(pad=1.6)
    env_png = out_dir / "envelope_rt60_duck.png"
    fig2.savefig(env_png, facecolor=fig2.get_facecolor())
    plt.close(fig2)

    return finalize_report(out_dir, "phase0", checks, cpp_summary, spec_png, env_png)


# ==============================================================================
# Stage: v0.1 (Phase 1 MVP Automated Gate - Task 2.7)
# ==============================================================================
def analyze_v01(out_dir: Path) -> int:
    checks: list[dict[str, Any]] = []

    def record(name: str, passed: bool, measured: float, threshold: str, detail: str) -> None:
        checks.append(
            {
                "name": name,
                "passed": bool(passed),
                "measured": float(measured),
                "threshold": threshold,
                "detail": detail,
            }
        )

    summary_path = out_dir / "tests_summary.json"
    if not summary_path.exists():
        print(f"[FAIL] Missing C++ test summary: {summary_path}", file=sys.stderr)
        return 1

    cpp_summary = json.loads(summary_path.read_text(encoding="utf-8"))
    cpp_passed = bool(cpp_summary.get("all_passed", False))
    cpp_avg_us = float(cpp_summary.get("avg_block_us_48k_256", 9999.0))
    record(
        "cpp_tests_summary_all_passed",
        cpp_passed and cpp_avg_us < 133.0,
        cpp_avg_us,
        "all_passed == true & avg_block_us < 133.0",
        f"cpp_all_passed={cpp_passed}, avg_block_us={cpp_avg_us:.3f}",
    )

    # 1. Multi-SR (44.1 / 48 / 96 kHz) & Size (10% / 90%) ISO 3382 500 Hz ~ 2 kHz T30 RT60 (+/-15%)
    ir_specs = [
        ("rt60_44100", "v01_ir_44100.wav", "44.1 kHz (size 55%)"),
        ("rt60_48000", "v01_ir_48000.wav", "48 kHz (size 55%)"),
        ("rt60_96000", "v01_ir_96000.wav", "96 kHz (size 55%)"),
        ("rt60_size10", "v01_ir_size10.wav", "48 kHz (size 10%)"),
        ("rt60_size90", "v01_ir_size90.wav", "48 kHz (size 90%)"),
    ]
    rt60_results: dict[str, dict[str, Any]] = {}
    for key, fname, label in ir_specs:
        sr, ir = read_wav_float(out_dir / fname)
        res = estimate_rt60_schroeder_t30(ir, sr, low_hz=500.0, high_hz=2000.0, order=4)
        rt60_val = float(res["rt60_sec"])
        err_pct = abs(rt60_val - 2.0) / 2.0 * 100.0 if res["valid"] else 999.0
        dc_abs = float(max(abs(np.mean(ir[:, 0])), abs(np.mean(ir[:, 1]))))
        ok = bool(res["valid"] and (1.70 <= rt60_val <= 2.30) and (dc_abs < 1e-4))
        record(
            f"v01_{key}",
            ok,
            rt60_val,
            "2.00 s ± 15% (1.70 ~ 2.30 s) & DC < 1e-4",
            f"{label}: RT60={rt60_val:.3f} s (err={err_pct:.1f}%), DC={dc_abs:.2e}",
        )
        rt60_results[key] = res

    # 2. Input Low/High Cut Attenuation (>= 10 dB at 60 Hz & 12 kHz)
    sr_p, pink_dry = read_wav_float(out_dir / "v01_pink_dry.wav")
    _, pink_clean = read_wav_float(out_dir / "v01_pink_clean.wav")
    _, pink_cut = read_wav_float(out_dir / "v01_pink_eq_cut.wav")
    _, pink_warm = read_wav_float(out_dir / "v01_pink_warm.wav")
    _, pink_vint = read_wav_float(out_dir / "v01_pink_vintage.wav")

    freqs_p, spec_dry = compute_spectrum_db(pink_dry, sr_p, skip_sec=0.5)
    _, spec_clean = compute_spectrum_db(pink_clean, sr_p, skip_sec=0.5)
    _, spec_cut = compute_spectrum_db(pink_cut, sr_p, skip_sec=0.5)
    _, spec_warm = compute_spectrum_db(pink_warm, sr_p, skip_sec=0.5)
    _, spec_vint = compute_spectrum_db(pink_vint, sr_p, skip_sec=0.5)

    att_60hz = band_mean_db(freqs_p, spec_clean, 48.0, 75.0) - band_mean_db(freqs_p, spec_cut, 48.0, 75.0)
    att_12khz = band_mean_db(freqs_p, spec_clean, 10500.0, 13500.0) - band_mean_db(freqs_p, spec_cut, 10500.0, 13500.0)
    record(
        "v01_eq_low_high_cut_attenuation",
        att_60hz >= 10.0 and att_12khz >= 10.0,
        min(att_60hz, att_12khz),
        "60 Hz >= 10 dB & 12 kHz >= 10 dB",
        f"att_60Hz={att_60hz:.2f} dB, att_12kHz={att_12khz:.2f} dB",
    )

    # 3. Three-Mode Coloration Differentiation (Warm harmonics + Vintage >= 6 dB > 10 kHz rolloff)
    vint_hf_rolloff = band_mean_db(freqs_p, spec_clean, 10000.0, 18000.0) - band_mean_db(freqs_p, spec_vint, 10000.0, 18000.0)
    sr_s, sine_clean = read_wav_float(out_dir / "v01_sine_clean.wav")
    _, sine_warm = read_wav_float(out_dir / "v01_sine_warm.wav")
    fs_s, sc_db = compute_spectrum_db(sine_clean, sr_s, skip_sec=0.4)
    _, sw_db = compute_spectrum_db(sine_warm, sr_s, skip_sec=0.4)
    # Compare 2nd + 3rd harmonic energy (2 kHz & 3 kHz) relative to fundamental (1 kHz)
    fund_c = band_mean_db(fs_s, sc_db, 960.0, 1040.0)
    harm_c = max(band_mean_db(fs_s, sc_db, 1950.0, 2050.0), band_mean_db(fs_s, sc_db, 2950.0, 3050.0)) - fund_c
    fund_w = band_mean_db(fs_s, sw_db, 960.0, 1040.0)
    harm_w = max(band_mean_db(fs_s, sw_db, 1950.0, 2050.0), band_mean_db(fs_s, sw_db, 2950.0, 3050.0)) - fund_w
    warm_harmonic_lift = harm_w - harm_c
    record(
        "v01_color_three_modes_differentiation",
        vint_hf_rolloff >= 6.0 and warm_harmonic_lift >= 10.0,
        vint_hf_rolloff,
        "vintage >10kHz rolloff >= 6 dB & warm harmonic lift >= 10 dB",
        f"vintage_hf_rolloff={vint_hf_rolloff:.2f} dB, warm_harm_rel={harm_w:.1f} dB vs clean={harm_c:.1f} dB (lift={warm_harmonic_lift:.1f} dB)",
    )

    # 4. SmartDucker Attenuation (>= 6 dB active) & 250 ms Recovery (+/- 2 dB vs same-timestamp duck=0% baseline!)
    sr_d, duck_dry = read_wav_float(out_dir / "v01_duck_dry.wav")
    _, duck_0 = read_wav_float(out_dir / "v01_duck_0.wav")
    _, duck_80 = read_wav_float(out_dir / "v01_duck_80.wav")
    t_env, env_dry = compute_rms_envelope_db(duck_dry, sr_d, win_ms=25.0)
    _, env_d0 = compute_rms_envelope_db(duck_0, sr_d, win_ms=25.0)
    _, env_d80 = compute_rms_envelope_db(duck_80, sr_d, win_ms=25.0)

    # Active vocal window (0.12 s .. 0.48 s and 1.62 s .. 1.98 s)
    active_mask = ((t_env >= 0.12) & (t_env <= 0.48)) | ((t_env >= 1.62) & (t_env <= 1.98))
    active_gr_db = float(np.mean(env_d0[active_mask] - env_d80[active_mask]))

    # Strictly per design.md line 157: compare at identical timestamp t = 0.75 s (250 ms after vocal pause at 0.50 s)
    rec_mask = (t_env >= 0.73) & (t_env <= 0.78)
    rec_diff_db = float(np.mean(env_d0[rec_mask] - env_d80[rec_mask]))
    record(
        "v01_smart_ducker_attenuation_and_250ms_recovery",
        active_gr_db >= 6.0 and abs(rec_diff_db) <= 2.0,
        active_gr_db,
        "active GR >= 6.0 dB & t=0.75s residual within +/-2.0 dB of duck=0%",
        f"active_gr={active_gr_db:.2f} dB, t=0.75s_residual={rec_diff_db:.2f} dB",
    )

    # 5. Freeze 5-Second Steady RMS Drift (<= +/-1.5 dB, peak <= 0 dBFS)
    sr_f, frz = read_wav_float(out_dir / "v01_freeze_active.wav")
    frz_mono = frz.mean(axis=1)
    sec_rms_db = []
    for sec in range(5):
        i0 = int(sr_f * (0.5 + sec))
        i1 = i0 + sr_f
        seg = frz_mono[i0:i1]
        sec_rms_db.append(20.0 * math.log10(max(float(np.sqrt(np.mean(seg * seg))), 1e-12)))
    frz_max_dev = max(abs(v - sec_rms_db[0]) for v in sec_rms_db)
    frz_peak = float(np.max(np.abs(frz)))
    record(
        "v01_freeze_5s_rms_stability",
        frz_max_dev <= 1.5 and frz_peak <= 1.0 and min(sec_rms_db) > -50.0,
        frz_max_dev,
        "max deviation <= 1.5 dB & peak <= 1.0 (0 dBFS)",
        f"sec_rms_db={[round(v, 2) for v in sec_rms_db]}, max_dev={frz_max_dev:.2f} dB, peak={frz_peak:.3f}",
    )

    # --------------------------------------------------------------------------
    # Plot 1: spectrum_compare.png (Cyberpunk 2077 Theme)
    # --------------------------------------------------------------------------
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(10.8, 7.6), dpi=150)
    style_cyber_axes(fig, [ax1, ax2])
    vf = freqs_p >= 20.0

    ax1.semilogx(freqs_p[vf], spec_dry[vf], color="#00F0FF", linewidth=1.4, alpha=0.85, label="干声 Dry（粉红噪声 -18 dBFS）")
    ax1.semilogx(freqs_p[vf], spec_clean[vf], color="#FCEE0A", linewidth=1.6, label="板式湿声 Clean（20 Hz – 20 kHz 全通）")
    ax1.semilogx(freqs_p[vf], spec_cut[vf], color="#FF003C", linewidth=1.6, label=f"板式湿声 EQ 高低切（200 Hz / 4 kHz，实测 -{att_60hz:.1f}/-{att_12khz:.1f} dB）")
    ax1.axvline(200.0, color="#00F0FF", linestyle=":", linewidth=0.9, alpha=0.7)
    ax1.axvline(4000.0, color="#FF003C", linestyle=":", linewidth=0.9, alpha=0.7)
    ax1.set_title("RedemptionVerb v0.1 · 干/湿声频谱与 12 dB/oct 高低切 SVF 对比", color="#F0F5FC", fontsize=12, fontweight="bold")
    ax1.set_xlabel("频率 (Hz)", color="#93A4BD", fontsize=9.5)
    ax1.set_ylabel("幅值 (dBFS)", color="#93A4BD", fontsize=9.5)
    ax1.set_xlim(20, 20000)
    ax1.set_ylim(-95, -5)
    ax1.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    ax2.semilogx(freqs_p[vf], spec_clean[vf], color="#00F0FF", linewidth=1.5, label="清澈现代 Clean")
    ax2.semilogx(freqs_p[vf], spec_warm[vf], color="#FCEE0A", linewidth=1.5, label=f"温暖模拟 Warm（谐波润色 +{warm_harmonic_lift:.1f} dB）")
    ax2.semilogx(freqs_p[vf], spec_vint[vf], color="#FF003C", linewidth=1.6, label=f"复古颗粒 Vintage（>10 kHz 滚降 -{vint_hf_rolloff:.1f} dB）")
    ax2.axvline(10000.0, color="#FCEE0A", linestyle="--", linewidth=0.9, alpha=0.6)
    ax2.set_title("三档质感染色频响分化对比（Clean / Warm / Vintage）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax2.set_xlabel("频率 (Hz)", color="#93A4BD", fontsize=9.5)
    ax2.set_ylabel("幅值 (dBFS)", color="#93A4BD", fontsize=9.5)
    ax2.set_xlim(20, 20000)
    ax2.set_ylim(-95, -5)
    ax2.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    fig.tight_layout(pad=1.6)
    spec_png = out_dir / "spectrum_compare.png"
    fig.savefig(spec_png, facecolor=fig.get_facecolor())
    plt.close(fig)

    # --------------------------------------------------------------------------
    # Plot 2: envelope_rt60_duck.png (RT60 Multi-SR + SmartDucker + Freeze 5s)
    # --------------------------------------------------------------------------
    fig2, (ax3, ax4, ax5) = plt.subplots(3, 1, figsize=(10.8, 9.6), dpi=150)
    style_cyber_axes(fig2, [ax3, ax4, ax5])

    colors_rt = {
        "rt60_44100": ("#00F0FF", "44.1 kHz"),
        "rt60_48000": ("#FCEE0A", "48 kHz"),
        "rt60_96000": ("#2EF29B", "96 kHz"),
        "rt60_size10": ("#FF7A00", "48k size=10%"),
        "rt60_size90": ("#FF003C", "48k size=90%"),
    }
    for k, (col, lbl) in colors_rt.items():
        r = rt60_results[k]
        step = max(1, r["t_sec"].size // 1000)
        ax3.plot(r["t_sec"][::step], r["edc_db"][::step], color=col, linewidth=1.4, label=f"{lbl} (T30={r['rt60_sec']:.2f}s)")
    ax3.axhline(-5.0, color="#93A4BD", linestyle=":", linewidth=0.8)
    ax3.axhline(-35.0, color="#93A4BD", linestyle=":", linewidth=0.8)
    ax3.set_title("ISO 3382 中频带 (500 Hz–2 kHz) Schroeder T30 RT60（标称 2.00 s ±15%）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax3.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9)
    ax3.set_ylabel("衰减能量 (dB)", color="#93A4BD", fontsize=9)
    ax3.set_xlim(0.0, 3.0)
    ax3.set_ylim(-65.0, 3.0)
    ax3.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5, ncol=3)

    ax4.plot(t_env, env_dry, color="#00F0FF", linewidth=1.1, alpha=0.65, label="干声激励（0.5s 发声 / 1.0s 停顿）")
    ax4.plot(t_env, env_d0, color="#FCEE0A", linewidth=1.5, label="湿声基准（Ducking = 0%）")
    ax4.plot(t_env, env_d80, color="#FF003C", linewidth=1.6, label=f"智能闪避（Ducking = 80%，发声压低 -{active_gr_db:.1f} dB，t=0.75s 残差 {rec_diff_db:+.2f} dB）")
    ax4.axvline(0.75, color="#2EF29B", linestyle="--", linewidth=1.0, alpha=0.8)
    ax4.set_title("SmartDucker 智能闪避包络对比（Attack 8 ms / Release 80 ms）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax4.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9)
    ax4.set_ylabel("RMS (dBFS)", color="#93A4BD", fontsize=9)
    ax4.set_ylim(-75, -5)
    ax4.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5)

    t_frz, env_frz = compute_rms_envelope_db(frz, sr_f, win_ms=50.0)
    ax5.plot(t_frz, env_frz, color="#FCEE0A", linewidth=1.6, label=f"Freeze 5 秒稳态包络（最大波动 {frz_max_dev:.2f} dB，峰值 {frz_peak:.2f}）")
    ax5.axhline(sec_rms_db[0] + 1.5, color="#FF003C", linestyle=":", linewidth=0.9)
    ax5.axhline(sec_rms_db[0] - 1.5, color="#FF003C", linestyle=":", linewidth=0.9)
    ax5.set_title("板式一键冻结 5 秒无漂移稳态验证（门限 ±1.5 dB）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax5.set_xlabel("冻结后时间 (s)", color="#93A4BD", fontsize=9)
    ax5.set_ylabel("RMS (dBFS)", color="#93A4BD", fontsize=9)
    ax5.set_xlim(0.0, 5.8)
    ax5.set_ylim(sec_rms_db[0] - 8.0, sec_rms_db[0] + 8.0)
    ax5.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5)

    fig2.tight_layout(pad=1.5)
    env_png = out_dir / "envelope_rt60_duck.png"
    fig2.savefig(env_png, facecolor=fig2.get_facecolor())
    plt.close(fig2)

    return finalize_report(out_dir, "v0.1", checks, cpp_summary, spec_png, env_png)


def finalize_report(
    out_dir: Path,
    stage: str,
    checks: list[dict[str, Any]],
    cpp_summary: dict[str, Any],
    spec_png: Path,
    env_png: Path,
) -> int:
    all_passed = all(c["passed"] for c in checks)
    report = {
        "stage": stage,
        "passed": all_passed,
        "outputs": {
            "spectrum_compare_png": str(spec_png.resolve()),
            "envelope_rt60_duck_png": str(env_png.resolve()),
        },
        "python_checks": checks,
        "cpp_summary": cpp_summary,
    }
    report_path = out_dir / "qa_report.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")

    print(f"=== RedemptionVerb Python QA Analyzer [--stage {stage}] ===")
    for c in checks:
        tag = "[PASS]" if c["passed"] else "[FAIL]"
        print(f"{tag} {c['name']} | measured={c['measured']} | threshold={c['threshold']} | {c['detail']}")
    print(f"Report : {report_path}")
    print(f"Plot 1 : {spec_png}")
    print(f"Plot 2 : {env_png}")

    if not all_passed:
        print(f"RESULT: {stage.upper()} PYTHON QA FAILED", file=sys.stderr)
        return 1

    print(f"RESULT: ALL {stage.upper()} PYTHON QA CHECKS PASSED")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="RedemptionVerb automated offline QA analyzer.")
    parser.add_argument(
        "--stage",
        default="v0.1",
        choices=["phase0", "v0.1", "v0.2", "v0.3", "v1.0"],
        help="Verification milestone stage.",
    )
    parser.add_argument(
        "--out-dir",
        default="build/qa_out",
        help="Directory containing test WAVs / tests_summary.json and output reports.",
    )
    args = parser.parse_args()
    out_dir = Path(args.out_dir)

    if args.stage == "phase0":
        return analyze_phase0(out_dir)
    if args.stage == "v0.1":
        return analyze_v01(out_dir)

    print(
        f"[ERROR] Stage '{args.stage}' analyzer is not implemented yet (currently v0.1).",
        file=sys.stderr,
    )
    return 2


if __name__ == "__main__":
    sys.exit(main())
