#!/usr/bin/env python3
"""Fit a persistent local defect mask from repeated dark and open-flat MHD frames."""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "gain"))
from multipoint_gain import check_compatible, parse_mhd  # noqa: E402


def read_paths(manifest: Path) -> list[Path]:
    paths: list[Path] = []
    with manifest.open("r", newline="", encoding="utf-8-sig") as stream:
        reader = csv.DictReader(stream)
        fields = {x.strip().lower(): x for x in (reader.fieldnames or [])}
        if "mhd" not in fields:
            raise ValueError(f"{manifest} must contain an 'mhd' column")
        for row in reader:
            value = (row.get(fields["mhd"]) or "").strip()
            if value:
                path = Path(value)
                paths.append(path if path.is_absolute() else (manifest.parent / path).resolve())
    return paths


def load(path: Path):
    metadata, raw_path, dtype, shape = parse_mhd(path.resolve())
    if metadata.get("DisplayOnly", "0") == "1" or metadata.get("ElementType") != "MET_FLOAT":
        raise ValueError(f"Defect training input must be an un-mapped MET_FLOAT frame: {path}")
    if metadata.get("ExpMode") != "Tomo_Manual" or metadata.get("AppMode") != "Tomo":
        raise ValueError(f"Unsupported mode in {path}: expected Tomo / Tomo_Manual")
    data = np.fromfile(raw_path, dtype=dtype).reshape(shape).astype(np.float32)
    if not np.isfinite(data).all():
        raise ValueError(f"Non-finite pixels in {path}")
    return metadata, data


def spatial_median4(image: np.ndarray) -> np.ndarray:
    up = np.roll(image, 1, axis=0)
    down = np.roll(image, -1, axis=0)
    left = np.roll(image, 1, axis=1)
    right = np.roll(image, -1, axis=1)
    return np.median(np.stack((up, down, left, right)), axis=0)


def persistent_mask(arrays: list[np.ndarray], threshold: float, fraction: float) -> np.ndarray:
    positive = np.zeros(arrays[0].shape, dtype=np.uint16)
    negative = np.zeros_like(positive)
    row_positive = np.zeros(arrays[0].shape[0], dtype=np.uint16)
    row_negative = np.zeros_like(row_positive)
    col_positive = np.zeros(arrays[0].shape[1], dtype=np.uint16)
    col_negative = np.zeros_like(col_positive)
    for image in arrays:
        normalized = image.astype(np.float64) - float(np.median(image))
        residual = normalized - spatial_median4(normalized)
        positive += residual > threshold
        negative += residual < -threshold
        row_delta = np.median(normalized, axis=1)
        col_delta = np.median(normalized, axis=0)
        row_positive += row_delta > threshold
        row_negative += row_delta < -threshold
        col_positive += col_delta > threshold
        col_negative += col_delta < -threshold
    count = len(arrays)
    mask = (positive >= np.ceil(count * fraction)) | (negative >= np.ceil(count * fraction))
    bad_rows = (row_positive >= np.ceil(count * fraction)) | (row_negative >= np.ceil(count * fraction))
    bad_cols = (col_positive >= np.ceil(count * fraction)) | (col_negative >= np.ceil(count * fraction))
    mask[bad_rows, :] = True
    mask[:, bad_cols] = True
    return mask


