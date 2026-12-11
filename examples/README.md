# Examples

All data and basin/reservoir values in these examples are synthetic. Their purpose is to demonstrate the API and exercise control behavior. They provide no independent forecasting evidence or recommended basin parameters.

| File | Role |
| --- | --- |
| `../config/service_example.json` | Runnable synthetic startup configuration; 5 km² example basin and arbitrary reservoir datum. |
| `service_template.json` | New-basin template with required `null` fields; review the bounds, state, PET/calendar and reservoir data before saving a usable config. |
| `requests/train-val.daily.json` | Daily training/validation request. Run first to create `xaj_daily_demo_v1`. |
| `requests/simulations.daily.json` | Daily inflow/level simulation with explicit replay warmup and provided outflow. |
| `requests/train-val.daily.arrays.json` | The daily training request with arrays rather than CSV paths; uses a distinct model ID. |
| `requests/train-val.hourly.json` | Native hourly multi-event training/validation based on `xaj_daily_demo_v1`. |
| `requests/simulations.hourly.json` | Native hourly simulation after the hourly training request. |
| `requests/simulations.manual.json` | Coupled XAJ/manual gate-opening simulation after hourly training; complete inline synthetic reservoir. |
| `requests/simulations.rule.json` | Coupled XAJ/parameterized rule simulation after hourly training; complete inline synthetic reservoir. |
| `data/discharge_demo_*.csv`, `data/reservoir_demo_curve.csv` | Separate synthetic gate-rating and H-S-A fixtures for dispatch; not the provided-outflow example geometry. |
| `data/` | Synthetic daily/hourly forcing, generated target discharge and an arbitrary H–V–A curve. |
| `xaj_daily_example.json` | Uncalibrated low-level parameter/state layout example; not an HTTP request. |
| `calibration.json` | Optimizer reference; not automatically loaded or merged by the service. |
| `generate_examples.py` | Recreates the synthetic input CSVs and requests using the compiled numerical core. This is a development utility, not a runtime requirement. |

From the repository root, run the JSON requests in the order daily training → daily simulation → hourly training → hourly simulation. Both training endpoints reject an existing model ID; use a fresh ID (and update dependent request IDs) to repeat a training run. Simulations with default output paths can be repeated and produce a new run ID.

After hourly training, either dispatch request can be posted directly to `/simulations`; no private files or extra trial configuration are required. The synthetic rating uses Q=0.02·(H−80)·opening for one gate and twice that value for the declared equal-opening pair. The coefficient is an authored fixture (units m/s to yield m³/s), not a physical recommendation. Full fields and limits: [dispatch.md](../docs/dispatch.md). The generator recreates the original five hydrology requests/data; the two dispatch requests and authored rating CSVs are maintained separately.
