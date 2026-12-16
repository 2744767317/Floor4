#!/usr/bin/env python3
"""Create and check a 13-point Gain review log. This never controls hardware."""

from __future__ import annotations

import argparse
import csv
import sys
from decimal import Decimal, InvalidOperation
from pathlib import Path


PLAN_PATH = Path(__file__).with_name("gain_stage_plan.csv")
FIELDS = [
    "stage",
    "target_gray",
    "voltage_kv",
    "current_ua",
    "exposure_ms",
    "frame_count",
    "center_value",
    "image_quality",
    "saturation_pct",
    "selected_image_index",
    "accepted",
    "image_ref",
    "notes",
]


def read_plan() -> list[dict[str, str]]:
    with PLAN_PATH.open("r", newline="", encoding="utf-8-sig") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 13 or [int(row["stage"]) for row in rows] != list(range(1, 14)):
        raise ValueError(f"Gain point plan must contain stages 1-13: {PLAN_PATH}")
    return rows


def parse_decimal(value: str, label: str, row_number: int) -> Decimal:
    try:
        parsed = Decimal(value.strip())
    except (InvalidOperation, AttributeError):
        raise ValueError(f"row {row_number}: {label} must be numeric") from None
    if not parsed.is_finite():
        raise ValueError(f"row {row_number}: {label} must be finite")
    return parsed


def create_log(output: Path, force: bool) -> None:
    if output.exists() and not force:
        raise FileExistsError(f"Refusing to overwrite {output}; choose another path or pass --force.")
    output.parent.mkdir(parents=True, exist_ok=True)
    plan = read_plan()
    with output.open("w", newline="", encoding="utf-8-sig") as stream:
        writer = csv.DictWriter(stream, fieldnames=FIELDS)
        writer.writeheader()
        for stage in plan:
            writer.writerow({"stage": stage["stage"], "target_gray": stage["target_gray"]})
    print(f"Created blank 13-stage review log: {output.resolve()}")
    print("Fill measured exposure, image quality, selection, and image reference after each approved point.")


def check_log(path: Path, max_gray_error_pct: Decimal, max_saturation_pct: Decimal) -> int:
    plan = read_plan()
    with path.open("r", newline="", encoding="utf-8-sig") as stream:
        rows = list(csv.DictReader(stream))

    issues: list[str] = []
    if len(rows) != len(plan):
        issues.append(f"expected 13 point rows; found {len(rows)}")

    for index, expected in enumerate(plan):
        row_number = index + 2
        if index >= len(rows):
            continue
        row = rows[index]
        stage = expected["stage"]
        if row.get("stage", "").strip() != stage:
            issues.append(f"row {row_number}: stage must be {stage}")
            continue
        if row.get("target_gray", "").strip() != expected["target_gray"]:
            issues.append(f"row {row_number}: target_gray must be {expected['target_gray']}")

        numeric_fields = ("voltage_kv", "current_ua", "exposure_ms", "frame_count", "center_value")
        numeric: dict[str, Decimal] = {}
        for field in numeric_fields:
            try:
                numeric[field] = parse_decimal(row.get(field, ""), field, row_number)
            except ValueError as error:
                issues.append(str(error))
        for field in ("voltage_kv", "current_ua", "exposure_ms", "frame_count"):
            if field in numeric and numeric[field] <= 0:
                issues.append(f"row {row_number}: {field} must be greater than 0")

        if "center_value" in numeric:
            target = Decimal(expected["target_gray"])
            error_pct = abs(numeric["center_value"] - target) * Decimal(100) / target
            if error_pct > max_gray_error_pct:
                issues.append(
                    f"row {row_number}: CenterValue error {error_pct:.2f}% exceeds "
                    f"{max_gray_error_pct}%"
                )

        try:
            saturation = parse_decimal(row.get("saturation_pct", ""), "saturation_pct", row_number)
            if saturation < 0 or saturation > max_saturation_pct:
                issues.append(
                    f"row {row_number}: saturation_pct {saturation}% exceeds "
                    f"the review limit {max_saturation_pct}%"
                )
        except ValueError as error:
            issues.append(str(error))

        try:
            selected_index = parse_decimal(
                row.get("selected_image_index", ""), "selected_image_index", row_number
            )
            if selected_index < 0 or ("frame_count" in numeric and selected_index >= numeric["frame_count"]):
                issues.append(f"row {row_number}: selected_image_index is outside the acquired frame list")
        except ValueError as error:
            issues.append(str(error))

        if row.get("image_quality", "").strip().upper() != "GREEN":
            issues.append(f"row {row_number}: image_quality must be GREEN")
        if row.get("accepted", "").strip().upper() != "YES":
            issues.append(f"row {row_number}: accepted must be YES")
        if not row.get("image_ref", "").strip():
            issues.append(f"row {row_number}: image_ref is required for traceability")

    if issues:
        print("Gain QC log is incomplete:", file=sys.stderr)
        for issue in issues:
            print(f"- {issue}", file=sys.stderr)
        return 1

    print("All 13 Gain points pass the recorded review gates.")
    print("This is a QC result only; it does not create a .gn. Run SDK generation and confirm Gain validity separately.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)

    init_parser = subparsers.add_parser("init", help="create a blank 13-stage log")
    init_parser.add_argument("--output", type=Path, default=Path("gain_stage_log.csv"))
    init_parser.add_argument("--force", action="store_true", help="overwrite the named output log")

    check_parser = subparsers.add_parser("check", help="validate a completed review log")
    check_parser.add_argument("csv_file", type=Path)
    check_parser.add_argument("--max-gray-error-pct", type=Decimal, default=Decimal("10"))
    check_parser.add_argument(
        "--max-saturation-pct",
        type=Decimal,
        default=Decimal("0"),
        help="project review limit; change only to a documented, approved value",
    )

    args = parser.parse_args()
    try:
        if args.command == "init":
            create_log(args.output, args.force)
            return 0
        if args.max_gray_error_pct < 0 or args.max_saturation_pct < 0:
            parser.error("review limits must not be negative")
        return check_log(args.csv_file, args.max_gray_error_pct, args.max_saturation_pct)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
