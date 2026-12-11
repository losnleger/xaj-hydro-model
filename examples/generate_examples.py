import argparse
import copy
import csv
import ctypes
import json
import math
from datetime import datetime, timedelta, timezone
from pathlib import Path


def run_core(library, symbol, parameters, area, rain, pet, initial):
    count = len(rain)
    pointer = ctypes.POINTER(ctypes.c_double)
    function = getattr(library, symbol)
    function.argtypes = [ctypes.c_size_t, ctypes.c_size_t, pointer, ctypes.c_double, pointer, pointer,
                         ctypes.c_size_t, pointer, pointer, ctypes.c_size_t, pointer, ctypes.c_char_p,
                         ctypes.c_size_t]
    function.restype = ctypes.c_int32
    doubles = lambda values: (ctypes.c_double * len(values))(*values)
    output = doubles([0.0] * (count * 10))
    final = doubles([0.0] * 8)
    error = ctypes.create_string_buffer(512)
    status = function(count, 14, doubles(parameters), area, doubles(rain), doubles(pet), 8,
                      doubles(initial), final, count * 10, output, error, len(error))
    if status:
        raise RuntimeError(error.value.decode())
    return list(output)[::10], list(final)


def save_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def save_csv(path, header, rows):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(header)
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description="Generate synthetic API examples; not professional validation data")
    parser.add_argument("--library", type=Path, required=True)
    arguments = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    library = ctypes.CDLL(str(arguments.library.resolve()))
    config = json.loads((root / "config/service_example.json").read_text(encoding="utf-8"))
    parameters = config["initial_parameters"]
    initial = config["initial_state"]
    area = config["area_km2"]
    save_csv(root / config["reservoir"]["curve_path"], ["water_level_m", "storage_m3", "area_m2"],
             [(level, (level - 90) * 500000, 500000) for level in range(90, 116, 5)])
    start = datetime(2020, 1, 1, tzinfo=timezone(timedelta(hours=8)))
    dates = [(start + timedelta(days=index)).isoformat() for index in range(60)]
    rain = [0.0, 5.0, 34.0, 0.0, 9.0, 62.0, 0.0, 0.0, 4.0, 15.0] * 6
    pet = [2.0] * 60
    target, _ = run_core(library, "gh_xaj_daily", parameters, area, rain, pet, initial)
    daily_path = "examples/data/daily_synthetic.csv"
    save_csv(root / daily_path, ["time", "precip_mm", "pet_mm", "inflow_cms", "outflow_cms"],
             zip(dates, rain, pet, target, [0.0] * 60))
    daily_train = {
        "time-step": "d", "warmup": True, "warmup-time": 2,
        "train-start-time": dates[2], "train-end-time": dates[40],
        "val-start-time": dates[40], "val-end-time": dates[50],
        "dataset": {field: daily_path for field in ["precip_mm", "pet_mm", "inflow_cms"]},
        "save_model": {"id": "xaj_daily_demo_v1"},
    }
    daily_sim = {
        "model_id": "xaj_daily_demo_v1", "start-time": dates[50],
        "end-time": (start + timedelta(days=60)).isoformat(),
        "dataset": {field: daily_path for field in ["precip_mm", "pet_mm", "outflow_cms"]},
        "reservoir": {"initial_water_level_m": 100.0, "release_mode": "provided"},
        "save_path": {"inflow": None, "water_level": None},
    }
    array_train = copy.deepcopy(daily_train)
    array_train["dataset"] = {"time": dates, "precip_mm": rain, "pet_mm": pet, "inflow_cms": target}
    array_train["save_model"]["id"] = "xaj_daily_arrays_demo_v1"
    save_json(root / "examples/requests/train-val.daily.json", daily_train)
    save_json(root / "examples/requests/train-val.daily.arrays.json", array_train)
    save_json(root / "examples/requests/simulations.daily.json", daily_sim)
    hourly = parameters[:]
    release = parameters[9] + parameters[10]
    hourly_release = -math.expm1(math.log1p(-release) / 24)
    hourly[9:11] = [hourly_release * value / release for value in parameters[9:11]]
    hourly[11:14] = [value ** (1 / 24) for value in parameters[11:14]]
    equivalent = hourly[:]
    daily_release = -math.expm1(24 * math.log1p(-sum(hourly[9:11])))
    equivalent[9:11] = [daily_release * value / sum(hourly[9:11]) for value in hourly[9:11]]
    equivalent[11:14] = [value ** 24 for value in hourly[11:14]]
    events = []
    for identity, role, day_index in [("event_train", "train", 10), ("event_val", "val", 40)]:
        daily_init = f"examples/data/{identity}_daily_init.csv"
        save_csv(root / daily_init, ["time", "precip_mm", "pet_mm"],
                 zip(dates[day_index - 2:day_index], rain[day_index - 2:day_index], pet[day_index - 2:day_index]))
        _, state = run_core(library, "gh_xaj_daily", equivalent, area,
                            rain[day_index - 2:day_index], pet[day_index - 2:day_index], initial)
        labels = [(start + timedelta(days=day_index, hours=index)).isoformat() for index in range(48)]
        event_rain = [0.0] * 5 + [5.0, 17.0, 8.0, 0.0] + [0.0] * 39
        event_pet = [0.08] * 48
        inflow, _ = run_core(library, "gh_xaj_hourly_native", hourly, area, event_rain, event_pet, state)
        event_path = f"examples/data/{identity}_hourly.csv"
        save_csv(root / event_path, ["time", "precip_mm", "pet_mm", "inflow_cms", "outflow_cms"],
                 zip(labels, event_rain, event_pet, inflow, [0.0] * 48))
        events.append({"id": identity, "role": role,
                       "dataset": {field: event_path for field in ["precip_mm", "pet_mm", "inflow_cms"]},
                       "initialization": {"dataset": {field: daily_init for field in ["precip_mm", "pet_mm"]}}})
    hourly_train = {
        "time-step": "h", "warmup": True, "warmup-time": 48, "base_model_id": "xaj_daily_demo_v1",
        "tune_parameters": ["CS"],
        "train-start-time": dates[10], "train-end-time": dates[40],
        "val-start-time": dates[40], "val-end-time": dates[42],
        "input_policy": {"forcing_interval": "start", "pet_policy": "provided_synthetic_hourly",
                         "daily_start_hour_local": 0, "utc_offset_minutes": 480,
                         "basis": "synthetic API example only"},
        "reservoir": {"other_net_volume_m3_per_step": 0, "other_net_basis": "explicit synthetic zero exchange"},
        "events": events, "save_model": {"id": "xaj_hourly_demo_v1"},
    }
    event_sim = events[1]
    hourly_sim = {
        "model_id": "xaj_hourly_demo_v1",
        "dataset": {field: f"examples/data/event_val_hourly.csv" for field in ["precip_mm", "pet_mm", "outflow_cms"]},
        "initialization": event_sim["initialization"],
        "reservoir": {"initial_water_level_m": 100.0, "release_mode": "provided"},
        "save_path": {"inflow": None, "water_level": None},
    }
    save_json(root / "examples/requests/train-val.hourly.json", hourly_train)
    save_json(root / "examples/requests/simulations.hourly.json", hourly_sim)
    print("Generated synthetic API examples. Target discharge was produced by the same core; no independent validation is implied.")


if __name__ == "__main__":
    main()
