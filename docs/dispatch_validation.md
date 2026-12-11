# v0.2.0 Public Release Validation

Date: 2026-12-11. Task classification: `adapt` for standalone publication of the already implemented `hybridize/new design` dispatch engine. No hydrology equations, parameter semantics, calibration objective, seed or existing example target values were changed for this release. Product version is0.2.0; existing core ABI remains1 and the independent dispatch ABI is1.

## Baseline and synchronization

v0.1.0 tags the original public commit `93594175fa52af9d54c49bc7d5b8fe29d86375eb`. Its existing Debug gate was rerun before any source changes: **7/7 passed**. Original daily/hourly model packages and a native-hourly continuation state were generated through its real HTTP API and saved locally for later comparison.

All six pre-existing Fortran sources and original three C headers remain byte-identical to v0.1.0. The new `hydro_dispatch.f90`, `hydro_dispatch.h`, `dispatch.cpp` and numerical test were copied byte-identically from the reviewed development implementation. Public packaging retains the standalone default configuration, dataset-neutral warnings, original public tests and all original synthetic data. The new C++ HTTP test uses the public synthetic startup config; new requests use public hourly training IDs and forcing rather than private project paths. `dataProcessing/reservoir_table_audit.cpp` is inside the repository so a standalone clone has no source dependency on a sibling directory.

No private reservoir curves, observations, calibrated site packages, source PDFs, site acceptance statements or local file paths are distributed. Newly published original code is covered by the repository MIT license at the user's request; third-party notices remain in docs/licenses. No external hydrological/routing source code was ported for dispatch. Method evidence, units and explicit engineering assumptions are in [dispatch_theory.md](dispatch_theory.md); original XAJ/PET sources remain in [references.md](references.md).

## Environment and actual gate

Reused WSL Ubuntu24.04, GNU C/C++/Fortran13.3.0, CMake3.28.3 and Python3.12.3. Configure detected curl8.5.0, OpenSSL3.0.13 and libarchive3.7.2; pinned cpp-httplib0.18.3 and nlohmann/json3.12.0 are unchanged. Production remains Fortran+C ABI+C++17. Existing Python development tests were extended to submit the two new examples; no new production language was added.

Actual commands from the public repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
cmake -S . -B build/linux-generic-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/linux-generic-release --parallel 4
ctest --test-dir build/linux-generic-release --output-on-failure
```

The local Release configure reused the already hash-verified FetchContent sources from the Debug build via CMake source-directory overrides; no numerical compiler flags or tests were disabled.

Final gate: **Debug10/10 passed** (29.49s), **Release10/10 passed** (12.15s). Tests: dispatch_table_audit, dispatch_numerics, dispatch_http, c_abi, numerical_modules, xaj_daily, xaj_hourly, xaj_source_balance, http_api and public_examples. Local JUnit logs are ignored artifacts under validation/release-0.2.0/debug.xml and release.xml.

Coverage includes independent analytic linear storage routing; mass balance and resolution comparison; bounded/missing-cell lookup and nonmonotone rejection; active single/double/closed gate selection; target mean inversion, constraints, draining-flow and coarse-step counterexamples; first-match/default/opening-only rules; nonzero other outlets and signed net-volume accounting; daily/native-hourly HTTP calibration followed by dispatch; table/array and datetime alias; exact split-state continuation; incompatible/unknown inputs; no usable state after I/O failure; and existing no-dispatch API behavior. Public-example testing actually submits **all seven complete JSON requests** and repeats simulations, checking four CSV outputs against response arrays for dispatch.

## Compatibility and build comparison

The exact public v0.1.0 behavior hash `cbc61de36078753262700a13f1ee59ed563471575865589615bed8473b3e3bad` is accepted only when the original numerical hash and all four hourly Fortran/header hashes match fixed guards. Private implementation exceptions are not included. Package content hashes, model/step, input policy, curve, net-volume and exact-time checks remain enabled. New dispatch state requires its own schema, policy/configuration identity, current implementation and COMMITTED marker.

Actual v0.2.0 HTTP replay of the original v0.1.0 packages/state:

|Case|Rows|Full series equal|Final catchment state and H equal|
|---|---:|---|---|
|Daily provided-outflow simulation|10|exact|exact|
|Native-hourly provided-outflow simulation|48|exact|exact|
|Original native-hourly saved-state continuation|24|exact|exact|

The two new complete manual/rule requests were also actually submitted against Debug and Release using the old compatible hourly package. Each has48 rows; all series are exactly equal across builds. Maximum per-period core balance residuals were approximately3.63805e−5m³ (manual) and4.65760e−5m³ (rule). These are numerical fixture results, not claimed measurement accuracy. Local ignored compatibility and build-comparison reports preserve the responses. CLI `--version` reports `hydro_model 0.2.0; C ABI 1`.

## Scientific and platform limits

FAO56 Example8 remains a published radiation reference in numerical tests. New dispatch tests use independently calculated analytic/conservation references plus fully synthetic hydraulic/control fixtures. Rainfall-runoff targets in public examples are generated with the same XAJ core, so a perfect calibration score is interface control evidence only. No professionally credible independent site control dataset is included; **dispatch_validation remains limited_numerical_validation and professional_acceptance remains pending**. Historical development/private-data checks are not represented as reproducible public benchmarks.

Engineering assumptions: external-period constant mean inflow and gate opening, zero closed-gate leakage, explicitly declared free outflow, no tailwater dependence, actuator rates, hysteresis or downstream flood routing. Numerical tolerances are documented engineering settings. An infeasible or uncertain relation is rejected rather than guessed. Output publication can leave diagnostic partial files; only committed states are reusable. Native Windows binaries were not built or validated. This release publishes source and examples, not a professional reservoir-operation approval or prebuilt executable.
