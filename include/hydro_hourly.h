#pragma once
#include "hydro_core.h"
#ifdef __cplusplus
extern "C" {
#endif
int32_t gh_xaj_hourly(size_t count, size_t parameter_count, const double *daily_parameters,
    double area_km2, const double *precip_mm, const double *pet_mm, size_t state_count,
    const double *initial_state, double *final_state, size_t output_count, double *outputs,
    char *error, size_t error_capacity);
#ifdef __cplusplus
}
#endif
