# HTTP API Reference

The service accepts JSON over two synchronous routes: `POST /train-val` and `POST /simulations`. Use `Content-Type: application/json`. Parameters and requests here describe existing implementation behavior; they do not constitute a validated hydrological configuration.

## Shared data contract

Every forcing/observation variable is either an equal-length numeric array, a local CSV/XLSX/XLS path under `data_root`, or an HTTP(S) table URL. Arrays require `dataset.time`. Standard tables use `time` plus the variable's exact name, for example `time,inflow_cms`; configured aliases can support `datetime,inflow` without rewriting source data. Different variables can reference one multi-column file or separate two-column files. Local paths are server paths, not remote client paths. First Excel sheet/row are used; formula cells and guessed Excel serial dates are rejected.

- Date/time: ISO 8601 with seconds and explicit timezone. A date-only table is accepted only if the selected `forcing_table` explicitly declares `date_only_calendar: calendar_day` and its timezone. No automatic daylight-saving handling or hydrological-day inference.
- Time axis: strictly increasing fixed `86400` (`d`) or `3600` (`h`) seconds, identical time keys and coverage for all supplied variables, 1–20000 rows per dataset. No implicit sorting, filling or row-number joining.
- Time windows: `[start,end)`; input timestamp is the step start. Responses use UTC `time/time_end`. `water_level_m` is a step-end level; the initial level is not inserted as an extra series element.
- Units: `precip_mm` and `pet_mm` accumulated mm per step; `temp_c` °C; `inflow_cms/outflow_cms` time-step mean m³/s; water level m; area km²; reservoir storage m³.
- PET: complete `pet_mm` takes precedence. Daily data can fall back to a complete temperature column if the basin config permits. There is no per-record mixing. Hourly datasets always need complete hourly `pet_mm`; daily Oudin must not be evaluated per hour. Daily simulation must retain the package's PET source.
- Request body limit: 16 MiB; local input-table limit: 32 MiB. The development service has one computation slot and returns `503 SERVICE_BUSY` while it is occupied.

`Idempotency-Key` can avoid duplicate requests during one server process. Reusing the key for different content returns 409. This is a process-memory cache, not persistent cross-restart idempotency.

## POST /train-val — daily

Full runnable synthetic request: [`../examples/requests/train-val.daily.json`](../examples/requests/train-val.daily.json). Array version: [`../examples/requests/train-val.daily.arrays.json`](../examples/requests/train-val.daily.arrays.json).

```json
{
  "time-step": "d",
  "warmup": true,
  "warmup-time": 2,
  "train-start-time": "2020-01-03T00:00:00+08:00",
  "train-end-time": "2020-02-10T00:00:00+08:00",
  "val-start-time": "2020-02-10T00:00:00+08:00",
  "val-end-time": "2020-02-20T00:00:00+08:00",
  "dataset": {
    "precip_mm": "examples/data/daily_synthetic.csv",
    "pet_mm": "examples/data/daily_synthetic.csv",
    "inflow_cms": "examples/data/daily_synthetic.csv"
  },
  "save_model": {"id": "xaj_daily_demo_v1"}
}
```

`warmup` is required. With `false`, omit all warmup time fields. With `true`, supply `warmup-time` (1–20000 daily steps) or `warmup-start-time`; if both appear, they must agree. Optional `warmup-end-time` must equal the training start. The synthetic example's two-day warmup only exercises the API; real basins require justified initialization and warmup lengths.

The validation start/end pair is optional and must follow the training window without overlap. Both evaluation periods need at least two complete nonnegative flow targets; the training target must have nonzero variance. Drivers must also cover warmup and any gap before validation. Only training observations enter the objective `1 - NSE`. The best parameters are then rerun continuously through the validation end.

