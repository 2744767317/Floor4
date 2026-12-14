#!/usr/bin/env python3
"""Read-only QA summary and diagnostic figure for saved MHD/RAW Gain inputs.

This tool does not modify source images, crop data, or create an SDK template.
The default edge exclusion is a diagnostic ROI only; it is not a geometric
crop recommendation or a pass/fail decision.
"""

from __future__ import annotations

import argparse
import csv
import hashlib
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont


DEFAULT_FOLDERS = (
    "2026-12-13_19-50-40-019",
    "2026-12-13_19-53-18-576",
)
EDGE_COLUMNS = 61
BOTTOM_ROWS = 96
SATURATION_CODE = 65535.0


def read_mhd(path: Path) -> tuple[dict[str, str], np.ndarray, Path]:
    metadata: dict[str, str] = {}
    for line in path.read_text(encoding="ascii").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            metadata[key.strip()] = value.strip()

    dims = tuple(int(value) for value in metadata["DimSize"].split())
    if len(dims) != 2:
        raise ValueError(f"Expected a 2-D MHD image: {path}")
    width, height = dims
    element_type = metadata["ElementType"]
    byte_order = "big" if metadata.get("BinaryDataByteOrderMSB", "False").lower() == "true" else "little"
    dtype_map = {
        ("MET_FLOAT", "little"): "<f4",
        ("MET_FLOAT", "big"): ">f4",
        ("MET_USHORT", "little"): "<u2",
        ("MET_USHORT", "big"): ">u2",
        ("MET_SHORT", "little"): "<i2",
        ("MET_SHORT", "big"): ">i2",
    }
    try:
        dtype = np.dtype(dtype_map[(element_type, byte_order)])
    except KeyError as exc:
        raise ValueError(f"Unsupported MHD element type or byte order: {element_type}/{byte_order}") from exc

    raw_path = path.parent / metadata["ElementDataFile"]
    expected_bytes = width * height * dtype.itemsize
    if raw_path.stat().st_size != expected_bytes:
        raise ValueError(f"RAW size mismatch for {raw_path}: {raw_path.stat().st_size} != {expected_bytes}")
    image = np.fromfile(raw_path, dtype=dtype).reshape(height, width)
    return metadata, image, raw_path


def diagnostic_roi(image: np.ndarray) -> np.ndarray:
    if image.shape[0] <= BOTTOM_ROWS or image.shape[1] <= 2 * EDGE_COLUMNS:
        raise ValueError(f"Image too small for configured diagnostic ROI: {image.shape}")
    return image[:-BOTTOM_ROWS, EDGE_COLUMNS:-EDGE_COLUMNS]


def frame_metrics(folder: Path, mhd: Path) -> tuple[dict[str, object], np.ndarray]:
    metadata, image, raw_path = read_mhd(mhd)
    roi = diagnostic_roi(image)
    finite = np.isfinite(image)
    values = image[finite]
    roi_values = roi[np.isfinite(roi)]
    if values.size != image.size or roi_values.size != roi.size:
        raise ValueError(f"Non-finite values found in {mhd}; inspect before using it as calibration input")
    raw_hash = hashlib.sha256(raw_path.read_bytes()).hexdigest()
    row_means = roi.mean(axis=1, dtype=np.float64)
    column_means = roi.mean(axis=0, dtype=np.float64)
    metrics: dict[str, object] = {
        "folder": folder.name,
        "mhd_file": mhd.name,
        "raw_file": raw_path.name,
        "raw_bytes": raw_path.stat().st_size,
        "raw_sha256": raw_hash,
        "width": image.shape[1],
        "height": image.shape[0],
        "element_type": metadata["ElementType"],
        "tube_voltage_kv": metadata.get("Tube Voltage", ""),
        "tube_current_ua": metadata.get("Tube Current", ""),
        "exposure_ms": metadata.get("ExposureTime(ms)", ""),
        "frames_metadata": metadata.get("Frames", ""),
        "app_mode": metadata.get("AppMode", ""),
        "exp_mode": metadata.get("ExpMode", ""),
        "full_min": float(values.min()),
        "full_median": float(np.median(values)),
        "full_mean": float(values.mean(dtype=np.float64)),
        "full_std": float(values.std(dtype=np.float64)),
        "full_saturated_pct": float(np.mean(values >= SATURATION_CODE) * 100.0),
        "diagnostic_roi": f"rows[0:-{BOTTOM_ROWS}], cols[{EDGE_COLUMNS}:-{EDGE_COLUMNS}]",
        "roi_height": roi.shape[0],
        "roi_width": roi.shape[1],
        "roi_mean": float(roi_values.mean(dtype=np.float64)),
        "roi_median": float(np.median(roi_values)),
        "roi_std": float(roi_values.std(dtype=np.float64)),
        "roi_cv_pct": float(roi_values.std(dtype=np.float64) / roi_values.mean(dtype=np.float64) * 100.0),
        "roi_p99_9": float(np.percentile(roi_values, 99.9)),
        "roi_saturated_pct": float(np.mean(roi_values >= SATURATION_CODE) * 100.0),
        "roi_integer_valued_pct": float(np.mean(roi_values == np.rint(roi_values)) * 100.0),
        "roi_row_mean_min": float(row_means.min()),
        "roi_row_mean_max": float(row_means.max()),
        "roi_column_mean_min": float(column_means.min()),
        "roi_column_mean_max": float(column_means.max()),
    }
    return metrics, image


