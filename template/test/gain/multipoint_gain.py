#!/usr/bin/env python3
"""Build and apply a local multi-point flat-field model from MHD/RAW images.

The piecewise per-pixel affine model follows template/gain/multipoint_flat_compare.py:

    G_k(x,y) = (mu[k+1] - mu[k]) / (I[k+1](x,y) - I[k](x,y))
    O_k(x,y) = mu[k+1] - G_k(x,y) * I[k+1](x,y)
    I_corrected = I * G_k + O_k

This creates a Python model directory, not a vendor SDK .gn file. The model stores
the averaged calibration levels and calculates G/O in row chunks when applying it.
"""

from __future__ import annotations

import argparse
import csv
import gc
import json
import math
import os
import re
import shutil
import sys
import tempfile
import time
from collections import OrderedDict
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

import numpy as np


SCHEMA_VERSION = 1
# Saved detector images and correction templates used by this local test target.
# MHD DimSize is (columns, rows); NumPy shape is (rows, columns).
EXPECTED_SHAPE = (2340, 2952)
MHD_TYPES: dict[str, str] = {
    "MET_UCHAR": "u1",
    "MET_CHAR": "i1",
    "MET_USHORT": "u2",
    "MET_SHORT": "i2",
    "MET_UINT": "u4",
    "MET_INT": "i4",
    "MET_FLOAT": "f4",
    "MET_DOUBLE": "f8",
}
GEOMETRY_KEYS = (
    "DimSize",
    "ElementSpacing",
    "TransformMatrix",
    "Offset",
    "CenterOfRotation",
    "AppMode",
    "ExpMode",
    "Tube Voltage",
    "Tube Current",
)


def parse_mhd(path: Path) -> tuple[dict[str, str], Path, np.dtype[Any], tuple[int, int]]:
    """Read a simple, uncompressed 2-D MHD header and validate its RAW payload."""
    metadata: dict[str, str] = {}
    for line in path.read_text(encoding="ascii").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            metadata[key.strip()] = value.strip().strip('"')

    if metadata.get("NDims") != "2":
        raise ValueError(f"Only 2-D MHD images are supported: {path}")
    if metadata.get("CompressedData", "False").lower() == "true":
        raise ValueError(f"Compressed MHD is not supported: {path}")
    dims = tuple(int(part) for part in metadata.get("DimSize", "").split())
    if len(dims) != 2 or min(dims) <= 0:
        raise ValueError(f"Invalid DimSize in {path}: {metadata.get('DimSize')!r}")
    width, height = dims

    element_type = metadata.get("ElementType", "")
    type_code = MHD_TYPES.get(element_type)
    if type_code is None:
        raise ValueError(f"Unsupported ElementType {element_type!r} in {path}")
    byte_order = ">" if metadata.get("BinaryDataByteOrderMSB", "False").lower() == "true" else "<"
    dtype = np.dtype(type_code) if type_code == "u1" or type_code == "i1" else np.dtype(byte_order + type_code)

    raw_name = metadata.get("ElementDataFile", "")
    if not raw_name or raw_name.upper() == "LOCAL" or re.search(r"\s+\d+\s+\d+\s*$", raw_name):
        raise ValueError(f"Only a single external RAW file is supported: {path}")
    raw_path = (path.parent / raw_name).resolve()
    if not raw_path.is_file():
        raise FileNotFoundError(f"RAW payload referenced by {path} was not found: {raw_path}")
    expected = width * height * dtype.itemsize
    actual = raw_path.stat().st_size
    if actual != expected:
        raise ValueError(f"RAW size mismatch for {raw_path}: {actual} bytes; expected {expected}")
    shape = (height, width)
    if shape != EXPECTED_SHAPE:
        raise ValueError(
            f"Detector image size mismatch in {path}: got {shape[0]}x{shape[1]} rows/cols; "
            f"expected {EXPECTED_SHAPE[0]}x{EXPECTED_SHAPE[1]} (MHD DimSize 2952 2340)"
        )
    return metadata, raw_path, dtype, shape


