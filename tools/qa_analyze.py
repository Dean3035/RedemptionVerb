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

# Configure crisp Chinese font rendering with safe fallbacks
plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "SimHei", "DejaVu Sans"]
plt.rcParams["axes.unicode_minus"] = False


# ==============================================================================
# Pure NumPy WAV Reader (supports IEEE Float32 & PCM 16/24/32)
# ==============================================================================
def read_wav_float(path: Path) -> tuple[int, np.ndarray]:
    """Read a WAV file into (sample_rate, float64 array of shape [num_samples, num_channels])."""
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

    if samples.size % num_channels != 0:
        raise ValueError(f"Corrupt frame alignment in {path}")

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
    """
    Analytical zero-phase Butterworth bandpass magnitude transfer function:
      H(f) = 1 / sqrt(1 + (f_L / f)^(2N)) * 1 / sqrt(1 + (f / f_H)^(2N)),  H(0) = 0.
    Real and non-negative everywhere -> strictly zero phase shift.
    """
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
    """Apply zero-phase Nth-order Butterworth bandpass via zero-padded numpy.fft.rfft/irfft."""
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
    """Bandpass an impulse response (500 Hz - 2 kHz, 4th-order Butterworth) and compute Schroeder T30 RT60."""
    mono = ir.mean(axis=1) if ir.ndim == 2 else np.asarray(ir, dtype=np.float64)
    filtered = butterworth_bandpass_zero_phase(mono, sr, low_hz=low_hz, high_hz=high_hz, order=order)

    peak_idx = int(np.argmax(np.abs(filtered)))
    tail = filtered[peak_idx:]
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


def compute_spectrum_db(signal_2d: np.ndarray, sr: int) -> tuple[np.ndarray, np.ndarray]:
    """Compute Welch-like averaged Hann-windowed FFT magnitude spectrum in dB."""
    mono = signal_2d.mean(axis=1) if signal_2d.ndim == 2 else signal_2d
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