def pair_metrics(folder: str, first: np.ndarray, second: np.ndarray) -> dict[str, object]:
    a = diagnostic_roi(first).astype(np.float64)
    b = diagnostic_roi(second).astype(np.float64)
    difference = np.abs(a - b)
    sampled_a = a.ravel()[::100]
    sampled_b = b.ravel()[::100]
    return {
        "folder": folder,
        "frames": "0000/0001",
        "roi_mean_abs_diff": float(difference.mean()),
        "roi_mae_pct_mean": float(difference.mean() / ((a.mean() + b.mean()) / 2.0) * 100.0),
        "roi_median_abs_diff": float(np.median(difference)),
        "roi_p95_abs_diff": float(np.percentile(difference, 95)),
        "roi_p99_abs_diff": float(np.percentile(difference, 99)),
        "roi_max_abs_diff": float(difference.max()),
        "roi_abs_diff_gt_1000_pct": float(np.mean(difference > 1000) * 100.0),
        "roi_sampled_correlation": float(np.corrcoef(sampled_a, sampled_b)[0, 1]),
    }


def setting_metrics(stem: str, a: np.ndarray, b: np.ndarray, label_a: str, label_b: str) -> dict[str, object]:
    roi_a = diagnostic_roi(a).astype(np.float64)
    roi_b = diagnostic_roi(b).astype(np.float64)
    sampled_a = roi_a.ravel()[::100]
    sampled_b = roi_b.ravel()[::100]
    slope = float(np.cov(sampled_b, sampled_a, ddof=0)[0, 1] / np.var(sampled_b))
    return {
        "frame": stem,
        "setting_a": label_a,
        "setting_b": label_b,
        "mean_setting_a": float(roi_a.mean()),
        "mean_setting_b": float(roi_b.mean()),
        "mean_ratio_a_over_b": float(roi_a.mean() / roi_b.mean()),
        "median_ratio_a_over_b": float(np.median(roi_a) / np.median(roi_b)),
        "sampled_correlation": float(np.corrcoef(sampled_a, sampled_b)[0, 1]),
        "sampled_a_vs_b_fit_slope": slope,
        "sampled_fit_intercept": float(roi_a.mean() - slope * roi_b.mean()),
    }


def write_csv(path: Path, rows: list[dict[str, object]]) -> None:
    if not rows:
        return
    with path.open("w", newline="", encoding="utf-8-sig") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0].keys()))
        writer.writeheader()
        writer.writerows(rows)


def load_font(size: int) -> ImageFont.ImageFont:
    candidates = (
        Path(r"C:\Windows\Fonts\arial.ttf"),
        Path(r"C:\Windows\Fonts\segoeui.ttf"),
        Path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
    )
    for candidate in candidates:
        if candidate.exists():
            return ImageFont.truetype(str(candidate), size=size)
    return ImageFont.load_default()


def colorize(image: np.ndarray, low: float, high: float, scale: int = 4) -> Image.Image:
    sample = image[::scale, ::scale]
    values = np.clip((sample - low) / max(high - low, 1.0), 0.0, 1.0)
    gray = np.rint(values * 255).astype(np.uint8)
    rgb = np.repeat(gray[:, :, None], 3, axis=2)
    saturated = sample >= SATURATION_CODE
    rgb[saturated] = (217, 58, 100)
    return Image.fromarray(rgb, mode="RGB")


