import copy
import csv
import ctypes
import functools
import hashlib
import http.server
import io
import json
import math
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
import xml.sax.saxutils
import zipfile
from datetime import datetime, timedelta, timezone
from hourly_api_cases import native_hourly_gate


def free_port():
    with socket.socket() as connection:
        connection.bind(("127.0.0.1", 0))
        return connection.getsockname()[1]


def call(port, route, payload, expected=200, key=None, raw=False):
    body = payload if raw else json.dumps(payload).encode()
    headers = {"Content-Type": "application/json"}
    if key:
        headers["Idempotency-Key"] = key
    request = urllib.request.Request(f"http://127.0.0.1:{port}{route}", body, headers)
    try:
        with urllib.request.urlopen(request, timeout=120) as response:
            status, result = response.status, json.load(response)
    except urllib.error.HTTPError as error:
        status, result = error.code, json.load(error)
    assert status == expected, (status, expected, result)
    if expected != 200:
        assert {"code", "message", "field", "run_id"} <= result["error"].keys()
    return result


def core(library, configuration, precipitation, pet, parameters=None):
    count = len(precipitation)
    function = library.gh_xaj_daily
    pointer = ctypes.POINTER(ctypes.c_double)
    function.argtypes = [ctypes.c_size_t, ctypes.c_size_t, pointer, ctypes.c_double,
                         pointer, pointer, ctypes.c_size_t, pointer, pointer,
                         ctypes.c_size_t, pointer, ctypes.c_char_p, ctypes.c_size_t]
    def doubles(values):
        return (ctypes.c_double * len(values))(*values)
    outputs, final_state = doubles([0] * (count * 10)), doubles([0] * 8)
    error = ctypes.create_string_buffer(512)
    status = function(count, 14, doubles(parameters or configuration["initial_parameters"]),
                      configuration["area_km2"], doubles(precipitation), doubles(pet), 8,
                      doubles(configuration["initial_state"]), final_state,
                      count * 10, outputs, error, len(error))
    assert status == 0, error.value
    return list(outputs)[::10], list(final_state)


def xlsx(path, rows, formula=False):
    sheet_rows = []
    for row_index, row in enumerate(rows, 1):
        cells = []
        for column, value in enumerate(row):
            if value is None:
                continue
            reference = f"{chr(65 + column)}{row_index}"
            if isinstance(value, str):
                cells.append(f'<c r="{reference}" t="inlineStr"><is><t>{xml.sax.saxutils.escape(value)}</t></is></c>')
            else:
                expression = "<f>1+1</f>" if formula and row_index == 2 and column == 1 else ""
                cells.append(f'<c r="{reference}">{expression}<v>{value}</v></c>')
        sheet_rows.append(f'<row r="{row_index}">{"".join(cells)}</row>')
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("xl/workbook.xml", '<workbook xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="data" sheetId="1" r:id="first"/></sheets></workbook>')
        archive.writestr("xl/_rels/workbook.xml.rels", '<Relationships><Relationship Id="first" Target="worksheets/data.xml"/></Relationships>')
        archive.writestr("xl/worksheets/data.xml", '<worksheet><sheetData>' + "".join(sheet_rows) + '</sheetData></worksheet>')


def check_series(response):
    series = response["series"]
    with open(response["inflow"], encoding="utf-8", newline="") as stream:
        rows = list(csv.DictReader(stream))
    assert series["time"] == [row["time"] for row in rows]
    assert series["time_end"] == [row["time_end"] for row in rows]
    assert series["inflow_cms"] == [float(row["inflow_cms"]) for row in rows]
    if response["water_level"] is None:
        assert series["water_level_m"] is None
    else:
        with open(response["water_level"], encoding="utf-8", newline="") as stream:
            levels = list(csv.DictReader(stream))
        assert series["time_end"] == [row["time_end"] for row in levels]
        assert series["water_level_m"] == [float(row["water_level_m"]) for row in levels]
        assert len(series["water_level_m"]) == len(series["inflow_cms"])


