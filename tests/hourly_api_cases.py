import copy
import csv
import ctypes
import json
import math
from datetime import datetime, timedelta
from pathlib import Path


def native_flow(library, parameters, area, rain, pet, initial):
    pointer = ctypes.POINTER(ctypes.c_double)
    function = library.gh_xaj_hourly_native
    function.argtypes = [ctypes.c_size_t, ctypes.c_size_t, pointer, ctypes.c_double, pointer, pointer,
                         ctypes.c_size_t, pointer, pointer, ctypes.c_size_t, pointer, ctypes.c_char_p, ctypes.c_size_t]
    doubles = lambda values: (ctypes.c_double * len(values))(*values)
    outputs, final = doubles([0] * (10 * len(rain))), doubles([0] * 8)
    error = ctypes.create_string_buffer(512)
    assert function(len(rain), 14, doubles(parameters), area, doubles(rain), doubles(pet), 8, doubles(initial), final,
                    len(outputs), outputs, error, len(error)) == 0, error.value
    return list(outputs)[::10]


def native_hourly_gate(call, check_series, core, port, root, library, model_id, daily_dataset, configuration):
    hourly = configuration["initial_parameters"][:]
    release = sum(hourly[9:11])
    hourly_release = -math.expm1(math.log1p(-release) / 24)
    hourly[9:11] = [hourly_release * value / release for value in hourly[9:11]]
    hourly[11:14] = [value ** (1 / 24) for value in hourly[11:14]]
    equivalent = hourly[:]
    daily_release = -math.expm1(24 * math.log1p(-sum(hourly[9:11])))
    equivalent[9:11] = [daily_release * value / sum(hourly[9:11]) for value in hourly[9:11]]
    equivalent[11:14] = [value ** 24 for value in hourly[11:14]]
    events, truths, grouped_targets = [], {}, {}
    for event_index, day_index in enumerate((10, 20, 40)):
        start = datetime.fromisoformat(daily_dataset["time"][day_index])
        labels = [(start + timedelta(hours=index)).isoformat() for index in range(48)]
        rain = [0.0] * 5 + [5.0, 17.0, 8.0, 0.0] + [0.0] * 39
        pet = [0.08] * 48
        initialization = {field: daily_dataset[field][day_index - 2:day_index] for field in ("time", "precip_mm", "pet_mm")}
        _, state = core(library, configuration, initialization["precip_mm"], initialization["pet_mm"], equivalent)
        truth = native_flow(library, hourly, configuration["area_km2"], rain, pet, state)
        event = {"id": f"flood_{event_index}", "role": "val" if event_index == 2 else "train",
                 "dataset": {"time": labels, "precip_mm": rain, "pet_mm": pet, "inflow_cms": truth},
                 "initialization": {"dataset": initialization}}
        truths[event["id"]] = truth
        if event_index == 0:
            intervals = [(0, 2), (2, 3), (3, 5)] + [(index, index + 1) for index in range(5, 48)]
            path = root / "interval_targets.csv"
            rows = [[labels[begin], (start + timedelta(hours=end)).isoformat(), sum(truth[begin:end]) / (end - begin)] for begin, end in intervals]
            with path.open("w", newline="") as stream:
                csv.writer(stream).writerows([["time", "time_end", "inflow_cms"]] + rows)
            event["observation_intervals"] = str(path)
            event["dataset"].pop("inflow_cms")
            grouped_targets[event["id"]] = [(end - begin, sum(truth[begin:end]) / (end - begin)) for begin, end in intervals]
        events.append(event)
    request = {"time-step": "h", "warmup": True, "warmup-time": 48,
               "train-start-time": events[0]["dataset"]["time"][0], "train-end-time": events[2]["dataset"]["time"][0],
               "val-start-time": events[2]["dataset"]["time"][0],
               "val-end-time": (datetime.fromisoformat(events[2]["dataset"]["time"][-1]) + timedelta(hours=1)).isoformat(),
               "base_model_id": model_id, "tune_parameters": ["CS"], "save_model": {"id": "native_hourly_reference"},
               "input_policy": {"forcing_interval": "start", "pet_policy": "provided_synthetic_hourly", "basis": "synthetic control fixture only",
                                "daily_start_hour_local": 0, "utc_offset_minutes": configuration["calendar_utc_offset_minutes"]},
               "reservoir": {"other_net_volume_m3_per_step": 0, "other_net_basis": "explicit synthetic zero exchange"}, "events": events}
    response = call(port, "/train-val", request)
    check_series(response)
    assert response["model_variant"] == "xaj_hourly_native_multievent_v1"
    assert response["parameter_semantics"] == "native_hourly" and response["professional_acceptance"] == "pending"
    assert response["optimizer"]["training_event_ids"] == ["flood_0", "flood_1"]
    assert response["optimizer"]["validation_used_in_objective"] is False
    assert response["optimizer"]["best_cost"] < 1e-20
    assert response["metrics"]["train"]["mean_event_NSE"] == 1
    fitted = json.loads(Path(response["model_path"]).read_text())
    assert all(math.isclose(actual, expected, abs_tol=1e-14) for actual, expected in zip(fitted["parameters"], hourly))
    altered = copy.deepcopy(request)
    altered["save_model"]["id"] = "native_hourly_altered_validation"
    altered["events"][2]["dataset"]["inflow_cms"] = [value + 100 for value in truths["flood_2"]]
    different = call(port, "/train-val", altered)
    other_model = json.loads(Path(different["model_path"]).read_text())
    assert other_model["parameters"] == fitted["parameters"]
    assert different["optimizer"]["best_cost"] == response["optimizer"]["best_cost"]
    assert different["metrics"]["val"] != response["metrics"]["val"]
    invalid = copy.deepcopy(request)
    invalid["save_model"]["id"] = "invalid_hourly_overlap"
    invalid["events"][1]["dataset"] = copy.deepcopy(invalid["events"][0]["dataset"])
    invalid["events"][1]["observation_intervals"] = invalid["events"][0]["observation_intervals"]
    invalid["events"][1]["initialization"] = copy.deepcopy(invalid["events"][0]["initialization"])
    assert call(port, "/train-val", invalid, expected=422)["error"]["code"] == "EVENT_OVERLAP"
    invalid = copy.deepcopy(request)
    invalid["save_model"]["id"] = "invalid_hourly_future_initialization"
    invalid["events"][0]["initialization"]["dataset"]["time"] = [
        (datetime.fromisoformat(value) + timedelta(days=1)).isoformat() for value in events[0]["initialization"]["dataset"]["time"]]
    assert call(port, "/train-val", invalid, expected=422)["error"]["code"] == "INITIALIZATION_TIME_MISMATCH"
    invalid = copy.deepcopy(request)
    invalid["save_model"]["id"] = "invalid_hourly_mixed_initialization_pet"
    invalid["events"][1]["initialization"]["dataset"].pop("pet_mm")
    invalid["events"][1]["initialization"]["dataset"]["temp_c"] = [12.0, 12.0]
    assert call(port, "/train-val", invalid, expected=422)["error"]["code"] == "INPUT_SOURCE_INCOMPATIBLE"
    invalid = copy.deepcopy(request)
    invalid["save_model"]["id"] = "invalid_hourly_wrong_daily_phase"
    invalid["input_policy"]["daily_start_hour_local"] = 8
    assert call(port, "/train-val", invalid, expected=422)["error"]["code"] == "INITIALIZATION_CALENDAR_MISMATCH"
    for index, event in enumerate(events):
        simulation = {"model_id": response["model_id"], "dataset": {key: value for key, value in event["dataset"].items() if key != "inflow_cms"},
                      "initialization": event["initialization"], "reservoir": {"initial_water_level_m": 105.0}}
        simulation["dataset"]["outflow_cms"] = [0.0] * 48
        result = call(port, "/simulations", simulation)
        check_series(result)
        assert result["time-step"] == "h"
        expected = [flow for identity, flow in zip(response["series"]["event_id"], response["series"]["inflow_cms"]) if identity == event["id"]]
        assert result["series"]["inflow_cms"] == expected
        assert call(port, "/simulations", simulation)["series"] == result["series"]
        partial_series = []
        for begin, end in ((0, 17), (17, 48)):
            part = copy.deepcopy(simulation)
            part["start-time"] = event["dataset"]["time"][begin]
            part["end-time"] = (datetime.fromisoformat(event["dataset"]["time"][end - 1]) + timedelta(hours=1)).isoformat()
            if begin:
                part.pop("initialization")
                part["state_id"] = partial["state_id"]
                part["reservoir"].pop("initial_water_level_m")
            partial = call(port, "/simulations", part)
            check_series(partial)
            partial_series.extend(partial["series"]["inflow_cms"])
        assert partial_series == expected
        assert partial["series"]["water_level_m"][-1] == result["series"]["water_level_m"][-1]
        if index == 0:
            weights_values = grouped_targets[event["id"]]
            observed_mean = sum(weight * value for weight, value in weights_values) / 48
            variance = sum(weight * (value - observed_mean) ** 2 for weight, value in weights_values)
            assert variance > 0
            assert math.isclose(response["events"][0]["metrics"]["observed_volume_m3"], sum(expected) * 3600, abs_tol=1e-7)
    print("Native hourly gate passed: interval weighting, native ABI, independent event warmup, validation isolation, model-step inference and state continuation")