`save_model.id` is required and must be unique, with ASCII letters/digits/underscore/hyphen, at most 64 characters. Optional `save_model.path` must be under `data_root`; default `outputs/models/{model_id}`. Recalibration uses a new ID. To fine-tune, add `base_model_id` and optional nonempty `tune_parameters` (parameter names to free); other parameters are frozen to the base package. Bounds and optimizer settings come from the model/basin config, not a separate request-side calibration file.

Daily training optionally performs reservoir replay if `reservoir` is present. Then `dataset.outflow_cms` and `reservoir.initial_water_level_m` at the training start are required; `release_mode` must be `provided`. Without it, training returns `water_level: null` and `reservoir_validation: not_run`. Observed `water_level_m` is not automatically a water-level accuracy calibration target.

Training responses contain `model_id`, `model_path`, `metrics.train/val`, `optimizer`, `state_id/state_time`, CSV `inflow` and optional `water_level`, plus `series`. Newly fitted models report `trained_unvalidated` and `professional_acceptance: pending` even when validation metrics were computed. The API does not equate HTTP 200 or a high NSE with professional acceptance.

## POST /train-val — native hourly multi-event

Full request: [`../examples/requests/train-val.hourly.json`](../examples/requests/train-val.hourly.json). This branch uses `time-step: h` and an `events` array instead of one continuous top-level dataset:

```json
{
  "time-step": "h",
  "warmup": true,
  "warmup-time": 48,
  "base_model_id": "xaj_daily_demo_v1",
  "tune_parameters": ["CS"],
  "train-start-time": "2020-01-11T00:00:00+08:00",
  "train-end-time": "2020-02-10T00:00:00+08:00",
  "val-start-time": "2020-02-10T00:00:00+08:00",
  "val-end-time": "2020-02-12T00:00:00+08:00",
  "input_policy": {
    "forcing_interval": "start",
    "pet_policy": "provided_synthetic_hourly",
    "daily_start_hour_local": 0,
    "utc_offset_minutes": 480,
    "basis": "synthetic API example only"
  },
  "reservoir": {
    "other_net_volume_m3_per_step": 0,
    "other_net_basis": "explicit synthetic zero exchange"
  },
  "events": [
    {
      "id": "event_train",
      "role": "train",
      "dataset": {
        "precip_mm": "examples/data/event_train_hourly.csv",
        "pet_mm": "examples/data/event_train_hourly.csv",
        "inflow_cms": "examples/data/event_train_hourly.csv"
      },
      "initialization": {
        "dataset": {
          "precip_mm": "examples/data/event_train_daily_init.csv",
          "pet_mm": "examples/data/event_train_daily_init.csv"
        }
      }
    },
    {
      "id": "event_val",
      "role": "val",
      "dataset": {
        "precip_mm": "examples/data/event_val_hourly.csv",
        "pet_mm": "examples/data/event_val_hourly.csv",
        "inflow_cms": "examples/data/event_val_hourly.csv"
      },
      "initialization": {
        "dataset": {
          "precip_mm": "examples/data/event_val_daily_init.csv",
          "pet_mm": "examples/data/event_val_daily_init.csv"
        }
      }
    }
  ],
  "save_model": {"id": "xaj_hourly_demo_v1"}
}
```

Requires an existing compatible daily prior or native hourly base model and `hourly_calibration` settings in the selected config. `warmup` must be true; `warmup-time` is 24–480000 hours and divisible by 24. Omit `warmup-start-time/end-time`: each event has independent daily initialization, exactly `warmup-time / 24` daily rows ending at its first hourly forcing timestamp. The input policy declares the daily phase and UTC offset and is frozen in the package. When fine-tuning a native hourly package, retain the same policy and daily initialization PET source.

There may be 1–100 distinct, nonoverlapping events; each `id` is unique and each role is `train` or `val`, matching the declared time windows. Targets are either hourly `dataset.inflow_cms` or an `observation_intervals` CSV with exact header `time,time_end,inflow_cms`; interval boundaries must align with the hourly grid. Interval means are scored over their original duration, not copied into invented hourly observations. Only training events enter the objective; events are equally weighted after within-event duration weighting. All targets here are synthetic examples, not storage-derived or independently observed discharge.

