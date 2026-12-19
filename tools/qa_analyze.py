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

    # 5. Click-Free Bypass Transparent Passthrough (Freeze retired in v1.0; verifies dry == out < 1e-6)
    sr_bp, bp_dry = read_wav_float(out_dir / "v01_bypass_dry.wav")
    _, bp_out = read_wav_float(out_dir / "v01_bypass_out.wav")
    bp_n = min(bp_dry.shape[0], bp_out.shape[0])
    bp_diff = np.abs(bp_dry[:bp_n] - bp_out[:bp_n])
    bp_max_err = float(np.max(bp_diff)) if bp_n > 0 else 1.0
    bp_rms_db = 20.0 * math.log10(max(float(np.sqrt(np.mean(bp_diff * bp_diff))), 1e-12)) if bp_n > 0 else 0.0
    record(
        "v01_bypass_transparent_passthrough_wav",
        bp_max_err < 1e-6,
        bp_max_err,
        "max_abs_error < 1e-6 when bypass = ON",
        f"max_err={bp_max_err:.2e}, diff_rms={bp_rms_db:.1f} dBFS",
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

    t_bp, env_bp_dry = compute_rms_envelope_db(bp_dry[:bp_n], sr_bp, win_ms=20.0)
    _, env_bp_out = compute_rms_envelope_db(bp_out[:bp_n], sr_bp, win_ms=20.0)
    ax5.plot(t_bp, env_bp_dry, color="#00F0FF", linewidth=1.8, alpha=0.85, label="原声输入 Dry")
    ax5.plot(t_bp, env_bp_out, color="#FCEE0A", linestyle="--", linewidth=1.4, label=f"旁通输出 Bypass（最大误差 {bp_max_err:.2e}）")
    ax5.set_title("旁通直通零误差验证（Freeze 已于 v1.0 精简退场）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax5.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9)
    ax5.set_ylabel("RMS (dBFS)", color="#93A4BD", fontsize=9)
    ax5.set_ylim(-30.0, 2.0)
    ax5.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5)

    fig2.tight_layout(pad=1.5)
    env_png = out_dir / "envelope_rt60_duck.png"
    fig2.savefig(env_png, facecolor=fig2.get_facecolor())
    plt.close(fig2)

    return finalize_report(out_dir, "v0.1", checks, cpp_summary, spec_png, env_png)


# ==============================================================================
# Objective Acoustic Quality Helpers (Pure NumPy, Zero SciPy)
# ==============================================================================
def compute_steady_rms_db(signal_2d: np.ndarray, sr: int, skip_sec: float = 0.8) -> float:
    i0 = min(signal_2d.shape[0] - 1, int(round(skip_sec * sr)))
    seg = signal_2d[i0:]
    rms = math.sqrt(float(np.mean(seg * seg)))
    return 20.0 * math.log10(max(rms, 1e-12))


def compute_stereo_correlation(signal_2d: np.ndarray, sr: int, skip_sec: float = 0.8) -> float:
    i0 = min(signal_2d.shape[0] - 1, int(round(skip_sec * sr)))
    l = signal_2d[i0:, 0] - np.mean(signal_2d[i0:, 0])
    r = signal_2d[i0:, 1] - np.mean(signal_2d[i0:, 1])
    denom = math.sqrt(float(np.sum(l * l) * np.sum(r * r)))
    if denom <= 1e-18:
        return 1.0
    return float(np.clip(np.sum(l * r) / denom, -1.0, 1.0))


def compute_tail_spectral_crest_db(
    ir_2d: np.ndarray,
    sr: int,
    t_start: float = 0.25,
    t_end: float = 1.50,
    f_lo: float = 500.0,
    f_hi: float = 6000.0,
) -> float:
    """
    Anti-metallic-ringing metric: measures maximum narrowband peak above local
    sliding median (half-width ~120 Hz) in the 500 Hz - 6 kHz reverb tail.
    Uses Welch-averaged 4096-pt spectra (or fine 8192-pt overlapped frames) so
    random Gaussian Rayleigh fluctuations average out while true persistent
    comb/metallic resonances stand out sharply.
    """
    mono = ir_2d.mean(axis=1) if ir_2d.ndim == 2 else np.asarray(ir_2d, dtype=np.float64)
    i0 = int(round(t_start * sr))
    i1 = min(mono.size, int(round(t_end * sr)))
    seg = mono[i0:i1]
    if seg.size < 4096:
        return 99.0

    # Compensate exponential decay inside segment via 40 ms RMS envelope so later frames contribute equally
    win_env = max(1, int(round(0.040 * sr)))
    kernel = np.ones(win_env, dtype=np.float64) / float(win_env)
    env = np.sqrt(np.maximum(np.convolve(seg * seg, kernel, mode="same"), 1e-18))
    norm_seg = seg / env

    n_fft = 8192
    hop = n_fft // 4
    win = np.hanning(n_fft)
    frames = [norm_seg[k : k + n_fft] for k in range(0, norm_seg.size - n_fft + 1, hop)]
    if not frames:
        return 99.0

    psd = np.zeros(n_fft // 2 + 1, dtype=np.float64)
    for fr in frames:
        spec = np.fft.rfft(fr * win)
        psd += (spec.real * spec.real + spec.imag * spec.imag)
    psd /= float(len(frames))

    freqs = np.fft.rfftfreq(n_fft, d=1.0 / float(sr))
    mask = (freqs >= f_lo) & (freqs <= f_hi)
    mag_db = 10.0 * np.log10(np.maximum(psd[mask], 1e-18))

    # Sliding median over +/- 150 Hz (~25 bins on each side at 48k/8192)
    df = float(sr) / float(n_fft)
    half_w = max(8, int(round(150.0 / df)))
    n_bins = mag_db.size
    local_med = np.empty(n_bins, dtype=np.float64)
    for idx in range(n_bins):
        lo = max(0, idx - half_w)
        hi = min(n_bins, idx + half_w + 1)
        local_med[idx] = np.median(mag_db[lo:hi])

    crest_db = float(np.max(mag_db - local_med))
    return crest_db


def compute_echo_density_kurtosis(
    ir_2d: np.ndarray,
    sr: int,
    t_start: float = 0.080,
    t_end: float = 0.300,
) -> float:
    """
    Envelope-normalized sample kurtosis E[x^4] / (E[x^2])^2 in 80..300 ms build-up.
    Ideal dense Gaussian reverb tail = 3.0; sparse metallic/flutter echoes > 10.0.
    """
    mono = ir_2d.mean(axis=1) if ir_2d.ndim == 2 else np.asarray(ir_2d, dtype=np.float64)
    i0 = int(round(t_start * sr))
    i1 = min(mono.size, int(round(t_end * sr)))
    seg = mono[i0:i1]
    if seg.size < 256:
        return 99.0

    win_env = max(1, int(round(0.020 * sr)))
    kernel = np.ones(win_env, dtype=np.float64) / float(win_env)
    env = np.sqrt(np.maximum(np.convolve(seg * seg, kernel, mode="same"), 1e-18))
    x = seg / env
    x = x - np.mean(x)
    m2 = float(np.mean(x * x))
    if m2 <= 1e-18:
        return 99.0
    m4 = float(np.mean((x * x) * (x * x)))
    return m4 / (m2 * m2)


# ==============================================================================
# Stage: v0.2 (Phase 2 Multi-Space FDN + Three-Way Calibration + Acoustic QA)
# ==============================================================================
def analyze_v02(out_dir: Path) -> int:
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
        cpp_passed and cpp_avg_us < 240.0,
        cpp_avg_us,
        "all_passed == true & avg_block_us < 240.0",
        f"cpp_all_passed={cpp_passed}, avg_block_us={cpp_avg_us:.3f}",
    )

    mode_meta = [
        (0, "Plate", "板式 Plate", "#FCEE0A"),
        (1, "Room", "房间 Room", "#00F0FF"),
        (2, "Chamber", "混响室 Chamber", "#2EF29B"),
        (3, "Hall", "大厅 Hall", "#FF7A00"),
        (4, "Cathedral", "教堂 Cathedral", "#C46BFF"),
        (5, "Space", "深空 Space", "#FF003C"),
    ]

    # 1. Loudness Matching across all 6 modes (max_RMS - min_RMS <= 1.5 dB)
    #    + Mono Compatibility (L-R < -90 dBFS & RMS drop <= 4.5 dB)
    #    + Stereo Correlation IACC ([-0.05, +0.75])
    mode_rms_db: list[float] = []
    mode_mono_drop_db: list[float] = []
    mode_mono_diff_db: list[float] = []
    mode_corr: list[float] = []
    mode_specs: list[tuple[np.ndarray, np.ndarray]] = []

    for m, short_en, _, _ in mode_meta:
        sr_p, pink_w = read_wav_float(out_dir / f"v02_pink_mode{m}.wav")
        _, mono_w = read_wav_float(out_dir / f"v02_mono_mode{m}.wav")

        rms_st = compute_steady_rms_db(pink_w, sr_p, skip_sec=0.8)
        rms_mo = compute_steady_rms_db(mono_w, sr_p, skip_sec=0.8)
        i0 = int(round(0.8 * sr_p))
        diff_rms = math.sqrt(float(np.mean((mono_w[i0:, 0] - mono_w[i0:, 1]) ** 2)))
        diff_db = 20.0 * math.log10(max(diff_rms, 1e-12))

        mode_rms_db.append(rms_st)
        mode_mono_drop_db.append(rms_st - rms_mo)
        mode_mono_diff_db.append(diff_db)
        mode_corr.append(compute_stereo_correlation(pink_w, sr_p, skip_sec=0.8))
        mode_specs.append(compute_spectrum_db(pink_w, sr_p, skip_sec=0.8))

    rms_spread = max(mode_rms_db) - min(mode_rms_db)
    rms_detail = ", ".join(f"{mode_meta[i][1]}={mode_rms_db[i]:.2f}dB" for i in range(6))
    record(
        "v02_6modes_loudness_matching",
        rms_spread <= 1.5,
        rms_spread,
        "max_RMS - min_RMS <= 1.5 dB across all 6 modes",
        f"spread={rms_spread:.2f} dB | {rms_detail}",
    )

    worst_drop = max(mode_mono_drop_db)
    worst_diff = max(mode_mono_diff_db)
    mono_detail = ", ".join(f"{mode_meta[i][1]}={mode_mono_drop_db[i]:.2f}dB" for i in range(6))
    record(
        "v02_6modes_mono_compatibility",
        worst_diff < -90.0 and worst_drop <= 4.5,
        worst_drop,
        "L-R < -90 dBFS & RMS drop <= 4.5 dB across all 6 modes",
        f"worst_L-R={worst_diff:.1f} dB, worst_drop={worst_drop:.2f} dB | {mono_detail}",
    )

    corr_ok = all(-0.05 <= c <= 0.75 for c in mode_corr)
    corr_detail = ", ".join(f"{mode_meta[i][1]}={mode_corr[i]:+.2f}" for i in range(6))
    record(
        "v02_acoustic_stereo_correlation_iacc",
        corr_ok,
        float(min(mode_corr)),
        "IACC in [-0.05, +0.75] across all 6 modes (wide & phase-safe)",
        corr_detail,
    )

    # 2. All 6 Modes ISO 3382 Midband (500Hz-2kHz) T30 RT60 (+/-15%)
    #    + Anti-Metallic-Ringing Spectral Crest (< 18 dB)
    #    + Smooth Echo Density Kurtosis (< 8.0)
    rt60_modes: list[dict[str, Any]] = []
    crest_vals: list[float] = []
    kurt_vals: list[float] = []
    all_rt60_ok = True
    worst_rt60_err = 0.0
    rt60_parts: list[str] = []

    for m, short_en, _, _ in mode_meta:
        sr_ir, ir = read_wav_float(out_dir / f"v02_ir_mode{m}.wav")
        res = estimate_rt60_schroeder_t30(ir, sr_ir, low_hz=500.0, high_hz=2000.0, order=4)
        rt_val = float(res["rt60_sec"])
        err_pct = abs(rt_val - 2.0) / 2.0 * 100.0 if res["valid"] else 999.0
        dc_abs = float(max(abs(np.mean(ir[:, 0])), abs(np.mean(ir[:, 1]))))
        if not (res["valid"] and 1.70 <= rt_val <= 2.30 and dc_abs < 1e-4):
            all_rt60_ok = False
        worst_rt60_err = max(worst_rt60_err, err_pct)
        rt60_modes.append(res)
        rt60_parts.append(f"{short_en}={rt_val:.2f}s({err_pct:.1f}%)")

        crest_vals.append(compute_tail_spectral_crest_db(ir, sr_ir))
        kurt_vals.append(compute_echo_density_kurtosis(ir, sr_ir))

    record(
        "v02_6modes_rt60_midband",
        all_rt60_ok,
        worst_rt60_err,
        "all 6 modes 2.00 s +/- 15% (1.70 ~ 2.30 s) & DC < 1e-4",
        ", ".join(rt60_parts),
    )

    # Extra FDN Hall Multi-SR (44.1/96 kHz) & Size (10%/90%) RT60 verification
    fdn_extra_specs = [
        ("hall_44.1k", "v02_ir_hall_44100.wav"),
        ("hall_96k", "v02_ir_hall_96000.wav"),
        ("hall_size10", "v02_ir_hall_size10.wav"),
        ("hall_size90", "v02_ir_hall_size90.wav"),
    ]
    fdn_extra_ok = True
    fdn_extra_worst = 0.0
    fdn_extra_parts: list[str] = []
    for lbl, fname in fdn_extra_specs:
        sr_e, ir_e = read_wav_float(out_dir / fname)
        res_e = estimate_rt60_schroeder_t30(ir_e, sr_e, low_hz=500.0, high_hz=2000.0, order=4)
        rt_e = float(res_e["rt60_sec"])
        err_e = abs(rt_e - 2.0) / 2.0 * 100.0 if res_e["valid"] else 999.0
        if not (res_e["valid"] and 1.70 <= rt_e <= 2.30):
            fdn_extra_ok = False
        fdn_extra_worst = max(fdn_extra_worst, err_e)
        fdn_extra_parts.append(f"{lbl}={rt_e:.2f}s({err_e:.1f}%)")

    record(
        "v02_fdn_multisr_and_size_rt60",
        fdn_extra_ok,
        fdn_extra_worst,
        "FDN Hall 44.1k/96k & size 10%/90% within 2.00 s +/- 15%",
        ", ".join(fdn_extra_parts),
    )

    worst_crest = max(crest_vals)
    crest_detail = ", ".join(f"{mode_meta[i][1]}={crest_vals[i]:.1f}dB" for i in range(6))
    record(
        "v02_acoustic_anti_metallic_ringing",
        worst_crest < 18.0,
        worst_crest,
        "max narrowband tail crest (500Hz-6kHz) < 18.0 dB across all 6 modes",
        crest_detail,
    )

    worst_kurt = max(kurt_vals)
    kurt_detail = ", ".join(f"{mode_meta[i][1]}={kurt_vals[i]:.2f}" for i in range(6))
    record(
        "v02_acoustic_echo_density_kurtosis",
        worst_kurt < 8.0,
        worst_kurt,
        "80..300 ms echo-density kurtosis < 8.0 across all 6 modes (Gaussian=3.0)",
        kurt_detail,
    )

    # --------------------------------------------------------------------------
    # Plot 1: spectrum_compare.png (6-Mode Spectra + Loudness/Mono/Correlation Bars)
    # --------------------------------------------------------------------------
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(11.2, 8.0), dpi=150)
    style_cyber_axes(fig, [ax1, ax2])

    for i, (_, _, cn_lbl, col) in enumerate(mode_meta):
        f_arr, s_db = mode_specs[i]
        vf = f_arr >= 20.0
        ax1.semilogx(f_arr[vf], s_db[vf], color=col, linewidth=1.45, alpha=0.92,
                     label=f"{cn_lbl} ({mode_rms_db[i]:.2f} dBFS)")

    ax1.set_title(
        f"RedemptionVerb v0.2 · 六种混响空间稳态频谱对比（响度极差 {rms_spread:.2f} dB ≤ 1.5 dB）",
        color="#F0F5FC", fontsize=12, fontweight="bold",
    )
    ax1.set_xlabel("频率 (Hz)", color="#93A4BD", fontsize=9.5)
    ax1.set_ylabel("幅值 (dBFS)", color="#93A4BD", fontsize=9.5)
    ax1.set_xlim(20, 20000)
    ax1.set_ylim(-85, -15)
    ax1.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5, ncol=3)

    x_idx = np.arange(6)
    bar_w = 0.28
    mean_rms = float(np.mean(mode_rms_db))
    rel_rms = [v - mean_rms for v in mode_rms_db]
    ax2.bar(x_idx - bar_w, rel_rms, width=bar_w, color="#FCEE0A", label="相对均值响度偏差 (dB, 门限极差 ≤1.5)")
    ax2.bar(x_idx, mode_mono_drop_db, width=bar_w, color="#00F0FF", label="单声道折叠跌落 (dB, 门限 ≤4.5)")
    ax2.bar(x_idx + bar_w, [c * 5.0 for c in mode_corr], width=bar_w, color="#2EF29B", label="立体声相关度 IACC (×5 缩放显示)")
    ax2.axhline(0.0, color="#93A4BD", linewidth=0.8)
    ax2.axhline(4.5, color="#FF003C", linestyle="--", linewidth=0.9, alpha=0.8)
    ax2.set_xticks(x_idx)
    ax2.set_xticklabels([m[2] for m in mode_meta], color="#F0F5FC", fontsize=9.5)
    ax2.set_ylabel("指标值 (dB / 缩放)", color="#93A4BD", fontsize=9.5)
    ax2.set_title(
        f"三项声学健康度总览 · 防金属共振峰值 ≤{worst_crest:.1f} dB · 回声密度峰度 ≤{worst_kurt:.2f}",
        color="#F0F5FC", fontsize=11.5, fontweight="bold",
    )
    ax2.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5, ncol=3)

    fig.tight_layout(pad=1.6)
    spec_png = out_dir / "spectrum_compare.png"
    fig.savefig(spec_png, facecolor=fig.get_facecolor())
    plt.close(fig)

    # --------------------------------------------------------------------------
    # Plot 2: envelope_rt60_duck.png (6-Mode Schroeder RT60 + 100ms Mode-Switch)
    # --------------------------------------------------------------------------
    fig2, (ax3, ax4) = plt.subplots(2, 1, figsize=(11.2, 7.6), dpi=150)
    style_cyber_axes(fig2, [ax3, ax4])

    for i, (_, _, cn_lbl, col) in enumerate(mode_meta):
        r = rt60_modes[i]
        step = max(1, r["t_sec"].size // 1000)
        ax3.plot(r["t_sec"][::step], r["edc_db"][::step], color=col, linewidth=1.5,
                 label=f"{cn_lbl} (T30={r['rt60_sec']:.2f}s)")
    ax3.axhline(-5.0, color="#93A4BD", linestyle=":", linewidth=0.8)
    ax3.axhline(-35.0, color="#93A4BD", linestyle=":", linewidth=0.8)
    ax3.set_title("六种模式 ISO 3382 中频带 (500 Hz–2 kHz) Schroeder T30 RT60（标称 2.00 s ±15%）",
                  color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax3.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9.5)
    ax3.set_ylabel("衰减能量 (dB)", color="#93A4BD", fontsize=9.5)
    ax3.set_xlim(0.0, 3.0)
    ax3.set_ylim(-65.0, 3.0)
    ax3.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5, ncol=3)

    sr_sw, sw_wav = read_wav_float(out_dir / "v02_mode_switch_100ms.wav")
    t_sw = np.arange(sw_wav.shape[0], dtype=np.float64) / float(sr_sw)
    win_mask = (t_sw >= 0.30) & (t_sw <= 0.55)
    ax4.plot(t_sw[win_mask] * 1000.0, sw_wav[win_mask, 0], color="#FCEE0A", linewidth=0.9, alpha=0.9, label="左声道 L 波形")
    ax4.plot(t_sw[win_mask] * 1000.0, sw_wav[win_mask, 1], color="#00F0FF", linewidth=0.8, alpha=0.65, label="右声道 R 波形")
    for ms_mark, y_frac, tag in [
        (350.0, 0.88, "Plate→Room"),
        (362.0, 0.74, "→Hall(排队)"),
        (415.0, 0.88, "→Cathedral"),
    ]:
        ax4.axvline(ms_mark, color="#FF003C", linestyle="--", linewidth=1.0, alpha=0.85)
        ax4.text(
            ms_mark + 1.8, y_frac, tag,
            transform=ax4.get_xaxis_transform(),
            color="#FF003C", fontsize=8.5, fontweight="bold",
            bbox=dict(facecolor="#07090E", edgecolor="#FF003C", alpha=0.85, pad=1.8, linewidth=0.7),
        )
    ax4.set_title("100 ms 内四连切模式波形特写（双槽 20 ms 余弦淡变 + pendingMode 排队，零爆音）",
                  color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax4.set_xlabel("时间 (ms)", color="#93A4BD", fontsize=9.5)
    ax4.set_ylabel("振幅", color="#93A4BD", fontsize=9.5)
    ax4.set_xlim(300.0, 550.0)
    ax4.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5)

    fig2.tight_layout(pad=1.6)
    env_png = out_dir / "envelope_rt60_duck.png"
    fig2.savefig(env_png, facecolor=fig2.get_facecolor())
    plt.close(fig2)

    return finalize_report(out_dir, "v0.2", checks, cpp_summary, spec_png, env_png)