def hourly_api_gate(port, root, library, model_id, daily_dataset, configuration):
    start = datetime.fromisoformat(daily_dataset["time"][45])
    stamps = [(start + timedelta(hours=index)).isoformat() for index in range(48)]
    hourly = {"model_id": model_id, "time-step": "h",
              "dataset": {"time": stamps, "precip_mm": [0.0] * 12 + [10.0] * 4 + [0.0] * 32,
                          "pet_mm": [0.1] * 48, "outflow_cms": [0.0] * 48},
              "initialization": {"dataset": {field: daily_dataset[field] for field in ["time", "precip_mm", "pet_mm"]}},
              "reservoir": {"initial_water_level_m": 105.0, "other_net_volume_m3_per_step": 0,
                            "other_net_basis": "explicit test zero exchange"},
              "hourly_adaptation": {"acknowledge_exploratory": True, "forcing_interval": "start",
                                    "pet_policy": "provided_hourly_pet_scenario",
                                    **{field: "synthetic API control fixture; not professional evidence" for field in
                                       ["forcing_basis", "pet_basis", "initial_level_basis", "outflow_basis", "daily_initialization_basis"]}}}
    full = call(port, "/simulations", hourly)
    check_series(full)
    assert full["professional_acceptance"] == "pending" and full["time_step_seconds"] == 3600
    assert full["initialization"]["steps"] == 45
    _, prior_state = core(library, configuration, daily_dataset["precip_mm"][:45], daily_dataset["pet_mm"][:45])
    assert full["initial_catchment_state"] == prior_state
    converted = configuration["initial_parameters"][:]
    daily_release = converted[9] + converted[10]
    release = -math.expm1(math.log1p(-daily_release) / 24)
    converted[9:11] = [release * value / daily_release for value in converted[9:11]]
    converted[11:14] = [value ** (1 / 24) for value in converted[11:14]]
    independent_config = dict(configuration, initial_state=prior_state)
    expected, expected_state = core(library, independent_config, hourly["dataset"]["precip_mm"], hourly["dataset"]["pet_mm"], converted)
    assert all(math.isclose(actual, reference * 24, abs_tol=1e-10) for actual, reference in zip(full["series"]["inflow_cms"], expected))
    with open(full["water_level"]) as stream:
        rows = list(csv.DictReader(stream))
    storage = full["water_balance"]["initial_storage_m3"]
    for row, flow in zip(rows, full["series"]["inflow_cms"]):
        assert abs(float(row["storage_m3"]) - storage - flow * 3600) < 1e-6
        storage = float(row["storage_m3"])
    partial_series = []
    for begin, end in [(0, 17), (17, 48)]:
        part = copy.deepcopy(hourly)
        part["dataset"] = {field: values[begin:end] for field, values in hourly["dataset"].items()}
        if begin:
            part.pop("initialization")
            part["state_id"] = partial["state_id"]
            part["reservoir"].pop("initial_water_level_m")
        partial = call(port, "/simulations", part)
        check_series(partial)
        partial_series.extend(partial["series"]["inflow_cms"])
    assert partial_series == full["series"]["inflow_cms"]
    state = json.loads((root / "outputs/states" / (partial["state_id"] + ".json")).read_text())
    assert all(math.isclose(actual, reference, abs_tol=1e-10) for actual, reference in zip(state["catchment_state"], expected_state))
    assert abs(state["reservoir_water_level_m"] - full["series"]["water_level_m"][-1]) < 1e-10
    path = root / "hourly_forcing.csv"
    with path.open("w", newline="") as stream:
        csv.writer(stream).writerows([["time", "precip_mm", "pet_mm", "outflow_cms"]] +
                                    [[stamps[index], hourly["dataset"]["precip_mm"][index], 0.1, 0.0] for index in range(48)])
    local = copy.deepcopy(hourly)
    local["dataset"] = {field: str(path) for field in ["precip_mm", "pet_mm", "outflow_cms"]}
    assert call(port, "/simulations", local)["series"] == full["series"]
    for mutation, code in [("axis", "TIME_AXIS_MISMATCH"), ("pet", "PET_REQUIRED"),
                           ("policy", "HOURLY_ASSUMPTIONS_REQUIRED"), ("outflow", "OUTFLOW_REQUIRED")]:
        invalid = copy.deepcopy(hourly)
        if mutation == "axis": invalid["dataset"]["time"][1] = invalid["dataset"]["time"][0]
        if mutation == "pet": invalid["dataset"]["pet_mm"][0] = None
        if mutation == "policy": invalid["hourly_adaptation"]["acknowledge_exploratory"] = False
        if mutation == "outflow": invalid["dataset"].pop("outflow_cms")
        assert call(port, "/simulations", invalid, expected=422)["error"]["code"] == code
    shifted = copy.deepcopy(hourly)
    for dataset in [shifted["dataset"], shifted["initialization"]["dataset"]]:
        dataset["time"] = [(datetime.fromisoformat(value) + timedelta(hours=1)).isoformat() for value in dataset["time"]]
    assert call(port, "/simulations", shifted, expected=422)["error"]["code"] == "INITIALIZATION_CALENDAR_MISMATCH"