def draw_profile(draw: ImageDraw.ImageDraw, box: tuple[int, int, int, int], series: list[tuple[str, np.ndarray, tuple[int, int, int]]], font: ImageFont.ImageFont) -> None:
    left, top, right, bottom = box
    margin_left, margin_right, margin_top, margin_bottom = 70, 25, 25, 42
    x0, y0 = left + margin_left, top + margin_top
    x1, y1 = right - margin_right, bottom - margin_bottom
    vals = np.concatenate([values for _, values, _ in series])
    lo, hi = np.percentile(vals, [1, 99.5])
    pad = max((hi - lo) * 0.06, 1.0)
    lo, hi = lo - pad, hi + pad
    for tick in range(5):
        y = round(y0 + tick * (y1 - y0) / 4)
        draw.line((x0, y, x1, y), fill=(218, 223, 230), width=1)
        value = hi - tick * (hi - lo) / 4
        draw.text((left, y - 8), f"{value:.0f}", fill=(85, 91, 101), font=font)
    draw.line((x0, y0, x0, y1), fill=(80, 86, 96), width=2)
    draw.line((x0, y1, x1, y1), fill=(80, 86, 96), width=2)
    for tick in range(5):
        x = round(x0 + tick * (x1 - x0) / 4)
        draw.text((x - 12, y1 + 8), f"{tick * 25}%", fill=(85, 91, 101), font=font)
    for label, values, color in series:
        points = []
        for i, value in enumerate(values):
            x = x0 + i * (x1 - x0) / max(len(values) - 1, 1)
            y = y1 - (float(value) - lo) * (y1 - y0) / (hi - lo)
            y = min(max(y, y0), y1)
            points.append((round(x), round(y)))
        draw.line(points, fill=color, width=2)
        draw.text((x1 - 190, y0 + (0 if label.startswith("50") else 24)), label, fill=color, font=font)
    draw.text((x0 + (x1 - x0) // 2 - 50, bottom - 24), "saved matrix column", fill=(70, 76, 86), font=font)
    draw.text((left, top - 3), "Column mean across retained rows (pixel value)", fill=(70, 76, 86), font=font)


def make_figure(images: list[tuple[str, np.ndarray]], output: Path) -> None:
    canvas = Image.new("RGB", (1500, 1080), (255, 255, 255))
    draw = ImageDraw.Draw(canvas)
    title_font = load_font(29)
    heading_font = load_font(20)
    label_font = load_font(16)
    small_font = load_font(14)
    draw.text((50, 26), "2026-12-13 MHD/RAW acquisition diagnostic", fill=(24, 29, 38), font=title_font)
    roi_values = np.concatenate([diagnostic_roi(image).ravel() for _, image in images])
    low, high = np.percentile(roi_values, [1, 99.5])
    panel_x = (45, 775)
    image_y = 110
    for (label, image), x in zip(images, panel_x):
        draw.text((x, 72), label, fill=(35, 40, 49), font=heading_font)
        shown = colorize(image, float(low), float(high), scale=4)
        shown.thumbnail((660, 520), Image.Resampling.NEAREST)
        canvas.paste(shown, (x, image_y))
        draw.text((x, image_y + 525), "Red = pixel value 65535; display limits use pooled diagnostic ROI p1-p99.5", fill=(75, 80, 90), font=small_font)
    draw.text((45, 685), "Column-wise mean profile across retained rows", fill=(35, 40, 49), font=heading_font)
    series = []
    colors = [(34, 99, 235), (217, 119, 6)]
    for index, (label, image) in enumerate(images):
        profile = diagnostic_roi(image).mean(axis=0, dtype=np.float64)
        series.append((label.split(" ·")[0], profile, colors[index]))
    draw_profile(draw, (50, 720, 1430, 1035), series, label_font)
    draw.text((45, 1050), f"Diagnostic ROI only: rows[0:-{BOTTOM_ROWS}], columns[{EDGE_COLUMNS}:-{EDGE_COLUMNS}]. No source image was changed or cropped.", fill=(75, 80, 90), font=small_font)
    canvas.save(output, format="PNG", optimize=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="*", help="Saved acquisition folders; defaults to the two 2026-12-13 test sets")
    parser.add_argument("--save-root", type=Path, default=None, help="Root containing acquisition folders")
    parser.add_argument("--output-dir", type=Path, default=None, help="Output folder for CSV summaries and PNG diagnostic")
    args = parser.parse_args()

    workspace = Path(__file__).resolve().parents[2]
    save_root = args.save_root or workspace / "workdir" / "save"
    output_dir = args.output_dir or Path(__file__).resolve().parent
    folder_names = args.folders or list(DEFAULT_FOLDERS)
    output_dir.mkdir(parents=True, exist_ok=True)

    frames: dict[tuple[str, str], np.ndarray] = {}
    frame_rows: list[dict[str, object]] = []
    figure_images: list[tuple[str, np.ndarray]] = []
    metadata_by_folder: dict[str, dict[str, object]] = {}
    for folder_name in folder_names:
        folder = Path(folder_name)
        if not folder.is_absolute():
            folder = save_root / folder
        headers = sorted(folder.glob("*.mhd"))
        if not headers:
            raise FileNotFoundError(f"No .mhd headers found in {folder}")
        for header in headers:
            metrics, image = frame_metrics(folder, header)
            frame_rows.append(metrics)
            metadata_by_folder[folder.name] = metrics
            frames[(folder.name, header.stem)] = image
            if header.stem == "0000":
                figure_images.append((folder.name, image))

    write_csv(output_dir / "gain_raw_frame_stats_20261213.csv", frame_rows)
    pair_rows: list[dict[str, object]] = []
    for folder_name in folder_names:
        resolved = Path(folder_name)
        if not resolved.is_absolute():
            resolved = save_root / resolved
        a = frames.get((resolved.name, "0000"))
        b = frames.get((resolved.name, "0001"))
        if a is not None and b is not None:
            pair_rows.append(pair_metrics(resolved.name, a, b))
    write_csv(output_dir / "gain_raw_pair_comparison_20261213.csv", pair_rows)

    setting_rows: list[dict[str, object]] = []
    if len(figure_images) >= 2:
        first = figure_images[0][1]
        second = figure_images[1][1]
        first_meta = metadata_by_folder[figure_images[0][0]]
        second_meta = metadata_by_folder[figure_images[1][0]]
        first_label = f"{first_meta['tube_voltage_kv']}kV_{first_meta['tube_current_ua']}uA_{first_meta['exposure_ms']}ms"
        second_label = f"{second_meta['tube_voltage_kv']}kV_{second_meta['tube_current_ua']}uA_{second_meta['exposure_ms']}ms"
        setting_rows = [setting_metrics(stem, frames[(figure_images[0][0], stem)],
                                        frames[(figure_images[1][0], stem)], first_label, second_label)
                        for stem in ("0000", "0001")
                        if (figure_images[0][0], stem) in frames and (figure_images[1][0], stem) in frames]
        write_csv(output_dir / "gain_raw_setting_comparison_20261213.csv", setting_rows)
        labels = []
        for folder_name, image in figure_images[:2]:
            meta = metadata_by_folder[folder_name]
            labels.append((f"{meta['tube_current_ua']} µA · {meta['tube_voltage_kv']} kV · "
                           f"{meta['exposure_ms']} ms · {folder_name}", image))
        make_figure(labels, output_dir / "gain_mhd_diagnostic_20261213.png")

    print(f"Read {len(frame_rows)} MHD/RAW frames from {len(folder_names)} acquisition folders")
    print(f"Diagnostic outputs: {output_dir}")
    print(f"Diagnostic-only ROI removes bottom {BOTTOM_ROWS} rows and {EDGE_COLUMNS} columns on each side")
    for row in frame_rows:
        print(f"{row['folder']}/{row['mhd_file']}: full saturation={row['full_saturated_pct']:.5f}%, "
              f"ROI mean={row['roi_mean']:.3f}, ROI CV={row['roi_cv_pct']:.3f}%")
    for row in pair_rows:
        print(f"{row['folder']} pair: ROI MAE={row['roi_mae_pct_mean']:.4f}% of mean, "
              f"sampled r={row['roi_sampled_correlation']:.6f}")
    for row in setting_rows:
        print(f"cross-setting frame {row['frame']}: mean ratio {row['setting_a']}/{row['setting_b']}="
              f"{row['mean_ratio_a_over_b']:.6f}, "
              f"sampled r={row['sampled_correlation']:.6f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