Hourly training saves a native-hourly model and per-event catchment states; no water-level replay is performed by this branch, so `water_level` and `series.water_level_m` are null. The explicit other-net-volume field is stored as m³ per hourly step for later reservoir simulation.

## POST /simulations

Full requests: [`daily`](../examples/requests/simulations.daily.json) and [`native hourly`](../examples/requests/simulations.hourly.json).

```json
{
  "model_id": "xaj_daily_demo_v1",
  "start-time": "2020-02-20T00:00:00+08:00",
  "end-time": "2020-03-01T00:00:00+08:00",
  "dataset": {
    "precip_mm": "examples/data/daily_synthetic.csv",
    "pet_mm": "examples/data/daily_synthetic.csv",
    "outflow_cms": "examples/data/daily_synthetic.csv"
  },
  "reservoir": {
    "initial_water_level_m": 100.0,
    "release_mode": "provided"
  },
  "save_path": {"inflow": null, "water_level": null}
}
```

`model_id` is required. `time-step` can be omitted and then is inherited from the package. `start-time/end-time` default to the forcing axis boundaries. Inflow is simulated; do not supply an observed inflow as a substitute. Without `dispatch`, simulations compute inflow and level from provided `outflow_cms` and an initial level or matching state. Version0.2.0 adds optional manual/rule dispatch, which computes outflow instead; do not combine the two sources. Full requests, reservoir ratings, gate allocation and state rules are in [dispatch.md](dispatch.md).

For daily packages without `state_id`, the input must include the saved warmup count before `start-time`; the model replays those drivers from the saved explicit initial catchment state. With a state, its model/hash/step/curve/time must match exactly. A saved training state cannot be assigned to an arbitrary date. If the state has no water level (e.g. flow-only training), the request must provide it.

Native hourly simulation uses the hourly package directly and does not need `hourly_adaptation`. Without a matching hourly `state_id`, provide `initialization.dataset` with exactly the package's daily warmup length and phase ending at the first hourly driver. Matching state and initialization are mutually exclusive. All hourly PET values must be supplied and initialization PET source must match training.

The legacy daily-parameter-to-hourly exploratory mode remains available using a daily `model_id` plus `time-step: h`. It requires explicit `hourly_adaptation` acknowledgement, forcing/PET policies and five basis strings, daily initialization and hourly other-net-water-volume metadata. It is a separate exploratory contract and is not native-hourly calibration or an accepted daily-to-hourly forecast conversion; see [model_notes.md](model_notes.md).

`save_path.inflow` and `.water_level` are optional. Defaults are `outputs/sim/{model_id}/inflow/` and `.../water_level/` (the legacy exploratory mode adds `hourly/`). The service generates `{run_id}.csv`; a non-CSV path is treated as a directory. Existing explicit output files are rejected rather than overwritten. All paths remain under `data_root`.

## Responses and errors

Simulation responses include CSV paths `inflow` and `water_level`, `series.time/time_end/inflow_cms/water_level_m`, `water_balance`, `state_id`, `warnings` and professional acceptance status. The numeric series is the same run as the CSV. Water-level results are conditional on supplied outflow and H–V data; the design-flood-level field is metadata, not a water-level clamp or automatic release trigger.

Errors use `{"error":{"code":"...","message":"...","field":"...","run_id":"..."}}`. Common statuses: 400 invalid JSON/field, 404 missing model/state/file, 409 existing model/output or incompatible state/hash, 415 format/media type, 422 time/forcing/PET/state/curve/boundary conflict, 503 computation busy. Unsuccessful writes can leave diagnostic/partial files; use a fresh model ID after inspecting a failed training run. There are no cross-process storage transactions or authentication/TLS features in this development service.
