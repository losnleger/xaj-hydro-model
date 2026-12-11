# Dispatch coupling: theory and implementation

Task classification: `adapt` for public packaging of the independently implemented dispatch core; the coupled algorithm is `hybridize/new design`. Version0.2.0 preserves all six original XAJ/optimizer/physics Fortran files and the 14-parameter/8-state/10-output layouts, objectives, PET policies and units. It adds an independent Fortran module and C ABI; C++ remains the HTTP host.

## Evidence and assumptions

The primary implementation specification is the API/control contract in [dispatch.md](dispatch.md), together with the control-volume continuity equation already used by `gh_reservoir_step` in `hydro_physics.f90`. The routing equations below are derived from conservation; this is an independent engineering design, not a claimed reproduction of an external reservoir-routing implementation. No external model code was ported. Broader XAJ/PET references and dependency licenses remain in [references.md](references.md) and [reference_licenses.md](reference_licenses.md).

Real gate ratings, approved operating policies, common elevation datum and hydraulic applicability must come from reviewed site records. Distributed ratings, curve and rules are explicitly synthetic fixtures; they do not provide site evidence. No site record or private historical compatibility exception is distributed.

## Theory-to-code mapping

|Quantity or operation|Definition|Implementation|
|---|---|---|
|Qin|Original XAJ output0, external-period mean m³/s, daily86400s/hourly3600s|unchanged run_core, dispatch.cpp|
|State|Original 8 catchment states plus independent H(m), S(m³), time and hashes|dispatch-1 state|
|Continuity|dS/dt=Qin−Qgate(H(S),e)−Qother+net/dt|hydro_dispatch.f90 integrate|
|Implicit trapezoid|S1+ds·Qgate(H(S1),e)/2=S0+ds·(Qin−Qother+net/dt)−ds·Qgate(H(S0),e)/2|bounded volume bisection|
|H-S conversion|piecewise linear, strictly increasing axes, no extrapolation|linear|
|H-e-Q rating|bilinear only within valid adjacent nodes; missing values remain masked|table_arrays/lookup|
|Rating selection|exact active-gate set and equal absolute opening for a group, no single-gate sum|gh_dispatch_select|
|Rules|first match at period start, AND predicates on H and predicted mean Qin|conditions and rule loop|
|Target inversion|invert mean total Q over the whole period for a constant opening|gh_dispatch_step|
|Constraints|H and instantaneous totalQ extrema at internal trajectory nodes, no clipping|step and response diagnostics|

Qother is a mean outlet rate, net is a signed external-period volume. Area in the curve is archived metadata; direct rainfall/evaporation on the reservoir surface is not automatically added from that area. The caller must define non-overlapping net exchanges. Gate dimensions bound openings, while the rating table determines discharge.

## Numerical engineering choices

Qin/Qother and net/dt are constant within each external period. Gates hold constant absolute opening; no internal rule re-trigger or mechanical actuator dynamics. Closed gates have zero leakage, other outlets remain active. Only declared free outflow is supported. Finite Q nodes must be nondecreasing in H/e (plateaus allowed); missing cells do not authorize interpolation across holes.

Initial internal step≤300s; at most10 halvings, including retries after coarse-step domain crossing. Accept only two successful consecutive resolutions with H difference≤1e−5m and meanQ difference≤max(1e−4,1e−6·|Q|)m³/s. Volume bisection uses100 iterations and residual≤max(1e−8,1e−14·volume scale)m³. Target tolerance≤max(1e−3,1e−6·target)m³/s; opening-bracket width≤1e−10m. These are numerical engineering settings, not observation or actuator accuracy.

Target inversion searches bounded openings and checks H/Q constraints; it retains the smallest feasible candidate within the target band. Domain crossings shrink the bracket by their release direction after refinement; missing cells or non-convergence fail conservatively. Minimum-flow constraints on a draining trajectory may be nonmonotone in opening: the search retains the side indicated by meanQ relative to target, and can conservatively reject difficult cases. No guarantee of global optimization is claimed. Unreachable targets are errors rather than modified release commands.

## Validation stance

Independent analytic linear-reservoir, mass-balance, convergence, missing-domain, minimum-flow and coarse-step counterexamples are implemented in C++ tests. Actual HTTP cases cover daily/native-hourly training followed by dispatch and state continuation. All distributed targets/ratings are synthetic; same-core generated targets only test API/calibration control. Public release validation is recorded in [dispatch_validation.md](dispatch_validation.md). Site professional acceptance remains pending.