def main():
    executable = pathlib.Path(sys.argv[1]).resolve()
    source = pathlib.Path(sys.argv[2]).resolve()
    library = ctypes.CDLL(str(executable.parent / "libhydro_core.so"))
    configuration = json.loads((source / "config/service_example.json").read_text())
    configuration["forcing_table"]["time_column"] = "datetime"
    configuration["forcing_table"]["value_columns"].update(precip_mm="precip", temp_c="temp")
    configuration["calibration"].update(population_size=12, max_evaluations=120)
    with tempfile.TemporaryDirectory(prefix="hydro-api-", dir=source.parent) as temporary:
        root = pathlib.Path(temporary)
        curve = root / configuration["reservoir"]["curve_path"]
        curve.parent.mkdir(parents=True)
        shutil.copyfile(source / configuration["reservoir"]["curve_path"], curve)
        (root / "config.json").write_text(json.dumps(configuration))
        port, table_port = free_port(), free_port()
        hits = {}
        class Handler(http.server.SimpleHTTPRequestHandler):
            def do_GET(self):
                hits[self.path] = hits.get(self.path, 0) + 1
                super().do_GET()
            def log_message(self, *_):
                pass
        tables = http.server.ThreadingHTTPServer(("127.0.0.1", table_port), functools.partial(Handler, directory=str(root)))
        thread = threading.Thread(target=tables.serve_forever, daemon=True)
        thread.start()
        log = open(root / "server.log", "w+")
        process = subprocess.Popen([str(executable), "--serve", "--data-root", str(root),
                                    "--config", "config.json", "--port", str(port)], stdout=log, stderr=log)
        try:
            for attempt in range(100):
                if process.poll() is not None:
                    log.seek(0)
                    raise AssertionError(log.read())
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=0.1):
                        break
                except OSError:
                    time.sleep(0.05)
            dates = [(datetime(2020, 1, 1, tzinfo=timezone(timedelta(hours=8))) + timedelta(days=index)).isoformat() for index in range(60)]
            rain = [0.0, 5.0, 34.0, 0.0, 9.0, 62.0, 0.0, 0.0, 4.0, 15.0] * 6
            pet = [2.0] * 60
            observed, _ = core(library, configuration, rain, pet)
            request = {"time-step": "d", "warmup": True, "warmup-time": 5,
                       "train-start-time": dates[5], "train-end-time": dates[30],
                       "val-start-time": dates[33], "val-end-time": dates[45],
                       "dataset": {"time": dates, "precip_mm": rain, "pet_mm": pet,
                                   "inflow_cms": observed, "outflow_cms": [0.0] * 60},
                       "save_model": {"id": "api_daily_reference"},
                       "reservoir": {"initial_water_level_m": 105.0, "release_mode": "provided"}}
            response = call(port, "/train-val", request, key="first")
            check_series(response)
            assert len(response["series"]["time"]) == 40
            assert response["status"] == "trained_unvalidated" and response["validation_executed"]
            assert response["metrics"]["train"]["NSE"] == 1.0
            model = json.loads(pathlib.Path(response["model_path"]).read_text())
            assert model["parameters"] == configuration["initial_parameters"]
            assert call(port, "/train-val", request, key="first") == response
            call(port, "/train-val", request, expected=409)
            changed = copy.deepcopy(request)
            changed["save_model"]["id"] = "key_conflict"
            call(port, "/train-val", changed, expected=409, key="first")
            changed = copy.deepcopy(request)
            changed["save_model"]["id"] = "different_validation"
            changed["dataset"]["inflow_cms"][33:45] = [value + 4.0 for value in observed[33:45]]
            second = call(port, "/train-val", changed)
            second_model = json.loads(pathlib.Path(second["model_path"]).read_text())
            assert second_model["parameters"] == model["parameters"]
            assert second_model["optimizer"]["best_cost"] == model["optimizer"]["best_cost"]
            assert second["metrics"]["val"]["NSE"] != response["metrics"]["val"]["NSE"]
            alternative_parameters = configuration["initial_parameters"][:]
            alternative_parameters[0], alternative_parameters[1], alternative_parameters[11] = 1.25, 0.55, 0.5
            alternative_target, _ = core(library, configuration, rain, pet, alternative_parameters)
            candidate_test = copy.deepcopy(request)
            candidate_test["save_model"]["id"] = "different_candidate"
            candidate_test["dataset"]["inflow_cms"] = alternative_target
            candidate_response = call(port, "/train-val", candidate_test)
            candidate_model = json.loads(pathlib.Path(candidate_response["model_path"]).read_text())
            predicted, _ = core(library, configuration, rain, pet, candidate_model["parameters"])
            target_window = alternative_target[5:30]
            target_mean = sum(target_window) / len(target_window)
            independent_cost = sum((actual - fitted) ** 2 for actual, fitted in zip(target_window, predicted[5:30])) / sum((actual - target_mean) ** 2 for actual in target_window)
            assert math.isclose(independent_cost, candidate_model["optimizer"]["best_cost"], rel_tol=1e-12, abs_tol=1e-12)
            simulation = {"model_id": response["model_id"], "state_id": response["state_id"],
                          "dataset": {"time": dates[45:50], "precip_mm": rain[45:50],
                                      "pet_mm": pet[45:50], "outflow_cms": [0.0] * 5},
                          "save_path": {"inflow": None, "water_level": None}}
            simulated = call(port, "/simulations", simulation)
            check_series(simulated)
            assert pathlib.Path(simulated["inflow"]).exists() and pathlib.Path(simulated["water_level"]).exists()
            assert simulated["water_balance"]["design_flood_level_m"] == configuration["reservoir"]["design_flood_level_m"]
            with open(simulated["inflow"]) as stream:
                flows = [float(row["inflow_cms"]) for row in csv.DictReader(stream)]
            assert flows == observed[45:50]
            assert simulated["water_balance"]["maximum_balance_residual_m3"] <= 1e-3
            for index, end_index in [(45, 47), (47, 50)]:
                part = copy.deepcopy(simulation)
                part["dataset"] = {key: value[index - 45:end_index - 45] for key, value in simulation["dataset"].items()}
                if index == 47:
                    part["state_id"] = partial["state_id"]
                partial = call(port, "/simulations", part)
            full_state = json.loads((root / "outputs/states" / (simulated["state_id"] + ".json")).read_text())
            part_state = json.loads((root / "outputs/states" / (partial["state_id"] + ".json")).read_text())
            assert full_state["catchment_state"] == part_state["catchment_state"]
            assert abs(full_state["reservoir_water_level_m"] - part_state["reservoir_water_level_m"]) <= 1e-10
            hourly_api_gate(port, root, library, response["model_id"], request["dataset"], configuration)
            native_hourly_gate(call, check_series, core, port, root, library, response["model_id"], request["dataset"], configuration)
            cases = []
            wrong = copy.deepcopy(simulation); wrong["start-time"] = dates[46]; cases.append((wrong, 409, "STATE_TIME_MISMATCH"))
            wrong = copy.deepcopy(simulation); del wrong["dataset"]["outflow_cms"]; cases.append((wrong, 422, "OUTFLOW_REQUIRED"))
            wrong = copy.deepcopy(simulation); wrong["dataset"]["outflow_cms"] = [1e6] * 5; cases.append((wrong, 422, "STORAGE_OUT_OF_RANGE"))
            wrong = copy.deepcopy(simulation); wrong["save_path"]["inflow"] = "../escape.csv"; cases.append((wrong, 422, "PATH_OUTSIDE_ROOT"))
            wrong = copy.deepcopy(simulation); wrong["dataset"]["precip_mm"].pop(); cases.append((wrong, 422, "TIME_AXIS_MISMATCH"))
            wrong = copy.deepcopy(simulation); wrong["dataset"]["time"][0] = "2020-02-30T00:00:00Z"; cases.append((wrong, 422, "INVALID_TIME"))
            wrong = copy.deepcopy(simulation); wrong["dataset"]["pet_mm"][0] = None; cases.append((wrong, 422, "MISSING_DRIVER"))
            wrong = copy.deepcopy(simulation); wrong.pop("state_id"); cases.append((wrong, 422, "INITIAL_STATE_REQUIRED"))
            for payload, status, code in cases:
                failed = call(port, "/simulations", payload, expected=status)
                assert failed["error"]["code"] == code, failed
            wrong = copy.deepcopy(request); wrong["time-step"] = "h"
            assert call(port, "/train-val", wrong, expected=422)["error"]["code"] == "WARMUP_CONFLICT"
            wrong = copy.deepcopy(request); wrong["warmup"] = False
            assert call(port, "/train-val", wrong, expected=422)["error"]["code"] == "WARMUP_CONFLICT"
            call(port, "/train-val", b"{bad", expected=400, raw=True)
            no_val = copy.deepcopy(request)
            for field in ["val-start-time", "val-end-time", "reservoir"]:
                no_val.pop(field)
            no_val["save_model"]["id"] = "without_validation"
            no_val_response = call(port, "/train-val", no_val)
            check_series(no_val_response)
            assert no_val_response["metrics"]["val"] is None and no_val_response["reservoir_validation"] == "not_run"
            tuned = copy.deepcopy(no_val)
            tuned["save_model"]["id"] = "fine_tuned"
            tuned["base_model_id"] = no_val_response["model_id"]
            tuned["tune_parameters"] = ["K"]
            tuned_response = call(port, "/train-val", tuned)
            tuned_model = json.loads(pathlib.Path(tuned_response["model_path"]).read_text())
            assert tuned_model["parameters"][1:] == model["parameters"][1:]
            base_path = pathlib.Path(no_val_response["model_path"])
            original_package = base_path.read_bytes()
            corrupted = json.loads(original_package)
            corrupted["parameters"][0] += 0.01
            base_path.write_text(json.dumps(corrupted))
            corrupt_test = copy.deepcopy(tuned)
            corrupt_test["save_model"]["id"] = "corrupt_base"
            assert call(port, "/train-val", corrupt_test, expected=409)["error"]["code"] == "MODEL_HASH_MISMATCH"
            base_path.write_bytes(original_package)
            rows = [["time", "precip_mm", "pet_mm", "outflow_cms"]] + [[dates[index], rain[index], pet[index], 0.0] for index in range(45, 50)]
            with open(root / "forcing.csv", "w", newline="") as stream:
                csv.writer(stream).writerows(rows)
            xlsx(root / "forcing.xlsx", rows)
            xlsx(root / "formula.xlsx", rows, formula=True)
            for filename in ["forcing.csv", "forcing.xlsx"]:
                url = f"http://127.0.0.1:{table_port}/{filename}"
                url_request = copy.deepcopy(simulation)
                url_request["dataset"] = {key: url for key in ["precip_mm", "pet_mm", "outflow_cms"]}
                url_result = call(port, "/simulations", url_request)
                check_series(url_result)
                assert url_result["series"] == simulated["series"]
                assert hits["/" + filename] == 1
                assert url_result["sources"][0]["sha256"] == hashlib.sha256((root / filename).read_bytes()).hexdigest()
                assert pathlib.Path(url_result["inflow"]).read_bytes() == pathlib.Path(simulated["inflow"]).read_bytes()
                archive_directory = root / "outputs/runs" / url_result["run_id"]
                archived = archive_directory / "downloaded_inputs" / (url_result["sources"][0]["sha256"] + ".bin")
                assert archived.read_bytes() == (root / filename).read_bytes()
                snapshot = json.loads((archive_directory / "normalized_dataset.json").read_text())
                assert snapshot["precip_mm"] == rain[45:50]
            locations = ["forcing.csv", str(root / "forcing.csv"), "forcing.xlsx"]
            if str(root).startswith("/mnt/"):
                drive = root.parts[2]
                locations.append(drive.upper() + ":\\" + str(root / "forcing.csv")[7:].replace("/", "\\"))
            for location in locations:
                path_request = copy.deepcopy(simulation)
                path_request["dataset"] = {key: location for key in ["precip_mm", "pet_mm", "outflow_cms"]}
                path_result = call(port, "/simulations", path_request)
                check_series(path_result)
                assert path_result["series"] == simulated["series"]
                local_sources = [item for item in path_result["sources"] if item["kind"] == "local_table"]
                assert len(local_sources) == 1
                archive_path = root / "outputs/runs" / path_result["run_id"] / "downloaded_inputs" / (local_sources[0]["sha256"] + ".bin")
                assert archive_path.read_bytes() == pathlib.Path(local_sources[0]["path"]).read_bytes()
            raw_precip = root / "两列降雨.csv"
            with raw_precip.open("w", encoding="utf-8-sig", newline="") as stream:
                csv.writer(stream).writerows([["datetime", "precip"]] + [[dates[index][:10], rain[index]] for index in range(45, 50)])
            mixed = copy.deepcopy(simulation)
            mixed["dataset"]["precip_mm"] = str(raw_precip)
            mixed_response = call(port, "/simulations", mixed)
            assert mixed_response["series"] == simulated["series"]
            check_series(mixed_response)
            train_rows = [["time", "precip_mm", "pet_mm", "inflow_cms"]] + [[dates[index], rain[index], pet[index], observed[index]] for index in range(60)]
            with (root / "training.csv").open("w", newline="") as stream:
                csv.writer(stream).writerows(train_rows)
            path_train = copy.deepcopy(no_val)
            path_train["save_model"]["id"] = "local_path_training"
            path_train["dataset"] = {field: "training.csv" for field in ["precip_mm", "pet_mm", "inflow_cms"]}
            trained_path = call(port, "/train-val", path_train)
            assert trained_path["metrics"] == no_val_response["metrics"]
            assert trained_path["series"] == no_val_response["series"]
            assert trained_path["professional_acceptance"] == "pending"
            check_series(trained_path)
            large_path = root / "large.csv"
            with large_path.open("wb") as stream:
                stream.truncate(32 * 1024 * 1024 + 1)
            (root / "outside_link.csv").symlink_to(curve.parent.parent.parent.parent.parent)
            path_cases = [("missing.csv", 404, "INPUT_NOT_FOUND"), ("examples", 422, "INVALID_INPUT_FILE"),
                          ("../escape.csv", 422, "PATH_OUTSIDE_ROOT"), ("large.csv", 422, "TABLE_TOO_LARGE"),
                          ("outside_link.csv", 422, "PATH_OUTSIDE_ROOT"), ("file:///tmp/data.csv", 422, "INVALID_PATH")]
            for location, status, code in path_cases:
                bad_path = copy.deepcopy(simulation)
                bad_path["dataset"]["precip_mm"] = location
                assert call(port, "/simulations", bad_path, expected=status)["error"]["code"] == code
            acceptance_directory = root / "outputs/acceptance"
            acceptance_directory.mkdir()
            registry = json.loads((root / "outputs/model_registry" / (response["model_id"] + ".json")).read_text())
            acceptance_path = acceptance_directory / (response["model_id"] + ".json")
            acceptance = {"model_id": response["model_id"], "model_sha256": registry["model_sha256"],
                          "professional_acceptance": "passed", "basis": "owner_confirmation",
                          "scope": "synthetic test fixture for acceptance binding, not real professional approval", "warnings": []}
            acceptance_path.write_text(json.dumps(acceptance))
            accepted_sim = call(port, "/simulations", simulation)
            assert accepted_sim["professional_acceptance"] == "passed"
            acceptance["model_sha256"] = "0" * 64
            acceptance_path.write_text(json.dumps(acceptance))
            assert call(port, "/simulations", simulation, expected=409)["error"]["code"] == "ACCEPTANCE_MODEL_MISMATCH"
            acceptance_path.unlink()
            for filename in ["formula.xlsx"]:
                formula = copy.deepcopy(simulation)
                formula["dataset"] = {key: f"http://127.0.0.1:{table_port}/{filename}" for key in ["precip_mm", "pet_mm", "outflow_cms"]}
                assert call(port, "/simulations", formula, expected=422)["error"]["code"] == "FORMULA_NOT_ALLOWED"
            temperature = copy.deepcopy(no_val)
            temperature["save_model"]["id"] = "temperature_path"
            temperature["dataset"].pop("pet_mm")
            temperature["dataset"]["temp_c"] = [12.0] * 60
            temperature_response = call(port, "/train-val", temperature)
            assert temperature_response["pet_source"] == "oudin_fao_daily_adaptation"
            fallback = copy.deepcopy(temperature)
            fallback["save_model"]["id"] = "whole_column_fallback"
            fallback["dataset"]["pet_mm"] = [None] + pet[1:]
            fallback_response = call(port, "/train-val", fallback)
            assert fallback_response["pet_source"] == "oudin_fao_daily_adaptation"
            assert fallback_response["metrics"] == temperature_response["metrics"]
            preferred = copy.deepcopy(no_val)
            preferred["save_model"]["id"] = "pet_preferred"
            preferred["dataset"]["temp_c"] = [None] * 60
            preferred_response = call(port, "/train-val", preferred)
            assert preferred_response["pet_source"] == "provided_pet"
            assert preferred_response["metrics"] == no_val_response["metrics"]
            temperature_sim = {"model_id": temperature_response["model_id"], "state_id": temperature_response["state_id"],
                               "dataset": {"time": dates[30:35], "precip_mm": rain[30:35], "temp_c": [12.0] * 5, "outflow_cms": [0.0] * 5},
                               "reservoir": {"initial_water_level_m": 105.0}}
            local_result = call(port, "/simulations", temperature_sim)
            utc_sim = copy.deepcopy(temperature_sim)
            utc_sim["dataset"]["time"] = [datetime.fromisoformat(value).astimezone(timezone.utc).isoformat().replace("+00:00", "Z") for value in dates[30:35]]
            utc_result = call(port, "/simulations", utc_sim)
            assert pathlib.Path(local_result["inflow"]).read_bytes() == pathlib.Path(utc_result["inflow"]).read_bytes()
            missing_rows = [["time", "precip_mm", "pet_mm", "inflow_cms"]] + [[dates[index], rain[index], pet[index], None if index < 5 else observed[index]] for index in range(60)]
            xlsx(root / "missing_observations.xlsx", missing_rows)
            missing_observations = copy.deepcopy(no_val)
            missing_observations["save_model"]["id"] = "xlsx_missing_warmup_observations"
            missing_observations["dataset"] = {key: f"http://127.0.0.1:{table_port}/missing_observations.xlsx" for key in ["precip_mm", "pet_mm", "inflow_cms"]}
            missing_response = call(port, "/train-val", missing_observations)
            assert missing_response["metrics"] == no_val_response["metrics"]
            incompatible = copy.deepcopy(simulation)
            incompatible["dataset"].pop("pet_mm")
            incompatible["dataset"]["temp_c"] = [12.0] * 5
            assert call(port, "/simulations", incompatible, expected=422)["error"]["code"] == "INPUT_SOURCE_INCOMPATIBLE"
            invalid_configurations = []
            for field, value in [("area_km2", 0), ("latitude_deg", 56), ("latent_heat_mj_kg", -1),
                                 ("calendar_utc_offset_minutes", 900), ("time-step", "h"), ("time_step_seconds", 3600),
                                 ("state_names", ["wrong"] * 8), ("pet_method", "unknown")]:
                invalid = copy.deepcopy(configuration)
                invalid[field] = value
                invalid_configurations.append(invalid)
            invalid = copy.deepcopy(configuration)
            invalid["calibration"]["seed"] = 0
            invalid_configurations.append(invalid)
            invalid = copy.deepcopy(configuration)
            invalid["forcing_table"]["date_only_timezone"] = "+07:00"
            invalid_configurations.append(invalid)
            invalid_curve = root / "invalid_curve.csv"
            invalid_curve.write_text("water_level_m,storage_m3,area_m2\n100,100m3,10\n110,1000,100\n")
            invalid = copy.deepcopy(configuration)
            invalid["reservoir"]["curve_path"] = str(invalid_curve)
            invalid_configurations.append(invalid)
            for index, invalid in enumerate(invalid_configurations):
                invalid_path = root / f"invalid_config_{index}.json"
                invalid_path.write_text(json.dumps(invalid))
                failed_start = subprocess.run([str(executable), "--serve", "--data-root", str(root), "--config", str(invalid_path), "--port", str(free_port())], capture_output=True, text=True, timeout=5)
                assert failed_start.returncode == 2, failed_start
            doubled = copy.deepcopy(configuration)
            doubled["basin_id"] = "basin_alternative"
            doubled["area_km2"] *= 2
            doubled["calendar_utc_offset_minutes"] = 840
            doubled["forcing_table"]["date_only_timezone"] = "+14:00"
            doubled["forcing_table"]["time_column"] = "date_of_other_basin"
            doubled["forcing_table"]["value_columns"]["temp_c"] = "other_basin_temperature"
            doubled["lower"] = doubled["upper"] = doubled["initial_parameters"][:]
            doubled["calibration"].update(population_size=4, max_evaluations=4)
            doubled_path = root / "alternative_basin.json"
            doubled_path.write_text(json.dumps(doubled))
            doubled_port = free_port()
            other_service = subprocess.Popen([str(executable), "--serve", "--data-root", str(root), "--config", str(doubled_path), "--port", str(doubled_port)], stdout=log, stderr=log)
            try:
                for attempt in range(100):
                    try:
                        with socket.create_connection(("127.0.0.1", doubled_port), timeout=0.1):
                            break
                    except OSError:
                        time.sleep(0.05)
                other_train = copy.deepcopy(no_val)
                other_train["save_model"]["id"] = "alternative_basin"
                other_response = call(doubled_port, "/train-val", other_train)
                other_model = json.loads(pathlib.Path(other_response["model_path"]).read_text())
                assert other_model["configuration"]["basin_id"] == "basin_alternative"
                assert other_model["configuration"]["area_km2"] == 2 * model["configuration"]["area_km2"]
                assert other_response["series"]["inflow_cms"] == [2 * value for value in no_val_response["series"]["inflow_cms"]]
                assert call(doubled_port, "/simulations", simulation)["series"] == simulated["series"]
                full_temperature = root / "frozen_temperature_layout.csv"
                with full_temperature.open("w", newline="") as stream:
                    csv.writer(stream).writerows([["datetime", "temp"]] + [[label[:10], 12.0] for label in dates])
                short_temperature = root / "frozen_temperature_window.csv"
                with short_temperature.open("w", newline="") as stream:
                    csv.writer(stream).writerows([["datetime", "temp"]] + [[label[:10], 12.0] for label in dates[30:35]])
                frozen_mapping_sim = copy.deepcopy(temperature_sim)
                frozen_mapping_sim["dataset"]["temp_c"] = str(short_temperature)
                assert call(doubled_port, "/simulations", frozen_mapping_sim)["series"] == local_result["series"]
                frozen_mapping_train = copy.deepcopy(temperature)
                frozen_mapping_train["base_model_id"] = temperature_response["model_id"]
                frozen_mapping_train["save_model"]["id"] = "frozen_mapping_fine_tune"
                frozen_mapping_train["tune_parameters"] = ["K"]
                frozen_mapping_train["dataset"]["temp_c"] = str(full_temperature)
                frozen_response = call(doubled_port, "/train-val", frozen_mapping_train)
                frozen_model = json.loads(pathlib.Path(frozen_response["model_path"]).read_text())
                assert frozen_model["configuration"]["calendar_utc_offset_minutes"] == 480
                assert frozen_model["configuration"]["forcing_table"] == configuration["forcing_table"]
            finally:
                other_service.terminate()
                other_service.wait(timeout=10)
            print("HTTP API gate passed: native daily/hourly paths, local/URL CSV/XLSX, two-column mapping, response/CSV equality, independent warmup/validation, tuning/state continuity, acceptance binding, configuration rejection and basin isolation. Synthetic targets verify control behavior only.")
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            tables.shutdown()
            log.close()


if __name__ == "__main__":
    main()