# ==============================================================================
# Stage: v0.3 (Phase 3 Shimmer / Nonlin + bass_mult + 1D Drag EQ)
# ==============================================================================
def analyze_v03(out_dir: Path) -> int:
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
        cpp_passed and cpp_avg_us < 240.0,
        cpp_avg_us,
        "all_passed == true & avg_block_us < 240.0",
        f"cpp_all_passed={cpp_passed}, max_engine_block_us={cpp_avg_us:.3f}",
    )

    # 1. Shimmer +12st 880 Hz (+/-15 Hz) Peak >= 12 dB above adjacent floor in t=1.0..4.0 s
    sr_sh, sh_oct = read_wav_float(out_dir / "v03_shimmer_440_oct.wav")
    _, sh_fifth = read_wav_float(out_dir / "v03_shimmer_440_fifth.wav")
    _, sh_dual = read_wav_float(out_dir / "v03_shimmer_440_dual.wav")

    def compute_window_spectrum(sig_2d: np.ndarray, sr: int, t0: float, t1: float) -> tuple[np.ndarray, np.ndarray]:
        mono = sig_2d.mean(axis=1)
        seg = mono[int(round(t0 * sr)) : min(mono.size, int(round(t1 * sr)))]
        n_fft = 16384
        hop = n_fft // 4
        win = np.hanning(n_fft)
        win_norm = np.sum(win) / 2.0
        frames = [seg[i : i + n_fft] for i in range(0, max(1, seg.size - n_fft + 1), hop) if i + n_fft <= seg.size]
        acc = np.zeros(n_fft // 2 + 1, dtype=np.float64)
        for fr in frames:
            mag = np.abs(np.fft.rfft(fr * win)) / win_norm
            acc += mag * mag
        acc /= max(1, len(frames))
        return np.fft.rfftfreq(n_fft, d=1.0 / float(sr)), 10.0 * np.log10(np.maximum(acc, 1e-18))

    f_sh, spec_oct = compute_window_spectrum(sh_oct, sr_sh, 1.0, 4.0)
    _, spec_fifth = compute_window_spectrum(sh_fifth, sr_sh, 1.0, 4.0)
    _, spec_dual = compute_window_spectrum(sh_dual, sr_sh, 1.0, 4.0)

    mask_880 = (f_sh >= 865.0) & (f_sh <= 895.0)
    mask_adj_880 = ((f_sh >= 720.0) & (f_sh <= 820.0)) | ((f_sh >= 940.0) & (f_sh <= 1040.0))
    peak_880_db = float(np.max(spec_oct[mask_880]))
    floor_880_db = float(np.median(spec_oct[mask_adj_880]))
    lift_880_db = peak_880_db - floor_880_db

    mask_659 = (f_sh >= 644.0) & (f_sh <= 674.0)
    mask_adj_659 = ((f_sh >= 540.0) & (f_sh <= 600.0)) | ((f_sh >= 720.0) & (f_sh <= 780.0))
    lift_659_db = float(np.max(spec_fifth[mask_659])) - float(np.median(spec_fifth[mask_adj_659]))

    dual_corr = compute_stereo_correlation(sh_dual[int(sr_sh * 1.0) : int(sr_sh * 3.5)], sr_sh, skip_sec=0.0)

    record(
        "v03_shimmer_880hz_octave_peak",
        lift_880_db >= 12.0 and lift_659_db >= 10.0,
        lift_880_db,
        "880 Hz +/-15 Hz lift >= 12.0 dB in t=1..4s (+7st >= 10 dB)",
        f"+12st_880Hz_lift={lift_880_db:.1f} dB (peak={peak_880_db:.1f}, floor={floor_880_db:.1f}), "
        f"+7st_659Hz_lift={lift_659_db:.1f} dB, dual_IACC={dual_corr:+.2f}",
    )

    # 2. Nonlin 0.40s Gate Plateau (0.05..0.35s) & Steep Cutoff (>= 30 dB drop within 80 ms after 0.40s)
    sr_nl, nl_ir = read_wav_float(out_dir / "v03_nonlin_ir_040.wav")
    t_nl, env_nl = compute_rms_envelope_db(nl_ir, sr_nl, win_ms=12.0)

    def win_rms_db(sig_2d: np.ndarray, sr: int, t0: float, t1: float) -> float:
        seg = sig_2d[int(round(t0 * sr)) : min(sig_2d.shape[0], int(round(t1 * sr)))]
        return 20.0 * math.log10(max(math.sqrt(float(np.mean(seg * seg))), 1e-12))

    plat_db = win_rms_db(nl_ir, sr_nl, 0.05, 0.35)
    sub_p1 = win_rms_db(nl_ir, sr_nl, 0.05, 0.15)
    sub_p2 = win_rms_db(nl_ir, sr_nl, 0.15, 0.25)
    sub_p3 = win_rms_db(nl_ir, sr_nl, 0.25, 0.35)
    plat_flatness = max(sub_p1, sub_p2, sub_p3) - min(sub_p1, sub_p2, sub_p3)
    post_cut_db = win_rms_db(nl_ir, sr_nl, 0.48, 0.60)
    cutoff_drop_db = plat_db - post_cut_db

    record(
        "v03_nonlin_gate_plateau_and_cutoff",
        cutoff_drop_db >= 30.0 and plat_flatness <= 6.0 and plat_db > -65.0,
        cutoff_drop_db,
        "0.05..0.35s flat plateau (<=6 dB ripple) & >= 30 dB drop by t=0.48s",
        f"plateau={plat_db:.1f} dB (ripple={plat_flatness:.1f} dB), post_0.48s={post_cut_db:.1f} dB, drop={cutoff_drop_db:.1f} dB",
    )

    # 3. Bass Mult LF (125 Hz) vs Mid (1 kHz) RT60 Separation on Hall @ 2.0 s (RV-DSP-04)
    sr_b, ir_b035 = read_wav_float(out_dir / "v03_bass_hall_035.wav")
    _, ir_b180 = read_wav_float(out_dir / "v03_bass_hall_180.wav")

    rt_125_lo = estimate_rt60_schroeder_t30(ir_b035, sr_b, low_hz=88.0, high_hz=177.0, order=4)
    rt_125_hi = estimate_rt60_schroeder_t30(ir_b180, sr_b, low_hz=88.0, high_hz=177.0, order=4)
    rt_1k_lo = estimate_rt60_schroeder_t30(ir_b035, sr_b, low_hz=707.0, high_hz=1414.0, order=4)
    rt_1k_hi = estimate_rt60_schroeder_t30(ir_b180, sr_b, low_hz=707.0, high_hz=1414.0, order=4)

    lf_ratio = (rt_125_hi["rt60_sec"] / max(rt_125_lo["rt60_sec"], 1e-4)) if (rt_125_lo["valid"] and rt_125_hi["valid"]) else 0.0
    mid_delta_pct = abs(rt_1k_hi["rt60_sec"] - rt_1k_lo["rt60_sec"]) / 2.0 * 100.0 if (rt_1k_lo["valid"] and rt_1k_hi["valid"]) else 999.0
    bass_ok = (lf_ratio >= 2.0) and (mid_delta_pct <= 20.0) and (1.60 <= rt_1k_lo["rt60_sec"] <= 2.40) and (1.60 <= rt_1k_hi["rt60_sec"] <= 2.40)

    record(
        "v03_bass_mult_lf_vs_mid_separation",
        bass_ok,
        lf_ratio,
        "125 Hz RT60 ratio (1.80x / 0.35x) >= 2.0 & 1 kHz change <= 20%",
        f"125Hz: {rt_125_lo['rt60_sec']:.2f}s -> {rt_125_hi['rt60_sec']:.2f}s (ratio={lf_ratio:.2f}x) | "
        f"1kHz: {rt_1k_lo['rt60_sec']:.2f}s -> {rt_1k_hi['rt60_sec']:.2f}s (delta={mid_delta_pct:.1f}%)",
    )

    # 4. Loudness Reference Check for Shimmer & Nonlin (target ~ -25.67 dBFS anchored to Plate)
    sr_sp, pink_sh = read_wav_float(out_dir / "v03_pink_shimmer.wav")
    _, pink_nl = read_wav_float(out_dir / "v03_pink_nonlin.wav")
    rms_sh = compute_steady_rms_db(pink_sh, sr_sp, skip_sec=0.8)
    rms_nl = compute_steady_rms_db(pink_nl, sr_sp, skip_sec=0.8)
    sh_corr = compute_stereo_correlation(pink_sh, sr_sp, skip_sec=0.8)
    nl_corr = compute_stereo_correlation(pink_nl, sr_sp, skip_sec=0.8)
    record(
        "v03_shimmer_nonlin_loudness_and_iacc",
        abs(rms_sh - (-25.67)) <= 2.5 and abs(rms_nl - (-25.67)) <= 2.5 and (-0.05 <= sh_corr <= 0.75) and (-0.05 <= nl_corr <= 0.75),
        max(abs(rms_sh - (-25.67)), abs(rms_nl - (-25.67))),
        "within +/-2.5 dB of -25.67 dBFS baseline & IACC in [-0.05, +0.75]",
        f"Shimmer={rms_sh:.2f} dBFS (IACC={sh_corr:+.2f}), Nonlin={rms_nl:.2f} dBFS (IACC={nl_corr:+.2f})",
    )

    # --------------------------------------------------------------------------
    # Plot 1: spectrum_compare.png (Shimmer 440->880/659 Hz Peaks + Bass Mult EDC)
    # --------------------------------------------------------------------------
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(11.2, 8.0), dpi=150)
    style_cyber_axes(fig, [ax1, ax2])

    vf = (f_sh >= 100.0) & (f_sh <= 8000.0)
    ax1.semilogx(f_sh[vf], spec_oct[vf], color="#FCEE0A", linewidth=1.6, label=f"仙气 +12st (880 Hz 峰 +{lift_880_db:.1f} dB)")
    ax1.semilogx(f_sh[vf], spec_fifth[vf], color="#00F0FF", linewidth=1.4, alpha=0.9, label=f"仙气 +7st (659 Hz 峰 +{lift_659_db:.1f} dB)")
    ax1.semilogx(f_sh[vf], spec_dual[vf], color="#FF003C", linewidth=1.3, alpha=0.85, linestyle="--", label=f"仙气 双声部 ±7c (IACC={dual_corr:+.2f})")
    ax1.axvline(440.0, color="#93A4BD", linestyle=":", linewidth=1.0, alpha=0.8)
    ax1.axvline(880.0, color="#FCEE0A", linestyle="--", linewidth=1.0, alpha=0.8)
    ax1.axvline(659.25, color="#00F0FF", linestyle="--", linewidth=0.9, alpha=0.7)
    ax1.set_title("RedemptionVerb v0.3 · Shimmer 440 Hz 环路移调频谱（t = 1~4 s 尾音窗）", color="#F0F5FC", fontsize=12, fontweight="bold")
    ax1.set_xlabel("频率 (Hz)", color="#93A4BD", fontsize=9.5)
    ax1.set_ylabel("幅值 (dBFS)", color="#93A4BD", fontsize=9.5)
    ax1.set_xlim(150, 6000)
    ax1.set_ylim(-100, -10)
    ax1.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    for res_b, col, lbl in [
        (rt_125_lo, "#00F0FF", f"125 Hz · bass_mult=0.35x (T30={rt_125_lo['rt60_sec']:.2f}s)"),
        (rt_125_hi, "#FF003C", f"125 Hz · bass_mult=1.80x (T30={rt_125_hi['rt60_sec']:.2f}s, {lf_ratio:.2f}x)"),
        (rt_1k_lo, "#FCEE0A", f"1 kHz · bass_mult=0.35x (T30={rt_1k_lo['rt60_sec']:.2f}s)"),
        (rt_1k_hi, "#2EF29B", f"1 kHz · bass_mult=1.80x (T30={rt_1k_hi['rt60_sec']:.2f}s)"),
    ]:
        step = max(1, res_b["t_sec"].size // 1000)
        ax2.plot(res_b["t_sec"][::step], res_b["edc_db"][::step], color=col, linewidth=1.5, label=lbl)
    ax2.axhline(-5.0, color="#93A4BD", linestyle=":", linewidth=0.8)
    ax2.axhline(-35.0, color="#93A4BD", linestyle=":", linewidth=0.8)
    ax2.set_title("双段阻尼 bass_mult：125 Hz 低频与 1 kHz 中频衰减分离验证（Hall @ 2.0 s）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax2.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9.5)
    ax2.set_ylabel("衰减能量 (dB)", color="#93A4BD", fontsize=9.5)
    ax2.set_xlim(0.0, 4.5)
    ax2.set_ylim(-65.0, 3.0)
    ax2.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5, ncol=2)

    fig.tight_layout(pad=1.6)
    spec_png = out_dir / "spectrum_compare.png"
    fig.savefig(spec_png, facecolor=fig.get_facecolor())
    plt.close(fig)

    # --------------------------------------------------------------------------
    # Plot 2: envelope_rt60_duck.png (Nonlin 0.40s Gate Cutoff + Shimmer 10s Stability)
    # --------------------------------------------------------------------------
    fig2, (ax3, ax4) = plt.subplots(2, 1, figsize=(11.2, 7.6), dpi=150)
    style_cyber_axes(fig2, [ax3, ax4])

    ax3.plot(t_nl, env_nl, color="#00F0FF", linewidth=1.8, label=f"Nonlin 0.40s 门限包络（平台 {plat_db:.1f} dB → 80ms 跌落 -{cutoff_drop_db:.1f} dB）")
    ax3.axvspan(0.05, 0.35, color="#FCEE0A", alpha=0.10, label="平台测量窗 (0.05~0.35s)")
    ax3.axvline(0.40, color="#FCEE0A", linestyle="--", linewidth=1.1)
    ax3.axvline(0.48, color="#FF003C", linestyle="--", linewidth=1.1, label="门限后 80 ms 检验点 (0.48s)")
    ax3.set_title("Nonlin 门限混响 FIR 平台包络与 15 ms 陡峭截断验证（门限 ≥ 30 dB）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax3.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9.5)
    ax3.set_ylabel("RMS (dBFS)", color="#93A4BD", fontsize=9.5)
    ax3.set_xlim(0.0, 0.85)
    ax3.set_ylim(-115.0, -10.0)
    ax3.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5)

    sr_ex, sh_ext = read_wav_float(out_dir / "v03_shimmer_extreme_10s.wav")
    t_ex, env_ex = compute_rms_envelope_db(sh_ext, sr_ex, win_ms=40.0)
    peak_ex = float(np.max(np.abs(sh_ext)))
    ax4.plot(t_ex, env_ex, color="#FCEE0A", linewidth=1.5, label=f"Shimmer 100% / 20s 极限 10s 稳态包络（峰值 {peak_ex:.2f} ≤ 2.0）")
    ax4.axhline(0.0, color="#FF003C", linestyle=":", linewidth=0.9, label="0 dBFS 参考线")
    ax4.set_title("Shimmer 极限反馈防啸叫与防发散 10 秒压力验证（9 kHz 环路保护 + 能量限幅）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax4.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9.5)
    ax4.set_ylabel("RMS (dBFS)", color="#93A4BD", fontsize=9.5)
    ax4.set_xlim(0.0, 10.0)
    ax4.set_ylim(-45.0, 5.0)
    ax4.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5)

    fig2.tight_layout(pad=1.6)
    env_png = out_dir / "envelope_rt60_duck.png"
    fig2.savefig(env_png, facecolor=fig2.get_facecolor())
    plt.close(fig2)

    return finalize_report(out_dir, "v0.3", checks, cpp_summary, spec_png, env_png)


# ==============================================================================
# Stage: v1.0 (Phase 4 Full Release Certification Gate - Task 5.3)
# ==============================================================================
def analyze_v10(out_dir: Path) -> int:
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
        cpp_passed and cpp_avg_us < 240.0,
        cpp_avg_us,
        "all_passed == true & max_engine_block_us < 240.0",
        f"cpp_all_passed={cpp_passed}, max_engine_block_us={cpp_avg_us:.3f}",
    )

    # 1. 4-Sample-Rate (44.1 / 48 / 88.2 / 96 kHz) Plate & Hall RT60 Consistency
    sr_ok = True
    sr_worst_err = 0.0
    sr_parts: list[str] = []
    for tag in ("plate", "hall"):
        for sr_int in (44100, 48000, 88200, 96000):
            sr_w, ir = read_wav_float(out_dir / f"v10_ir_{tag}_{sr_int}.wav")
            res = estimate_rt60_schroeder_t30(ir, sr_w, low_hz=500.0, high_hz=2000.0, order=4)
            rt = float(res["rt60_sec"])
            err = abs(rt - 2.0) / 2.0 * 100.0 if res["valid"] else 999.0
            if not (res["valid"] and 1.70 <= rt <= 2.30):
                sr_ok = False
            sr_worst_err = max(sr_worst_err, err)
            sr_parts.append(f"{tag}@{sr_int // 1000}k={rt:.2f}s")
    record(
        "v10_4sr_rt60_consistency",
        sr_ok,
        sr_worst_err,
        "Plate & Hall @ 44.1/48/88.2/96 kHz all within 2.00 s +/- 15%",
        ", ".join(sr_parts),
    )

    # 2. All 6 Residential Modes Loudness, RT60, Mono, Anti-Metallic-Ringing, Echo Density, & IACC
    mode_meta = [
        (0, "Plate", "板式 Plate", "#FCEE0A"),
        (1, "Room", "房间 Room", "#00F0FF"),
        (2, "Chamber", "混响室 Chamber", "#2EF29B"),
        (3, "Hall", "大厅 Hall", "#FF7A00"),
        (4, "Cathedral", "教堂 Cathedral", "#C46BFF"),
        (5, "Space", "深空 Space", "#FF003C"),
    ]
    rms_list, mono_drops, mono_diffs, corr_list, crest_list, kurt_list = [], [], [], [], [], []
    rt60_list, mode_specs = [], []
    for m, _, _, _ in mode_meta:
        sr_p, pw = read_wav_float(out_dir / f"v10_pink_mode{m}.wav")
        _, mw = read_wav_float(out_dir / f"v10_mono_mode{m}.wav")
        sr_i, ir = read_wav_float(out_dir / f"v10_ir_mode{m}.wav")

        r_st = compute_steady_rms_db(pw, sr_p, 0.8)
        r_mo = compute_steady_rms_db(mw, sr_p, 0.8)
        i0 = int(round(0.8 * sr_p))
        d_db = 20.0 * math.log10(max(math.sqrt(float(np.mean((mw[i0:, 0] - mw[i0:, 1]) ** 2))), 1e-12))

        rms_list.append(r_st)
        mono_drops.append(r_st - r_mo)
        mono_diffs.append(d_db)
        corr_list.append(compute_stereo_correlation(pw, sr_p, 0.8))
        mode_specs.append(compute_spectrum_db(pw, sr_p, 0.8))

        rt_res = estimate_rt60_schroeder_t30(ir, sr_i, 500.0, 2000.0, 4)
        rt60_list.append(rt_res)
        crest_list.append(compute_tail_spectral_crest_db(ir, sr_i))
        kurt_list.append(compute_echo_density_kurtosis(ir, sr_i))

    rms_spread = max(rms_list) - min(rms_list)
    record(
        "v10_6modes_loudness_and_mono_and_iacc",
        rms_spread <= 1.5 and max(mono_diffs) < -90.0 and max(mono_drops) <= 4.5 and all(-0.05 <= c <= 0.75 for c in corr_list),
        rms_spread,
        "spread <= 1.5 dB, mono drop <= 4.5 dB, IACC in [-0.05, +0.75]",
        f"spread={rms_spread:.2f} dB, worst_mono_drop={max(mono_drops):.2f} dB, IACC=[{min(corr_list):+.2f}..{max(corr_list):+.2f}]",
    )

    rt60_ok = all(r["valid"] and 1.70 <= r["rt60_sec"] <= 2.30 for r in rt60_list)
    record(
        "v10_6modes_rt60_and_acoustic_health",
        rt60_ok and max(crest_list) < 18.0 and max(kurt_list) < 8.0,
        max(crest_list),
        "RT60 2.00s +/-15%, tail crest < 18 dB, kurtosis < 8.0",
        f"RT60=[{min(r['rt60_sec'] for r in rt60_list):.2f}..{max(r['rt60_sec'] for r in rt60_list):.2f}s], "
        f"max_crest={max(crest_list):.1f} dB, max_kurt={max(kurt_list):.2f}",
    )

    # 3. Shimmer 880 Hz Peak, Nonlin 0.40s Cutoff, Bass Mult Separation, & SmartDucker Recovery
    sr_sh, sh_oct = read_wav_float(out_dir / "v10_shimmer_440_oct.wav")
    mono_sh = sh_oct.mean(axis=1)[sr_sh : min(sh_oct.shape[0], sr_sh * 4)]
    n_fft = 16384
    win = np.hanning(n_fft)
    frames = [mono_sh[i : i + n_fft] for i in range(0, max(1, mono_sh.size - n_fft + 1), n_fft // 4) if i + n_fft <= mono_sh.size]
    psd = np.mean([np.abs(np.fft.rfft(fr * win)) ** 2 for fr in frames], axis=0) / ((np.sum(win) / 2.0) ** 2)
    f_sh = np.fft.rfftfreq(n_fft, d=1.0 / float(sr_sh))
    s_sh = 10.0 * np.log10(np.maximum(psd, 1e-18))
    sh_lift = float(np.max(s_sh[(f_sh >= 865) & (f_sh <= 895)]) - np.median(s_sh[((f_sh >= 720) & (f_sh <= 820)) | ((f_sh >= 940) & (f_sh <= 1040))]))

    sr_nl, nl_ir = read_wav_float(out_dir / "v10_nonlin_ir_040.wav")
    plat = 20.0 * math.log10(max(math.sqrt(float(np.mean(nl_ir[int(0.05 * sr_nl) : int(0.35 * sr_nl)] ** 2))), 1e-12))
    post = 20.0 * math.log10(max(math.sqrt(float(np.mean(nl_ir[int(0.48 * sr_nl) : int(0.60 * sr_nl)] ** 2))), 1e-12))
    nl_drop = plat - post

    sr_b, b035 = read_wav_float(out_dir / "v10_bass_035.wav")
    _, b180 = read_wav_float(out_dir / "v10_bass_180.wav")
    b125_lo = estimate_rt60_schroeder_t30(b035, sr_b, 88.0, 177.0, 4)["rt60_sec"]
    b125_hi = estimate_rt60_schroeder_t30(b180, sr_b, 88.0, 177.0, 4)["rt60_sec"]
    b1k_lo = estimate_rt60_schroeder_t30(b035, sr_b, 707.0, 1414.0, 4)["rt60_sec"]
    b1k_hi = estimate_rt60_schroeder_t30(b180, sr_b, 707.0, 1414.0, 4)["rt60_sec"]
    lf_ratio = b125_hi / max(b125_lo, 1e-4)
    mid_delta_pct = abs(b1k_hi - b1k_lo) / 2.0 * 100.0

    sr_d, d0 = read_wav_float(out_dir / "v10_duck_0.wav")
    _, d80 = read_wav_float(out_dir / "v10_duck_80.wav")
    t_env, e0 = compute_rms_envelope_db(d0, sr_d, 25.0)
    _, e80 = compute_rms_envelope_db(d80, sr_d, 25.0)
    act_mask = ((t_env >= 0.12) & (t_env <= 0.48)) | ((t_env >= 1.62) & (t_env <= 1.98))
    rec_mask = (t_env >= 0.73) & (t_env <= 0.78)
    duck_gr = float(np.mean(e0[act_mask] - e80[act_mask]))
    duck_res = float(np.mean(e0[rec_mask] - e80[rec_mask]))

    record(
        "v10_creative_engines_and_ducker_regression",
        sh_lift >= 12.0 and nl_drop >= 30.0 and lf_ratio >= 2.0 and mid_delta_pct <= 20.0 and duck_gr >= 6.0 and abs(duck_res) <= 2.0,
        sh_lift,
        "Shimmer>=12dB, Nonlin>=30dB, Bass>=2.0x/<=20%, Duck>=6dB/+/-2dB",
        f"Shimmer=+{sh_lift:.1f}dB, Nonlin=-{nl_drop:.1f}dB, Bass={lf_ratio:.2f}x(1k:{mid_delta_pct:.1f}%), Duck=-{duck_gr:.1f}dB(res:{duck_res:+.2f}dB)",
    )

    # 4. Selectable 12 / 24 / 36 dB/oct Input Butterworth Filter Slope Verification (200 Hz / 4 kHz)
    sr_eq, eq_clean = read_wav_float(out_dir / "v10_pink_eq_clean.wav")
    _, eq_12 = read_wav_float(out_dir / "v10_pink_eq_12.wav")
    _, eq_24 = read_wav_float(out_dir / "v10_pink_eq_24.wav")
    _, eq_36 = read_wav_float(out_dir / "v10_pink_eq_36.wav")
    f_eq, s_clean = compute_spectrum_db(eq_clean, sr_eq, 0.5)
    _, s_12 = compute_spectrum_db(eq_12, sr_eq, 0.5)
    _, s_24 = compute_spectrum_db(eq_24, sr_eq, 0.5)
    _, s_36 = compute_spectrum_db(eq_36, sr_eq, 0.5)

    lo12 = band_mean_db(f_eq, s_clean, 50.0, 72.0) - band_mean_db(f_eq, s_12, 50.0, 72.0)
    lo24 = band_mean_db(f_eq, s_clean, 50.0, 72.0) - band_mean_db(f_eq, s_24, 50.0, 72.0)
    lo36 = band_mean_db(f_eq, s_clean, 50.0, 72.0) - band_mean_db(f_eq, s_36, 50.0, 72.0)

    hi12 = band_mean_db(f_eq, s_clean, 10500.0, 13500.0) - band_mean_db(f_eq, s_12, 10500.0, 13500.0)
    hi24 = band_mean_db(f_eq, s_clean, 10500.0, 13500.0) - band_mean_db(f_eq, s_24, 10500.0, 13500.0)
    hi36 = band_mean_db(f_eq, s_clean, 10500.0, 13500.0) - band_mean_db(f_eq, s_36, 10500.0, 13500.0)

    eq_slope_ok = (
        lo12 >= 10.0 and lo24 >= lo12 + 10.0 and lo36 >= lo24 + 8.0
        and hi12 >= 10.0 and hi24 >= hi12 + 10.0 and hi36 >= hi24 + 8.0
    )
    record(
        "v10_eq_slopes_12_24_36_db_oct",
        eq_slope_ok,
        min(lo36, hi36),
        "12/24/36 dB strictly steeper at 60Hz & 12kHz (24>=12+10dB, 36>=24+8dB)",
        f"60Hz: 12dB=-{lo12:.1f}, 24dB=-{lo24:.1f}, 36dB=-{lo36:.1f} dB | "
        f"12kHz: 12dB=-{hi12:.1f}, 24dB=-{hi24:.1f}, 36dB=-{hi36:.1f} dB",
    )

    # 5. Redteam P0-1 Gate: Default bass_mult=1.00x + damping=100% LF (<200Hz) RT60 & 1.00x->1.01x continuity
    sr_lf, hall_100 = read_wav_float(out_dir / "v10_hall_bass100_damp100.wav")
    _, hall_101 = read_wav_float(out_dir / "v10_hall_bass101_damp100.wav")
    _, plate_100 = read_wav_float(out_dir / "v10_plate_bass100_damp100.wav")
    lf_hall_100 = estimate_rt60_schroeder_t30(hall_100, sr_lf, 60.0, 180.0, 4)
    lf_hall_101 = estimate_rt60_schroeder_t30(hall_101, sr_lf, 60.0, 180.0, 4)
    lf_plate_100 = estimate_rt60_schroeder_t30(plate_100, sr_lf, 60.0, 180.0, 4)
    rt_h100 = float(lf_hall_100["rt60_sec"])
    rt_h101 = float(lf_hall_101["rt60_sec"])
    rt_p100 = float(lf_plate_100["rt60_sec"])
    lf_step_diff = abs(rt_h101 - rt_h100)
    p01_ok = (
        lf_hall_100["valid"] and lf_hall_101["valid"] and lf_plate_100["valid"]
        and 1.40 <= rt_h100 <= 2.80
        and 1.40 <= rt_h101 <= 2.85
        and 1.40 <= rt_p100 <= 2.80
        and lf_step_diff <= 0.35
    )
    record(
        "v10_default_bass_mult_100_high_damping_lf_rt60",
        p01_ok,
        rt_h100,
        "Hall/Plate @ bass_mult=1.00x, damp=100% LF RT60 in [1.40, 2.80]s & |1.01x - 1.00x| <= 0.35s",
        f"hall_1.00x={rt_h100:.2f}s, hall_1.01x={rt_h101:.2f}s (diff={lf_step_diff:.3f}s), plate_1.00x={rt_p100:.2f}s",
    )

    # 6. Redteam P1-1 Gate: Shimmer 3.0s IR wideband Schroeder T30 RT60 within +/-15%
    sr_shi, sh_ir = read_wav_float(out_dir / "v10_shimmer_ir_3s.wav")
    sh_rt_res = estimate_rt60_schroeder_t30(sh_ir, sr_shi, 250.0, 4000.0, 4)
    sh_rt60 = float(sh_rt_res["rt60_sec"])
    sh_rt_ok = sh_rt_res["valid"] and (2.55 <= sh_rt60 <= 3.45)
    record(
        "v10_shimmer_wideband_t30_rt60_calibration",
        sh_rt_ok,
        sh_rt60,
        "Shimmer 3.00s (50% shimmer) wideband T30 RT60 in [2.55, 3.45]s (+/-15%)",
        f"shimmer_rt60={sh_rt60:.2f}s (err={(sh_rt60 - 3.0) / 3.0 * 100.0:+.1f}%)",
    )

    # Render v1.0 release summary plots (6-mode loudness + 12/24/36 dB EQ slope curves!)
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(11.2, 8.0), dpi=150)
    style_cyber_axes(fig, [ax1, ax2])
    for i, (_, _, cn_lbl, col) in enumerate(mode_meta):
        fa, sd = mode_specs[i]
        vf = fa >= 20.0
        ax1.semilogx(fa[vf], sd[vf], color=col, linewidth=1.4, label=f"{cn_lbl} ({rms_list[i]:.2f} dB)")
    ax1.set_title(f"RedemptionVerb v1.0 正式版 · 全量回归频谱总览（6 空间响度极差 {rms_spread:.2f} dB）", color="#F0F5FC", fontsize=12, fontweight="bold")
    ax1.set_xlim(20, 20000); ax1.set_ylim(-85, -15)
    ax1.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5, ncol=3)

    vfe = f_eq >= 20.0
    ax2.semilogx(f_eq[vfe], s_clean[vfe], color="#93A4BD", linewidth=1.1, alpha=0.7, label="全通参考")
    ax2.semilogx(f_eq[vfe], s_12[vfe], color="#00F0FF", linewidth=1.5, label=f"12 dB/oct (-{lo12:.1f} / -{hi12:.1f} dB)")
    ax2.semilogx(f_eq[vfe], s_24[vfe], color="#FCEE0A", linewidth=1.6, label=f"24 dB/oct (-{lo24:.1f} / -{hi24:.1f} dB)")
    ax2.semilogx(f_eq[vfe], s_36[vfe], color="#FF003C", linewidth=1.6, label=f"36 dB/oct (-{lo36:.1f} / -{hi36:.1f} dB)")
    ax2.axvline(200.0, color="#00F0FF", linestyle=":", linewidth=0.9)
    ax2.axvline(4000.0, color="#FCEE0A", linestyle=":", linewidth=0.9)
    ax2.set_title("输入高低切 Butterworth 12 / 24 / 36 dB/oct 斜率实测对比（200 Hz / 4 kHz）", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax2.set_xlim(20, 20000); ax2.set_ylim(-115, -15)
    ax2.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=8.5, ncol=2)
    fig.tight_layout(pad=1.6)
    spec_png = out_dir / "spectrum_compare.png"
    fig.savefig(spec_png, facecolor=fig.get_facecolor())
    plt.close(fig)

    fig2, (ax3, ax4) = plt.subplots(2, 1, figsize=(11.2, 7.6), dpi=150)
    style_cyber_axes(fig2, [ax3, ax4])
    t_nl, env_nl = compute_rms_envelope_db(nl_ir, sr_nl, 12.0)
    ax3.plot(t_nl, env_nl, color="#00F0FF", linewidth=1.7, label=f"Nonlin 0.40s 平台与 15ms 截断 (跌落 -{nl_drop:.1f} dB)")
    ax3.axvline(0.40, color="#FCEE0A", linestyle="--", linewidth=1.0)
    ax3.axvline(0.48, color="#FF003C", linestyle="--", linewidth=1.0)
    ax3.set_title("RedemptionVerb v1.0 · Nonlin 门限与 SmartDucker 终验回归包络", color="#F0F5FC", fontsize=11.5, fontweight="bold")
    ax3.set_xlim(0.0, 0.85); ax3.set_ylim(-115, -10)
    ax3.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    ax4.plot(t_env, e0, color="#FCEE0A", linewidth=1.5, label="SmartDucker 基准 (0%)")
    ax4.plot(t_env, e80, color="#FF003C", linewidth=1.5, label=f"SmartDucker 80% (压低 -{duck_gr:.1f} dB, t=0.75s 残差 {duck_res:+.2f} dB)")
    ax4.axvline(0.75, color="#2EF29B", linestyle="--", linewidth=1.0)
    ax4.set_ylim(-75, -5)
    ax4.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)
    fig2.tight_layout(pad=1.6)
    env_png = out_dir / "envelope_rt60_duck.png"
    fig2.savefig(env_png, facecolor=fig2.get_facecolor())
    plt.close(fig2)

    return finalize_report(out_dir, "v1.0", checks, cpp_summary, spec_png, env_png)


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
    if args.stage == "v0.2":
        return analyze_v02(out_dir)
    if args.stage == "v0.3":
        return analyze_v03(out_dir)
    if args.stage == "v1.0":
        return analyze_v10(out_dir)

    print(
        f"[ERROR] Unknown stage '{args.stage}'.",
        file=sys.stderr,
    )
    return 2


if __name__ == "__main__":
    sys.exit(main())
