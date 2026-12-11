import csv
import json
import math
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_api import call, check_series, free_port


def main():
    executable = Path(sys.argv[1]).resolve()
    source = Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory(prefix="xaj-public-examples-") as temporary:
        root = Path(temporary)
        shutil.copytree(source / "examples/data", root / "examples/data")
        shutil.copytree(source / "config", root / "config")
        port = free_port()
        with (root / "server.log").open("w+") as log:
            process = subprocess.Popen(
                [str(executable), "--serve", "--data-root", str(root),
                 "--config", "config/service_example.json", "--port", str(port)],
                stdout=log, stderr=log,
            )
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
                cases = [
                    ("train-val.daily.json", "/train-val"),
                    ("simulations.daily.json", "/simulations"),
                    ("train-val.daily.arrays.json", "/train-val"),
                    ("train-val.hourly.json", "/train-val"),
                    ("simulations.hourly.json", "/simulations"),
                    ("simulations.manual.json", "/simulations"),
                    ("simulations.rule.json", "/simulations"),
                ]
                responses = {}
                for filename, route in cases:
                    payload = json.loads((source / "examples/requests" / filename).read_text(encoding="utf-8"))
                    result = call(port, route, payload)
                    check_series(result)
                    assert result["professional_acceptance"] == "pending"
                    assert all(math.isfinite(value) and value >= 0 for value in result["series"]["inflow_cms"])
                    assert result["series"]["time"]
                    if route == "/train-val":
                        assert result["validation_executed"] is True
                    else:
                        repeated = call(port, route, payload)
                        assert result["series"] == repeated["series"]
                        assert result["inflow"] != repeated["inflow"]
                        assert result["water_balance"]["maximum_balance_residual_m3"] <= 1e-3
                        if "dispatch" in payload:
                            assert result["release_mode"] == "dispatch"
                            assert result["dispatch_validation"] == "limited_numerical_validation"
                            with open(result["outflow"], newline="", encoding="utf-8") as stream:
                                outflow_rows = list(csv.DictReader(stream))
                            with open(result["dispatch"], newline="", encoding="utf-8") as stream:
                                dispatch_rows = list(csv.DictReader(stream))
                            assert result["series"]["outflow_cms"] == [float(row["outflow_cms"]) for row in outflow_rows]
                            assert result["series"]["outflow_cms"] == [float(row["actual_outflow_cms"]) for row in dispatch_rows]
                            for gate_id, openings in result["series"]["gate_opening_m"].items():
                                assert openings == [float(row[gate_id + "_opening_m"]) for row in dispatch_rows]
                            assert result["series"]["inflow_cms"] == responses["simulations.hourly.json"]["series"]["inflow_cms"]
                    responses[filename] = result
                assert responses["train-val.daily.json"]["series"] == responses["train-val.daily.arrays.json"]["series"]
                assert responses["train-val.hourly.json"]["model_variant"] == "xaj_hourly_native_multievent_v1"
                assert responses["simulations.hourly.json"]["time-step"] == "h"
                print("All seven published JSON requests passed through HTTP: daily path/array parity, daily/hourly train-validation, provided/manual/rule simulation, four CSV/response equality and deterministic replay. Synthetic API coverage only.")
            finally:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    main()
