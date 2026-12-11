#ifndef HYDRO_DISPATCH_H
#define HYDRO_DISPATCH_H
#include "hydro_core.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct gh_discharge_table {
    size_t level_count;
    size_t opening_count;
    const double *levels_m;
    const double *openings_m;
    const double *flows_cms;
} gh_discharge_table;
enum gh_dispatch_result_index {
    GH_DISPATCH_LEVEL = 0, GH_DISPATCH_STORAGE = 1, GH_DISPATCH_OUTFLOW = 2,
    GH_DISPATCH_GATE_FLOW = 3, GH_DISPATCH_OPENING = 4, GH_DISPATCH_BALANCE = 5,
    GH_DISPATCH_MIN_LEVEL = 6, GH_DISPATCH_MAX_LEVEL = 7,
    GH_DISPATCH_MAX_FLOW = 8, GH_DISPATCH_MIN_FLOW = 9,
    GH_DISPATCH_SUBSTEPS = 10, GH_DISPATCH_RESULT_COUNT = 11
};
int32_t gh_dispatch_abi_version(void);
size_t gh_discharge_table_size(void);
int32_t gh_dispatch_lookup(const gh_discharge_table *table, double level_m, double opening_m,
    double *flow_cms, char *error, size_t error_capacity);
int32_t gh_dispatch_select(size_t gate_count, const double *openings_m, size_t relation_count,
    const int64_t *gate_masks, const int32_t *opening_modes, int32_t *relation_index,
    char *error, size_t error_capacity);
int32_t gh_dispatch_conditions(size_t count, const double *actual, const double *thresholds,
    const int32_t *comparators, int32_t *matches, char *error, size_t error_capacity);
int32_t gh_dispatch_step(size_t curve_count, const double *levels_m, const double *storage_m3,
    const gh_discharge_table *table, double initial_level_m, double inflow_cms,
    double other_outflow_cms, double other_net_volume_m3, double dt_seconds,
    double opening_m, double target_outflow_cms, double min_opening_m, double max_opening_m,
    const double *limits, double *result, char *error, size_t error_capacity);
#ifdef __cplusplus
}
#endif
#endif