def fit(args) -> int:
    dark_paths, flat_paths = read_paths(args.dark_manifest), read_paths(args.flat_manifest)
    if len(dark_paths) < args.minimum_frames or len(flat_paths) < args.minimum_frames:
        raise ValueError(f"Need at least {args.minimum_frames} dark and flat frames; got {len(dark_paths)} and {len(flat_paths)}")
    first_meta, first_array = load(dark_paths[0])
    dark_arrays = [first_array]
    for path in dark_paths[1:]:
        metadata, data = load(path)
        check_compatible(first_meta, metadata, path)
        dark_arrays.append(data)
    flat_arrays = []
    for path in flat_paths:
        metadata, data = load(path)
        check_compatible(first_meta, metadata, path)
        if float(np.mean(data)) <= float(np.mean(dark_arrays[0])):
            raise ValueError(f"Flat field is not above dark baseline: {path}")
        flat_arrays.append(data)
    dark_median = float(np.median(dark_arrays[0]))
    flat_medians = [float(np.median(frame)) for frame in flat_arrays]
    if min(flat_medians) <= dark_median:
        raise ValueError("At least one flat-field frame does not exceed the dark baseline")
    # The same threshold is applied to temporal persistent residuals from each regime.
    noise_samples = []
    for image in dark_arrays + flat_arrays:
        norm = image.astype(np.float64) - float(np.median(image))
        residual = norm - spatial_median4(norm)
        center = float(np.median(residual))
        noise_samples.append(float(np.median(np.abs(residual - center))) * 1.4826)
    robust_sigma = float(np.median(noise_samples))
    threshold = max(args.minimum_deviation, args.sigma_multiplier * robust_sigma)
    dark_mask = persistent_mask(dark_arrays, threshold, args.persistence)
    flat_mask = persistent_mask(flat_arrays, threshold, args.persistence)
    mask = dark_mask | flat_mask
    marked_fraction = float(mask.mean())
    if marked_fraction > args.maximum_mask_fraction:
        raise ValueError(f"Defect mask covers {marked_fraction:.4%}, above limit {args.maximum_mask_fraction:.4%}; inspect source data/thresholds")
    if not mask.any():
        raise ValueError("No persistent defects found; do not create an empty placeholder model")
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    mask_path = out / "defect_mask.npy"
    np.save(mask_path, mask.astype(np.bool_), allow_pickle=False)
    pgm_path = out / "defect_mask.pgm"
    with pgm_path.open("wb") as stream:
        stream.write(f"P5\n{mask.shape[1]} {mask.shape[0]}\n255\n".encode("ascii"))
        stream.write(mask.astype(np.uint8).__mul__(255).tobytes(order="C"))
    digest = hashlib.sha256(mask_path.read_bytes()).hexdigest()
    geometry = {key: first_meta.get(key, "") for key in (
        "DimSize", "ElementSpacing", "TransformMatrix", "Offset", "CenterOfRotation",
        "AppMode", "ExpMode", "Tube Voltage", "Tube Current")}
    payload = {
        "schema_version": 1,
        "algorithm": "persistent_spatial_outlier_mask_v1",
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "shape_rows_cols": list(mask.shape),
        "geometry": geometry,
        "input_element_type": "MET_FLOAT",
        "input_dtype": "float32",
        "minimum_frames_per_regime": args.minimum_frames,
        "persistence_fraction": args.persistence,
        "sigma_multiplier": args.sigma_multiplier,
        "minimum_deviation": args.minimum_deviation,
        "robust_sigma": robust_sigma,
        "threshold": threshold,
        "dark_frames": [str(p) for p in dark_paths],
        "flat_frames": [str(p) for p in flat_paths],
        "marked_pixels": int(mask.sum()),
        "marked_fraction": marked_fraction,
        "sha256": {"defect_mask.npy": digest},
        "review_required": True,
    }
    (out / "metadata.json").write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Defect candidate created: {out}; marked={int(mask.sum())}; fraction={marked_fraction:.5%}; review required")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dark-manifest", required=True, type=Path)
    parser.add_argument("--flat-manifest", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--minimum-frames", type=int, default=5)
    parser.add_argument("--persistence", type=float, default=0.8)
    parser.add_argument("--sigma-multiplier", type=float, default=8.0)
    parser.add_argument("--minimum-deviation", type=float, default=20.0)
    parser.add_argument("--maximum-mask-fraction", type=float, default=0.02)
    args = parser.parse_args()
    if args.minimum_frames < 3 or not (0.5 <= args.persistence <= 1) or args.sigma_multiplier <= 0 or args.minimum_deviation <= 0:
        raise ValueError("Invalid Defect fit limits")
    return fit(args)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        raise SystemExit(2)