def compute_rms_envelope_db(signal_2d: np.ndarray, sr: int, win_ms: float = 20.0) -> tuple[np.ndarray, np.ndarray]:
    """Compute short-time RMS envelope in dBFS."""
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

    # 1. Load C++ tests_summary.json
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

    # 2. Verify all exported WAV pairs for Phase 0 transparent passthrough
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

    # 3. Verify Mono->Stereo WAV output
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

    # 4. Self-verify pure numpy.fft 4th-order zero-phase Butterworth bandpass (500 Hz ~ 2 kHz)
    test_freqs = np.array([125.0, 500.0, 1000.0, 2000.0, 8000.0], dtype=np.float64)
    mag = butterworth_bandpass_magnitude(test_freqs, low_hz=500.0, high_hz=2000.0, order=4)
    mag_db = 20.0 * np.log10(np.maximum(mag, 1e-12))
    # Verify -3.01 dB at cutoffs, ~0 dB at 1 kHz, >45 dB rejection 2 octaves away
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

    # 5. Self-verify Schroeder T30 RT60 estimator on a synthetic 2.0 s exponential decay
    sr_syn = 48000
    rng = np.random.default_rng(2026)
    t_syn = np.arange(int(sr_syn * 5.0), dtype=np.float64) / float(sr_syn)
    target_rt60 = 2.0
    # Amplitude decays as 10^(-3 * t / RT60) -> -60 dB at t = RT60
    syn_ir = rng.standard_normal(t_syn.size) * np.power(10.0, -3.0 * t_syn / target_rt60)
    rt60_res = estimate_rt60_schroeder_t30(syn_ir, sr_syn, low_hz=500.0, high_hz=2000.0, order=4)
    rt60_err_pct = (
        abs(rt60_res["rt60_sec"] - target_rt60) / target_rt60 * 100.0 if rt60_res["valid"] else 999.0
    )
    record(
        "schroeder_t30_rt60_selfcheck",
        rt60_res["valid"] and rt60_err_pct < 5.0,
        float(rt60_res["rt60_sec"]),
        "2.00 s ± 5% (synthetic ground-truth self-check)",
        f"measured_rt60={rt60_res['rt60_sec']:.4f} s, err={rt60_err_pct:.2f}%",
    )

    # --------------------------------------------------------------------------
    # Generate Plot 1: spectrum_compare.png (Cyberpunk 2077 Theme)
    # --------------------------------------------------------------------------
    sr_pink, pink_dry, pink_wet = wav_data["pink"]
    freqs_p, dry_spec_db = compute_spectrum_db(pink_dry, sr_pink)
    _, wet_spec_db = compute_spectrum_db(pink_wet, sr_pink)

    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(10.5, 7.2), dpi=150)
    fig.patch.set_facecolor("#07090E")
    for ax in (ax1, ax2):
        ax.set_facecolor("#101520")
        ax.tick_params(colors="#93A4BD", labelsize=9)
        for spine in ax.spines.values():
            spine.set_color("#222C40")
        ax.grid(True, which="both", color="#162033", linewidth=0.6, alpha=0.9)

    valid_f = freqs_p >= 20.0
    ax1.semilogx(freqs_p[valid_f], dry_spec_db[valid_f], color="#00F0FF", linewidth=1.6, label="干声 Dry（粉红噪声 -18 dBFS）")
    ax1.semilogx(
        freqs_p[valid_f],
        wet_spec_db[valid_f],
        color="#FCEE0A",
        linewidth=1.3,
        linestyle="--",
        label="输出 Wet（Phase 0 透明直通）",
    )
    ax1.set_title("RedemptionVerb Phase 0 · 干/湿声频谱对比（误差 < 1e-6）", color="#F0F5FC", fontsize=12, fontweight="bold")
    ax1.set_xlabel("频率 (Hz)", color="#93A4BD", fontsize=9.5)
    ax1.set_ylabel("幅值 (dBFS)", color="#93A4BD", fontsize=9.5)
    ax1.set_xlim(20, 20000)
    ax1.set_ylim(-90, 0)
    ax1.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    f_grid = np.geomspace(20.0, 20000.0, 1200)
    bp_db = 20.0 * np.log10(np.maximum(butterworth_bandpass_magnitude(f_grid, 500.0, 2000.0, 4), 1e-6))
    ax2.semilogx(f_grid, bp_db, color="#2EF29B", linewidth=1.8, label="纯 NumPy 零相位 4 阶 Butterworth 带通 (500 Hz – 2 kHz)")
    ax2.axhline(-3.01, color="#FF003C", linestyle=":", linewidth=1.0, label="-3.01 dB 截止线")
    ax2.axvline(500.0, color="#FCEE0A", linestyle="--", linewidth=0.9, alpha=0.75)
    ax2.axvline(2000.0, color="#FCEE0A", linestyle="--", linewidth=0.9, alpha=0.75)
    ax2.set_title("ISO 3382 中频带分析滤波器自检（纯 numpy.fft 底座）", color="#F0F5FC", fontsize=11, fontweight="bold")
    ax2.set_xlabel("频率 (Hz)", color="#93A4BD", fontsize=9.5)
    ax2.set_ylabel("增益 (dB)", color="#93A4BD", fontsize=9.5)
    ax2.set_xlim(20, 20000)
    ax2.set_ylim(-70, 5)
    ax2.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    fig.tight_layout(pad=1.6)
    spec_png = out_dir / "spectrum_compare.png"
    fig.savefig(spec_png, facecolor=fig.get_facecolor())
    plt.close(fig)

    # --------------------------------------------------------------------------
    # Generate Plot 2: envelope_rt60_duck.png (Cyberpunk 2077 Theme)
    # --------------------------------------------------------------------------
    sr_voc, voc_dry, voc_wet = wav_data["vocal"]
    t_env, dry_env_db = compute_rms_envelope_db(voc_dry, sr_voc, win_ms=20.0)
    _, wet_env_db = compute_rms_envelope_db(voc_wet, sr_voc, win_ms=20.0)

    fig2, (ax3, ax4) = plt.subplots(2, 1, figsize=(10.5, 7.2), dpi=150)
    fig2.patch.set_facecolor("#07090E")
    for ax in (ax3, ax4):
        ax.set_facecolor("#101520")
        ax.tick_params(colors="#93A4BD", labelsize=9)
        for spine in ax.spines.values():
            spine.set_color("#222C40")
        ax.grid(True, which="both", color="#162033", linewidth=0.6, alpha=0.9)

    ax3.plot(t_env, dry_env_db, color="#00F0FF", linewidth=1.6, label="模拟人声干声包络（0.5 s 发声 / 1.0 s 停顿）")
    ax3.plot(t_env, wet_env_db, color="#FCEE0A", linewidth=1.3, linestyle="--", label="Phase 0 输出包络（1:1 严格直通）")
    ax3.set_title("RedemptionVerb Phase 0 · 模拟人声包络对比（供 Phase 1 智能闪避复用）", color="#F0F5FC", fontsize=12, fontweight="bold")
    ax3.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9.5)
    ax3.set_ylabel("RMS 电平 (dBFS)", color="#93A4BD", fontsize=9.5)
    ax3.set_ylim(-95, 0)
    ax3.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    # Downsample EDC curve for clean plotting
    step = max(1, rt60_res["t_sec"].size // 1200)
    t_edc = rt60_res["t_sec"][::step]
    y_edc = rt60_res["edc_db"][::step]
    ax4.plot(t_edc, y_edc, color="#FCEE0A", linewidth=1.7, label=f"合成 2.00 s 基准脉冲 EDC（实测 T30 = {rt60_res['rt60_sec']:.3f} s）")
    if rt60_res["valid"]:
        t_line = np.array([0.0, 2.5])
        y_line = rt60_res["slope_db_per_sec"] * t_line + rt60_res["intercept_db"]
        ax4.plot(t_line, y_line, color="#2EF29B", linestyle="--", linewidth=1.3, label="ISO 3382 T30 (-5 ~ -35 dB) 线性拟合")
    ax4.axhline(-5.0, color="#00F0FF", linestyle=":", linewidth=0.9, alpha=0.8)
    ax4.axhline(-35.0, color="#FF003C", linestyle=":", linewidth=0.9, alpha=0.8)
    ax4.set_title("ISO 3382 Schroeder T30 RT60 测量底座自检（误差 < 5%）", color="#F0F5FC", fontsize=11, fontweight="bold")
    ax4.set_xlabel("时间 (s)", color="#93A4BD", fontsize=9.5)
    ax4.set_ylabel("归一化衰减能量 (dB)", color="#93A4BD", fontsize=9.5)
    ax4.set_xlim(0.0, 3.0)
    ax4.set_ylim(-70.0, 3.0)
    ax4.legend(facecolor="#161D2B", edgecolor="#34435F", labelcolor="#F0F5FC", fontsize=9)

    fig2.tight_layout(pad=1.6)
    env_png = out_dir / "envelope_rt60_duck.png"
    fig2.savefig(env_png, facecolor=fig2.get_facecolor())
    plt.close(fig2)

    all_passed = all(c["passed"] for c in checks)

    report = {
        "stage": "phase0",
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

    print("=== RedemptionVerb Python QA Analyzer [--stage phase0] ===")
    for c in checks:
        tag = "[PASS]" if c["passed"] else "[FAIL]"
        print(f"{tag} {c['name']} | measured={c['measured']} | threshold={c['threshold']} | {c['detail']}")
    print(f"Report : {report_path}")
    print(f"Plot 1 : {spec_png}")
    print(f"Plot 2 : {env_png}")

    if not all_passed:
        print("RESULT: PHASE 0 PYTHON QA FAILED", file=sys.stderr)
        return 1

    print("RESULT: ALL PHASE 0 PYTHON QA CHECKS PASSED")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="RedemptionVerb automated offline QA analyzer.")
    parser.add_argument(
        "--stage",
        default="phase0",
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

    print(
        f"[ERROR] Stage '{args.stage}' analyzer is not implemented yet (currently Phase 0).",
        file=sys.stderr,
    )
    return 2


if __name__ == "__main__":
    sys.exit(main())