def read_manifest(path: Path) -> OrderedDict[str, list[Path]]:
    """Read CSV columns stage,mhd. Multiple rows per stage are averaged."""
    groups: OrderedDict[str, list[Path]] = OrderedDict()
    with path.open("r", newline="", encoding="utf-8-sig") as stream:
        reader = csv.DictReader(stream)
        fields = {field.strip().lower() for field in (reader.fieldnames or [])}
        if not {"stage", "mhd"}.issubset(fields):
            raise ValueError("Manifest needs CSV columns named 'stage' and 'mhd'")
        for row_number, row in enumerate(reader, start=2):
            normalized = {key.strip().lower(): (value or "").strip() for key, value in row.items() if key}
            stage, image_text = normalized.get("stage", ""), normalized.get("mhd", "")
            if not stage or not image_text:
                raise ValueError(f"Manifest row {row_number} has an empty stage or mhd path")
            image_path = Path(image_text)
            if not image_path.is_absolute():
                image_path = (path.parent / image_path).resolve()
            if image_path.suffix.lower() != ".mhd":
                raise ValueError(f"Manifest row {row_number} must reference an .mhd file: {image_path}")
            groups.setdefault(stage, []).append(image_path)
    if len(groups) < 2:
        raise ValueError("At least two distinct flat-field stages are required")
    return groups


def check_compatible(reference: dict[str, str], candidate: dict[str, str], path: Path) -> None:
    """Require matching detector geometry, mode, and tube voltage when recorded."""
    for key in GEOMETRY_KEYS:
        left, right = reference.get(key), candidate.get(key)
        if left != right:
            raise ValueError(f"MHD acquisition mismatch for {key!r} in {path}: {right!r} != {left!r}")


def parse_roi(spec: str | None, shape: tuple[int, int]) -> tuple[int, int, int, int]:
    if not spec:
        return 0, shape[0], 0, shape[1]
    try:
        row_part, col_part = spec.split(",", 1)
        row_start, row_stop = (int(value) for value in row_part.split(":", 1))
        col_start, col_stop = (int(value) for value in col_part.split(":", 1))
    except (TypeError, ValueError) as error:
        raise ValueError("ROI format is ROW_START:ROW_STOP,COL_START:COL_STOP") from error
    if not (0 <= row_start < row_stop <= shape[0] and 0 <= col_start < col_stop <= shape[1]):
        raise ValueError(f"ROI {spec!r} is outside image shape {shape}")
    return row_start, row_stop, col_start, col_stop


def make_view(raw_path: Path, dtype: np.dtype[Any], shape: tuple[int, int]) -> np.memmap:
    return np.memmap(raw_path, dtype=dtype, mode="r", shape=shape)


def load_training_corrections(args: argparse.Namespace, reference_metadata: dict[str, str], shape: tuple[int, int]):
    offset = defect = None
    provenance: dict[str, Any] = {}
    for model_path, kind, array_name, algorithm in (
        (args.offset_model, "Offset", "offset_residual.npy", "per-pixel_dark_residual_v1"),
        (args.defect_model, "Defect", "defect_mask.npy", "persistent_spatial_outlier_mask_v1"),
    ):
        if model_path is None:
            continue
        directory = model_path.resolve()
        metadata = json.loads((directory / "metadata.json").read_text(encoding="utf-8"))
        if metadata.get("schema_version") != 1 or metadata.get("algorithm") != algorithm:
            raise ValueError(f"Unsupported {kind} model or schema: {directory}")
        if tuple(metadata.get("shape_rows_cols", ())) != shape:
            raise ValueError(f"{kind} model shape does not match Gain input geometry")
        if metadata.get("geometry") != {key: reference_metadata[key] for key in GEOMETRY_KEYS if key in reference_metadata}:
            raise ValueError(f"{kind} model acquisition geometry does not match Gain input data")
        if kind == "Defect" and not metadata.get("review_approved", False):
            raise ValueError("Defect candidate must be reviewed and approved in Acquire before refitting Gain")
        array_path = directory / array_name
        actual_hash = hashlib.sha256(array_path.read_bytes()).hexdigest()
        expected_hash = metadata.get("sha256", {}).get(array_name)
        if actual_hash.lower() != str(expected_hash).lower():
            raise ValueError(f"{kind} model array hash mismatch: {array_path}")
        loaded = np.load(array_path, mmap_mode="r", allow_pickle=False)
        if kind == "Offset":
            if loaded.dtype != np.dtype("<f4") or loaded.shape != shape:
                raise ValueError("Offset residual must be little-endian float32 with detector shape")
            offset = loaded
        else:
            if loaded.dtype != np.dtype("bool") or loaded.shape != shape:
                raise ValueError("Defect mask must be boolean with detector shape")
            defect = loaded
        provenance[f"{kind.lower()}_model_directory"] = str(directory)
        provenance[f"{kind.lower()}_model_sha256"] = actual_hash
    return offset, defect, provenance


