# Method and Dependency References

This page identifies sources recorded during model development. References are not evidence that the adapted software is a canonical implementation or professionally validated for a new basin. No book scans, owner-supplied data, event records, or locally derived reservoir curves are distributed in this repository.

## Model and numerical methods

- Zhao, Renjun, *Watershed Hydrological Modeling: Xinanjiang Model and Northern Shaanxi Model* (赵人俊《流域水文模型——新安江模型与陕北模型》). The development notes record the consulted pages for daily soil-moisture accounting, free-water distribution, time-scale conversion, and routing. The scanned copy used for development is not included; its redistribution license was not established. The implementation independently expresses equations and does not translate the book's original program listing.
- Lu, J. and Li, X. (2014), hydrological research letter on the Xinanjiang model, DOI [10.3178/hrl.8.51](https://doi.org/10.3178/hrl.8.51). Used as supporting mathematical context for runoff-area and free-water bookkeeping; its exact model variant is not silently substituted for this adaptation.
- Ardia et al. (2011), differential evolution, *The R Journal*, [article](https://journal.r-project.org/articles/RJ-2011-005/). The optimizer here is an independent DE/rand/1/bin implementation.
- Knoben et al. (2019), evaluation metrics, *Hydrology and Earth System Sciences*, [23, 4323–4331](https://doi.org/10.5194/hess-23-4323-2019).
- Allen et al. (1998), FAO Irrigation and Drainage Paper 56, [Chapter 3](https://www.fao.org/4/x0490e/x0490e07.htm), for extraterrestrial radiation equation/check context. Oudin PET is an explicitly identified daily adaptation; do not interpret it as an hourly formula.
- Oudin et al. (2005), temperature-based potential evapotranspiration, [DOI 10.1016/j.jhydrol.2004.08.026](https://doi.org/10.1016/j.jhydrol.2004.08.026). The exact paper text was not available in the project's source notes; claims are limited to documented formula and tests.

The `lujiabo98/XinanjiangModel` repository at commit `b2489ab37b8d3cb6b7fdd137e7adda8a345eff7f` was used only to cross-check mathematical relationships. The project notes record the repository's MIT license and state that source code was not ported. Its included third-party book scan is not covered by that repository license and is not redistributed here.

## Build dependencies

The CMake build downloads `cpp-httplib` v0.18.3 and `nlohmann/json` v3.12.0 using pinned source archive hashes. System dependencies include libcurl, OpenSSL, libarchive, pugixml and libxls. The recorded development environment used WSL Ubuntu 24.04, GNU C/C++/Fortran 13.3, CMake 3.28.3 and Make 4.3; individual build hosts may resolve different system-package patch versions. See [native_dependencies.md](native_dependencies.md) and retained package notices in [licenses/](licenses/).

Third-party license snapshots are provided as dependency notices, not as a claim that every distribution's complete transitive runtime dependency set has been audited. Re-check the actual linked package/binary notices before redistribution of compiled bundles. The MIT license at repository root applies to this project code and documentation; it does not relicense third-party materials.
