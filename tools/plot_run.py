#!/usr/bin/env python3
"""Plot the CSV files written by plant_headless.

    python3 tools/plot_run.py out            # writes out/run.png
"""
import csv
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

KELVIN = 273.15
SHADE = {"oven": "#f5c4b3", "press": "#f5c4b3", "gap": "#ffffff", "cooling": "#e6f1fb"}


def read(path: Path) -> list[dict[str, str]]:
    with path.open(newline="") as handle:
        return list(csv.DictReader(handle))


def column(rows: list[dict[str, str]], key: str, offset: float = 0.0) -> list[float]:
    return [float(row[key]) - offset if row[key] else float("nan") for row in rows]


def celsius(rows: list[dict[str, str]], key: str) -> list[float]:
    return column(rows, key, KELVIN)


def main() -> None:
    out_dir = Path(sys.argv[1] if len(sys.argv) > 1 else "out")
    series = read(out_dir / "timeseries.csv")
    profile = read(out_dir / "profile.csv")

    fig, (left, right, cure) = plt.subplots(1, 3, figsize=(17, 4.5))

    minutes = [float(row["time_s"]) / 60.0 for row in series]
    left.plot(minutes, celsius(series, "oven_K"), label="oven air")
    zone = 0
    while f"belt{zone}_K" in series[0]:
        left.plot(minutes, celsius(series, f"belt{zone}_K"), label=f"belt, zone {zone}")
        zone += 1
    left.plot(minutes, celsius(series, "sheet_oven_exit_K"), linestyle="--", label="sheet at oven exit")
    left.plot(minutes, celsius(series, "face_press_exit_K"), linestyle="--", label="facing at press exit")
    left.plot(minutes, celsius(series, "core_press_exit_K"), linestyle="--",
              label="foam mid-plane at press exit")
    left.set(xlabel="time [min]", ylabel="temperature [°C]", title="Heat-up from a cold line")
    left.legend(fontsize=8, loc="upper right", bbox_to_anchor=(1.0, 0.9))
    left.grid(alpha=0.3)

    position = [float(row["position_m"]) for row in profile]
    step = position[1] - position[0]
    for axis in (right, cure):
        start = 0
        for i in range(1, len(profile) + 1):
            if i == len(profile) or profile[i]["station"] != profile[start]["station"]:
                name = profile[start]["station"]
                axis.axvspan(position[start] - step / 2, position[i - 1] + step / 2,
                             color=SHADE[name], alpha=0.35, linewidth=0)
                axis.text((position[start] + position[i - 1]) / 2, 0.98, name, fontsize=8,
                          ha="center", va="top", transform=axis.get_xaxis_transform())
                start = i
    right.step(position, celsius(profile, "equipment_K"), where="mid", color="0.4",
               linestyle=":", label="oven air / belt")
    right.plot(position, celsius(profile, "bottom_K"), label="bottom facing")
    right.plot(position, celsius(profile, "top_K"), label="top facing")
    right.plot(position, celsius(profile, "core_K"), label="foam mid-plane")
    right.set(xlabel="position along the line [m]", ylabel="temperature [°C]",
              title="Product along the line")
    low, high = right.get_ylim()
    right.set_ylim(top=high + 0.08 * (high - low))  # head room for the station names
    right.legend(fontsize=8, loc="upper left", bbox_to_anchor=(0.0, 0.9))
    right.grid(alpha=0.3)

    cure.plot(position, column(profile, "cure_core"), color="tab:green", label="foam mid-plane")
    cure.plot(position, column(profile, "cure_min"), color="tab:red", label="least cured point")
    cure.set(xlabel="position along the line [m]", ylabel="gelling conversion [-]",
             title="Cure along the line", ylim=(-0.03, 1.12))
    cure.legend(fontsize=8, loc="lower right")
    cure.grid(alpha=0.3)

    fig.tight_layout()
    target = out_dir / "run.png"
    fig.savefig(target, dpi=130)
    print(f"wrote {target}")


if __name__ == "__main__":
    main()