def apply_training_corrections(image: np.ndarray, offset: np.ndarray | None, defect: np.ndarray | None) -> np.ndarray:
    corrected = np.asarray(image, dtype=np.float32).copy()
    if offset is not None:
        corrected -= offset
    if defect is not None:
        rows, columns = np.nonzero(defect)
        if rows.size:
            original = corrected.copy()
            neighbors = np.full((8, rows.size), np.nan, dtype=np.float32)
            index = 0
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    if dx == 0 and dy == 0:
                        continue
                    y, x = rows + dy, columns + dx
                    inside = (y >= 0) & (y < corrected.shape[0]) & (x >= 0) & (x < corrected.shape[1])
                    positions = np.flatnonzero(inside)
                    if positions.size:
                        good = positions[~defect[y[positions], x[positions]]]
                        neighbors[index, good] = original[y[good], x[good]]
                    index += 1
            with np.errstate(all="ignore"):
                repaired = np.nanmedian(neighbors, axis=0)
            usable = np.isfinite(repaired)
            corrected[rows[usable], columns[usable]] = repaired[usable]
    return corrected


def fit_model(args: argparse.Namespace) -> int:
    manifest_path = args.manifest.resolve()
    output_path = args.output.resolve()
    if output_path.exists():
        raise FileExistsError(f"Model directory already exists; choose a new path: {output_path}")
    groups = read_manifest(manifest_path)
    if len(groups) != args.expected_levels:
        raise ValueError(
            f"This local Gain workflow requires exactly {args.expected_levels} distinct measured stages; "
            f"the manifest contains {len(groups)}"
        )

    entries: list[dict[str, Any]] = []
    reference_metadata: dict[str, str] | None = None
    reference_dtype: np.dtype[Any] | None = None
    image_shape: tuple[int, int] | None = None
    for stage, paths in groups.items():
        stage_entries = []
        for image_path in paths:
            metadata, raw_path, dtype, shape = parse_mhd(image_path)
            if reference_metadata is None:
                reference_metadata, reference_dtype, image_shape = metadata, dtype, shape
            else:
                check_compatible(reference_metadata, metadata, image_path)
                if shape != image_shape or dtype != reference_dtype:
                    raise ValueError(f"MHD shape/type mismatch in {image_path}: {shape}/{dtype} != {image_shape}/{reference_dtype}")
            stage_entries.append((image_path, raw_path, dtype, shape))
        entries.append({"stage": stage, "frames": stage_entries})

    assert reference_metadata is not None and reference_dtype is not None and image_shape is not None
    shape = image_shape
    offset_model, defect_model, training_corrections = load_training_corrections(args, reference_metadata, shape)
    roi = parse_roi(args.roi, shape)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    saturation_value = None if args.saturation_value.lower() == "none" else float(args.saturation_value)
    if saturation_value is not None and not math.isfinite(saturation_value):
        raise ValueError("saturation value must be finite or 'none'")
    if not math.isfinite(args.min_delta) or args.min_delta < 0:
        raise ValueError("min-delta must be finite and >= 0")
    if not math.isfinite(args.min_valid_fraction) or not 0.0 < args.min_valid_fraction <= 1.0:
        raise ValueError("min-valid-fraction must be in (0, 1]")
    if args.chunk_rows < 1:
        raise ValueError("chunk-rows must be >= 1")

    temp_path: Path | None = None
    level_images = valid_map = None
    slab = valid = increments = slab_roi = mask_roi = reordered = None
    try:
        temp_path = Path(tempfile.mkdtemp(prefix=f".{output_path.name}.building-", dir=output_path.parent))
        level_array_path = temp_path / "level_images.npy"
        level_images = np.lib.format.open_memmap(
            level_array_path, mode="w+", dtype=np.float32,
            shape=(len(entries), shape[0], shape[1]),
        )

        for level_index, entry in enumerate(entries):
            frame_info = entry["frames"]
            frame_views = [make_view(raw_path, dtype, frame_shape) for _, raw_path, dtype, frame_shape in frame_info]
            for row_start in range(0, shape[0], args.chunk_rows):
                row_stop = min(row_start + args.chunk_rows, shape[0])
                accumulator = np.zeros((row_stop - row_start, shape[1]), dtype=np.float64)
                for frame in frame_views:
                    sample = apply_training_corrections(np.asarray(frame), offset_model, defect_model)
                    accumulator += np.asarray(sample[row_start:row_stop], dtype=np.float64)
                level_images[level_index, row_start:row_stop] = (accumulator / len(frame_info)).astype(np.float32)
            del frame_views
            print(f"已平均档位 {entry['stage']!r}：{len(frame_info)} 帧")

        # First find a common finite, unsaturated set and sort stages by measured
        # reference level. Monotonicity is checked after sorting, independent of CSV order.
        valid_map = np.lib.format.open_memmap(
            temp_path / "valid_mask.npy", mode="w+", dtype=np.bool_, shape=shape,
        )
        preliminary_mu = np.zeros(len(entries), dtype=np.float64)
        roi_row0, roi_row1, roi_col0, roi_col1 = roi
        for row_start in range(0, shape[0], args.chunk_rows):
            row_stop = min(row_start + args.chunk_rows, shape[0])
            slab = np.asarray(level_images[:, row_start:row_stop, :], dtype=np.float32)
            valid = np.all(np.isfinite(slab), axis=0)
            if saturation_value is not None:
                valid &= np.all(slab < saturation_value, axis=0)
            valid_map[row_start:row_stop] = valid

            local_start = max(row_start, roi_row0)
            local_stop = min(row_stop, roi_row1)
            if local_start < local_stop:
                slab_roi = slab[:, local_start - row_start:local_stop - row_start, roi_col0:roi_col1]
                mask_roi = valid[local_start - row_start:local_stop - row_start, roi_col0:roi_col1]
                count = int(mask_roi.sum())
                if count:
                    for level_index in range(len(entries)):
                        preliminary_mu[level_index] += float(slab_roi[level_index][mask_roi].sum(dtype=np.float64))
        valid_map.flush()
        level_images.flush()
        valid_count = int(np.asarray(valid_map, dtype=np.bool_)[roi_row0:roi_row1, roi_col0:roi_col1].sum(dtype=np.int64))
        if valid_count == 0:
            raise ValueError("No finite, unsaturated pixels remain inside the selected ROI")
        preliminary_mu /= valid_count
        order = np.argsort(preliminary_mu)
        if np.any(np.diff(preliminary_mu[order]) <= 0):
            raise ValueError("Calibration levels do not have strictly increasing ROI reference means")

        # Sort levels by measured reference signal, matching the source script.
        if not np.array_equal(order, np.arange(len(entries))):
            for row_start in range(0, shape[0], args.chunk_rows):
                row_stop = min(row_start + args.chunk_rows, shape[0])
                reordered = np.asarray(level_images[:, row_start:row_stop, :], dtype=np.float32).copy()
                level_images[:, row_start:row_stop, :] = reordered[order]
            entries = [entries[int(index)] for index in order]
            level_images.flush()

        # Drop pixels saturated at any level and pixels whose response does not
        # strictly rise at every adjacent stage. One common mask is used at fit.
        mu = np.zeros(len(entries), dtype=np.float64)
        valid_count = 0
        for row_start in range(0, shape[0], args.chunk_rows):
            row_stop = min(row_start + args.chunk_rows, shape[0])
            slab = np.asarray(level_images[:, row_start:row_stop, :], dtype=np.float32)
            valid = np.all(np.isfinite(slab), axis=0)
            if saturation_value is not None:
                valid &= np.all(slab < saturation_value, axis=0)
            increments = np.diff(slab.astype(np.float64), axis=0)
            valid &= np.all(increments > args.min_delta, axis=0)
            valid_map[row_start:row_stop] = valid

            local_start = max(row_start, roi_row0)
            local_stop = min(row_stop, roi_row1)
            if local_start < local_stop:
                slab_roi = slab[:, local_start - row_start:local_stop - row_start, roi_col0:roi_col1]
                mask_roi = valid[local_start - row_start:local_stop - row_start, roi_col0:roi_col1]
                count = int(mask_roi.sum())
                if count:
                    valid_count += count
                    for level_index in range(len(entries)):
                        mu[level_index] += float(slab_roi[level_index][mask_roi].sum(dtype=np.float64))
        valid_map.flush()
        if valid_count == 0:
            raise ValueError("No valid, monotonically increasing pixels remain inside the selected ROI")
        roi_area = (roi_row1 - roi_row0) * (roi_col1 - roi_col0)
        valid_fraction_roi = valid_count / roi_area
        if valid_fraction_roi < args.min_valid_fraction:
            raise ValueError(
                f"Only {valid_fraction_roi:.2%} of pixels in the reference ROI are usable; "
                f"at least {args.min_valid_fraction:.2%} are required"
            )
        mu /= valid_count
        if np.any(np.diff(mu) <= 0):
            raise ValueError("Reference means lost strict ordering after excluding non-monotonic pixels")

        valid_pixels = int(np.asarray(valid_map, dtype=np.bool_).sum(dtype=np.int64))
        model_metadata = {
            "schema_version": SCHEMA_VERSION,
            "algorithm": "per-pixel_piecewise_linear_flat_field",
            "source_script": "template/gain/multipoint_flat_compare.py",
            "created_utc": datetime.now(timezone.utc).isoformat(),
            "shape_rows_cols": list(shape),
            "input_element_type": reference_metadata.get("ElementType"),
            "input_dtype": str(reference_dtype),
            "geometry": {key: reference_metadata[key] for key in GEOMETRY_KEYS if key in reference_metadata},
            "roi_rows_cols_exclusive": list(roi),
            "saturation_value_exclusive": saturation_value,
            "min_delta": args.min_delta,
            "valid_pixels_full_image": valid_pixels,
            "valid_fraction_full_image": valid_pixels / (shape[0] * shape[1]),
            "valid_pixels_in_reference_roi": valid_count,
            "valid_fraction_in_reference_roi": valid_fraction_roi,
            "minimum_valid_fraction_in_reference_roi": args.min_valid_fraction,
            "training_corrections": training_corrections,
            "reference_means": [float(value) for value in mu],
            "levels": [
                {
                    "label": entry["stage"],
                    "frame_count": len(entry["frames"]),
                    "mhd_files": [str(item[0]) for item in entry["frames"]],
                }
                for entry in entries
            ],
            "notes": [
                "这是本地 Python 模型，不是厂商 SDK .gn 文件。",
                "应用时无效标定像素保持输入原值。",
                "标定输入应为无遮挡平场，并保持几何、模式和能谱一致。",
            ],
        }
        (temp_path / "metadata.json").write_text(
            json.dumps(model_metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8",
        )
        # Release every view before closing the mapped files. On Windows an
        # open memmap prevents the completed model directory from being renamed.
        level_images.flush()
        valid_map.flush()
        slab = valid = increments = slab_roi = mask_roi = reordered = None
        valid_map._mmap.close()
        level_images._mmap.close()
        valid_map = level_images = None
        gc.collect()
        for attempt in range(8):
            try:
                os.rename(temp_path, output_path)
                break
            except PermissionError:
                if attempt == 7:
                    raise
                # Windows scanners can briefly hold a newly written NPY file
                # after its mapping has closed; retry the atomic publication.
                time.sleep(0.25)
        temp_path = None

        print(f"本地模板已生成：{output_path}")
        print(f"档位数：{len(entries)}；按实测 ROI 灰度排序后的均值：" + ", ".join(f"{value:.3f}" for value in mu))
        print(f"有效标定像素：{valid_pixels}/{shape[0] * shape[1]}（{valid_pixels / (shape[0] * shape[1]):.2%}）")
        print("该模型不是 SDK .gn 文件，也没有改写当前 WORKDIR/Correct 模板。")
        return 0
    finally:
        # Also close maps on validation errors so the temporary directory can
        # be removed reliably on Windows.
        slab = valid = increments = slab_roi = mask_roi = reordered = None
        for mapped in (valid_map, level_images):
            mmap = getattr(mapped, "_mmap", None) if mapped is not None else None
            if mmap is not None and not mmap.closed:
                mmap.close()
        if temp_path is not None and temp_path.exists():
            try:
                shutil.rmtree(temp_path)
            except OSError as cleanup_error:
                print(f"警告：无法清理临时模型目录 {temp_path}: {cleanup_error}", file=sys.stderr)


def model_signature(metadata: dict[str, Any], candidate: dict[str, str], shape: tuple[int, int]) -> None:
    if tuple(metadata.get("shape_rows_cols", ())) != shape:
        raise ValueError(f"Model/image shape mismatch: {metadata.get('shape_rows_cols')} != {shape}")
    reference = metadata.get("geometry", {})
    for key in GEOMETRY_KEYS:
        expected, actual = reference.get(key), candidate.get(key)
        if expected != actual:
            raise ValueError(f"Model/image acquisition mismatch for {key!r}: {expected!r} != {actual!r}")


def summarize_accumulators(sums: np.ndarray, squares: float, count: int) -> dict[str, float | int | None]:
    if count == 0:
        return {"count": 0, "mean": None, "std": None, "cv_pct": None}
    mean = float(sums[0] / count)
    variance = max(float(squares / count) - mean * mean, 0.0)
    std = math.sqrt(variance)
    return {"count": count, "mean": mean, "std": std, "cv_pct": std / abs(mean) * 100 if mean else None}


def apply_model(args: argparse.Namespace) -> int:
    model_path, input_path, output_path = args.model.resolve(), args.input.resolve(), args.output.resolve()
    if input_path.suffix.lower() != ".mhd" or output_path.suffix.lower() != ".mhd":
        raise ValueError("input and output paths must both end in .mhd")
    metadata_path = model_path / "metadata.json"
    levels_path = model_path / "level_images.npy"
    mask_path = model_path / "valid_mask.npy"
    if not metadata_path.is_file() or not levels_path.is_file() or not mask_path.is_file():
        raise FileNotFoundError(f"Not a complete local Gain model directory: {model_path}")
    model = json.loads(metadata_path.read_text(encoding="utf-8"))
    if model.get("schema_version") != SCHEMA_VERSION:
        raise ValueError(f"Unsupported model schema version: {model.get('schema_version')}")
    image_metadata, input_raw, input_dtype, shape = parse_mhd(input_path)
    model_signature(model, image_metadata, shape)
    if model.get("input_dtype") != str(input_dtype) or model.get("input_element_type") != image_metadata.get("ElementType"):
        raise ValueError(
            f"Model/image pixel type mismatch: model {model.get('input_element_type')}/{model.get('input_dtype')}, "
            f"image {image_metadata.get('ElementType')}/{input_dtype}"
        )
    level_images = np.load(levels_path, mmap_mode="r", allow_pickle=False)
    valid_map = np.load(mask_path, mmap_mode="r", allow_pickle=False)
    expected_levels = len(model.get("reference_means", []))
    if level_images.shape != (expected_levels, *shape) or valid_map.shape != shape or expected_levels < 2:
        raise ValueError("Model array shapes do not agree with metadata or input image")
    raw_output_path = output_path.with_suffix(".raw")
    report_path = output_path.with_suffix(".gain_report.json")
    header_temp_path = output_path.with_name(output_path.name + ".tmp")
    if any(path.exists() for path in (output_path, raw_output_path, report_path, header_temp_path)):
        raise FileExistsError(f"One or more output files already exist for: {output_path}")
    output_path.parent.mkdir(parents=True, exist_ok=True)
    if args.chunk_rows < 1:
        raise ValueError("chunk-rows must be >= 1")

    source = make_view(input_raw, input_dtype, shape)
    sat_value = model.get("saturation_value_exclusive")
    row0, row1, col0, col1 = model["roi_rows_cols_exclusive"]
    means = np.asarray(model["reference_means"], dtype=np.float64)
    profiles_row_before = np.zeros(shape[0], dtype=np.float64)
    profiles_row_after = np.zeros(shape[0], dtype=np.float64)
    profiles_col_before = np.zeros(shape[1], dtype=np.float64)
    profiles_col_after = np.zeros(shape[1], dtype=np.float64)
    profiles_col_count = np.zeros(shape[1], dtype=np.int64)
    roi_count_before = roi_count_after = 0
    roi_sum_before = roi_sum_after = 0.0
    roi_sq_before = roi_sq_after = 0.0
    input_saturated = 0
    raw_created = False
    report_created = False
    header_created = False
    try:
        with raw_output_path.open("xb") as raw_stream:
            raw_created = True
            for row_start in range(0, shape[0], args.chunk_rows):
                row_stop = min(row_start + args.chunk_rows, shape[0])
                image = np.asarray(source[row_start:row_stop], dtype=np.float32)
                indices = np.zeros(image.shape, dtype=np.uint16)
                for level_index in range(1, expected_levels - 1):
                    threshold = np.asarray(level_images[level_index, row_start:row_stop], dtype=np.float32)
                    indices += (image >= threshold)

                valid = np.asarray(valid_map[row_start:row_stop], dtype=np.bool_)
                can_correct = valid & np.isfinite(image)
                if sat_value is not None:
                    input_saturated += int(np.count_nonzero(image >= float(sat_value)))
                    can_correct &= image < float(sat_value)
                corrected = image.copy()

                if args.outside == "identity":
                    low = np.asarray(level_images[0, row_start:row_stop], dtype=np.float32)
                    high = np.asarray(level_images[-1, row_start:row_stop], dtype=np.float32)
                    can_correct &= (image >= low) & (image <= high)

                for segment in range(expected_levels - 1):
                    selected = can_correct & (indices == segment)
                    if not np.any(selected):
                        continue
                    left = np.asarray(level_images[segment, row_start:row_stop], dtype=np.float64)
                    right = np.asarray(level_images[segment + 1, row_start:row_stop], dtype=np.float64)
                    denominator = right - left
                    safe = selected & (denominator > float(model["min_delta"]))
                    if not np.any(safe):
                        continue
                    gain = (means[segment + 1] - means[segment]) / denominator[safe]
                    offset = means[segment + 1] - gain * right[safe]
                    corrected[safe] = (image[safe].astype(np.float64) * gain + offset).astype(np.float32)
                finite_input = np.isfinite(image)
                if np.any(finite_input & ~np.isfinite(corrected)):
                    raise ValueError(f"Non-finite corrected value produced in rows {row_start}:{row_stop}")

                out_chunk = np.asarray(corrected, dtype="<f4")
                out_chunk.tofile(raw_stream)

                metric_start, metric_stop = max(row_start, row0), min(row_stop, row1)
                if metric_start < metric_stop:
                    a = image[metric_start - row_start:metric_stop - row_start, col0:col1].astype(np.float64)
                    b = corrected[metric_start - row_start:metric_stop - row_start, col0:col1].astype(np.float64)
                    valid_metric = np.isfinite(a) & np.isfinite(b)
                    if sat_value is not None:
                        valid_metric &= a < float(sat_value)
                    count_each_row = valid_metric.sum(axis=1)
                    count_each_col = valid_metric.sum(axis=0)
                    sum_each_row_a = np.where(valid_metric, a, 0).sum(axis=1)
                    sum_each_row_b = np.where(valid_metric, b, 0).sum(axis=1)
                    sum_each_col_a = np.where(valid_metric, a, 0).sum(axis=0)
                    sum_each_col_b = np.where(valid_metric, b, 0).sum(axis=0)
                    profiles_row_before[metric_start:metric_stop] += np.divide(sum_each_row_a, count_each_row, out=np.zeros_like(sum_each_row_a), where=count_each_row > 0)
                    profiles_row_after[metric_start:metric_stop] += np.divide(sum_each_row_b, count_each_row, out=np.zeros_like(sum_each_row_b), where=count_each_row > 0)
                    profiles_col_before[col0:col1] += sum_each_col_a
                    profiles_col_after[col0:col1] += sum_each_col_b
                    profiles_col_count[col0:col1] += count_each_col
                    roi_count_before += int(valid_metric.sum())
                    roi_count_after += int(valid_metric.sum())
                    roi_sum_before += float(np.where(valid_metric, a, 0).sum())
                    roi_sum_after += float(np.where(valid_metric, b, 0).sum())
                    roi_sq_before += float(np.where(valid_metric, a * a, 0).sum())
                    roi_sq_after += float(np.where(valid_metric, b * b, 0).sum())

        # Convert per-row accumulated averages and per-column sums to profiles.
        # All rows/columns in the chosen ROI should contain valid pixels; empty bins
        # remain zero and are excluded from the reported profile CV.
        row_before = profiles_row_before[row0:row1]
        row_after = profiles_row_after[row0:row1]
        col_count = profiles_col_count[col0:col1]
        col_before = np.divide(
            profiles_col_before[col0:col1], col_count,
            out=np.zeros_like(profiles_col_before[col0:col1]), where=col_count > 0,
        )
        col_after = np.divide(
            profiles_col_after[col0:col1], col_count,
            out=np.zeros_like(profiles_col_after[col0:col1]), where=col_count > 0,
        )
        profile_stats: dict[str, Any] = {}
        for name, values in (("row_before", row_before), ("row_after", row_after), ("column_before", col_before), ("column_after", col_after)):
            nonzero = values[values != 0]
            profile_stats[name] = summarize_accumulators(
                np.asarray([nonzero.sum(dtype=np.float64)]),
                float(np.square(nonzero, dtype=np.float64).sum(dtype=np.float64)),
                int(nonzero.size),
            )
        report = {
            "model": str(model_path),
            "input_mhd": str(input_path),
            "output_mhd": str(output_path),
            "outside_behavior": args.outside,
            "roi_rows_cols_exclusive": [row0, row1, col0, col1],
            "input_saturated_pixels_full_image": input_saturated,
            "roi_before": summarize_accumulators(np.asarray([roi_sum_before]), roi_sq_before, roi_count_before),
            "roi_after": summarize_accumulators(np.asarray([roi_sum_after]), roi_sq_after, roi_count_after),
            "row_column_profile_cv": profile_stats,
            "caution": "ROI CV 与行列剖面是诊断指标，不是验收标准，也不能证明探测器已达到平场要求。",
        }
        with report_path.open("x", encoding="utf-8") as report_stream:
            report_created = True
            report_stream.write(json.dumps(report, ensure_ascii=False, indent=2) + "\n")

        header_lines = input_path.read_text(encoding="ascii").splitlines()
        output_lines = []
        replaced_data_file = False
        for line in header_lines:
            if line.split("=", 1)[0].strip() == "ElementDataFile":
                output_lines.append(f"ElementDataFile = {raw_output_path.name}")
                replaced_data_file = True
            elif line.split("=", 1)[0].strip() == "ElementType":
                output_lines.append("ElementType = MET_FLOAT")
            elif line.split("=", 1)[0].strip() == "BinaryDataByteOrderMSB":
                output_lines.append("BinaryDataByteOrderMSB = False")
            else:
                output_lines.append(line)
        if not replaced_data_file:
            raise ValueError(f"MHD header has no ElementDataFile entry: {input_path}")
        with header_temp_path.open("x", encoding="ascii") as header_stream:
            header_created = True
            header_stream.write("\n".join(output_lines) + "\n")
        os.rename(header_temp_path, output_path)
    except Exception:
        if raw_created and raw_output_path.exists():
            raw_output_path.unlink()
        if report_created and report_path.exists():
            report_path.unlink()
        if header_created and header_temp_path.exists():
            header_temp_path.unlink()
        raise
    finally:
        del source, level_images, valid_map

    before, after = report["roi_before"], report["roi_after"]
    print(f"校正后图像：{output_path}")
    print(f"ROI 均值：{before['mean']:.4f} → {after['mean']:.4f}；变异系数 CV：{before['cv_pct']:.4f}% → {after['cv_pct']:.4f}%")
    print(f"行均值 CV：{profile_stats['row_before']['cv_pct']:.4f}% → {profile_stats['row_after']['cv_pct']:.4f}%")
    print(f"列均值 CV：{profile_stats['column_before']['cv_pct']:.4f}% → {profile_stats['column_after']['cv_pct']:.4f}%")
    print(f"指标报告：{output_path.parent / report_path.name}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)

    fit = commands.add_parser("fit", help="average flat-field stages and build a local model")
    fit.add_argument("--manifest", required=True, type=Path, help="CSV with columns stage,mhd; relative paths use the CSV folder")
    fit.add_argument("--output", required=True, type=Path, help="new model directory; it must not already exist")
    fit.add_argument("--roi", help="reference ROI row0:row1,col0:col1; default is the full frame")
    fit.add_argument("--saturation-value", default="65535", help="exclude pixels >= value; use 'none' to disable")
    fit.add_argument("--min-delta", type=float, default=1e-6, help="minimum positive adjacent-stage pixel increment")
    fit.add_argument("--min-valid-fraction", type=float, default=0.90, help="minimum usable monotonic, unsaturated fraction inside the reference ROI")
    fit.add_argument("--chunk-rows", type=int, default=24, help="row slab size for bounded memory use")
    fit.add_argument("--expected-levels", type=int, default=10, help="required number of distinct measured stages (default: 10)")
    fit.add_argument("--offset-model", type=Path, help="apply this frozen local Offset model to every training flat")
    fit.add_argument("--defect-model", type=Path, help="apply this reviewed local Defect model to every training flat")
    fit.set_defaults(func=fit_model)

    apply = commands.add_parser("apply", help="apply a model to one MHD/RAW image")
    apply.add_argument("--model", required=True, type=Path, help="model directory created by fit")
    apply.add_argument("--input", required=True, type=Path, help="input .mhd")
    apply.add_argument("--output", required=True, type=Path, help="new output .mhd; a float32 .raw is written beside it")
    apply.add_argument("--outside", choices=("extrapolate", "identity"), default="extrapolate", help="out-of-range behavior; extrapolate matches the source script")
    apply.add_argument("--chunk-rows", type=int, default=24, help="row slab size for bounded memory use")
    apply.set_defaults(func=apply_model)
    return parser


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    try:
        return int(args.func(args))
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as error:
        print(f"错误：{error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
