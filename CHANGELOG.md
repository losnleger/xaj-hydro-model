# Changelog

## 0.2.0 — 2026-12-11

- Couple XAJ inflow with generic manual or parameterized rule-based reservoir dispatch through the existing `POST /simulations` endpoint.
- Add an independent Fortran dispatch module and C ABI: masked H-e-Q lookup, exact active-gate-group matching, implicit storage routing and mean-total-outflow target inversion. Original six hydrology numerical source files and their parameter/state layouts are unchanged.
- Support scalar, array or table gate-opening inputs; configurable geometry, datum, ratings, limits and first-match/default rule actions. No automatic summation of single-gate ratings, extrapolation or target clipping.
- Return outflow, storage, level, per-gate opening and matched rule/rating arrays alongside four CSV paths; archive effective configuration, sources and dispatch continuation state.
- Add two complete synthetic requests, native table-audit utility and numerical/HTTP/public-example regression tests; retain the existing provided-outflow branch.
- Allow the exact public v0.1.0 implementation's hydrology packages/native-hourly states only while original numerical/hourly source hashes remain unchanged; retain all package, time, input-policy and curve checks. Dispatch states use a separate schema and current implementation hash.

Validation is limited to numerical/interface regression; site-specific professional dispatch approval and native Windows execution remain pending. This is a source release, with no prebuilt Windows executable.

## 0.1.0 — 2026-12-11

Original standalone public XAJ baseline at `93594175fa52af9d54c49bc7d5b8fe29d86375eb`: daily/native-hourly calibration and validation, DE, model/state persistence, inflow and provided-outflow reservoir replay, five synthetic request examples, C ABI, C++ HTTP host and MIT license. Baseline Debug gate rerun before tagging: 7/7 passed.
