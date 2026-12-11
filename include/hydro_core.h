#ifndef HYDRO_CORE_H
#define HYDRO_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum gh_status {
    GH_OK = 0,
    GH_INVALID_ARGUMENT = 1,
    GH_NULL_POINTER = 2,
    GH_INVALID_SIZE = 3,
    GH_NONFINITE = 4,
    GH_NO_FEASIBLE_CANDIDATE = 5,
    GH_OUT_OF_RANGE = 6,
    GH_ALLOCATION_FAILED = 7
};

enum gh_metric_index {
    GH_NSE = 0, GH_KGE2009 = 1, GH_RMSE = 2, GH_MAE = 3,
    GH_PBIAS = 4, GH_CORRELATION = 5, GH_ALPHA = 6, GH_BETA = 7,
    GH_METRIC_COUNT = 8
};

typedef struct gh_de_options {
    int32_t dimensions;
    int32_t population_size;
    int32_t max_evaluations;
    int32_t seed;
    double mutation_factor;
    double crossover_probability;
} gh_de_options;

typedef struct gh_de_result {
    int32_t evaluations;
    int32_t completed_generations;
    int32_t final_seed;
    int32_t stop_reason;
    double best_cost;
} gh_de_result;

typedef double (*gh_objective)(int32_t dimensions, const double *parameters, void *context);

enum gh_xaj_layout {
    GH_XAJ_PARAMETER_COUNT = 14, GH_XAJ_STATE_COUNT = 8, GH_XAJ_OUTPUT_COUNT = 10
};

int32_t gh_abi_version(void);
size_t gh_de_options_size(void);
size_t gh_de_result_size(void);
int32_t gh_rng_sequence(int32_t seed, size_t count, int32_t *output,
                        char *error, size_t error_capacity);
int32_t gh_metrics(size_t count, const double *observed, const double *simulated,
                   double *values, int32_t *valid_mask, char *error, size_t error_capacity);
int32_t gh_de_minimize(const gh_de_options *options, const double *lower, const double *upper,
                       const double *initial, gh_objective objective, void *context,
                       double *best_parameters, gh_de_result *result,
                       char *error, size_t error_capacity);
int32_t gh_oudin_daily(int32_t day_of_year, double latitude_deg, double temperature_c,
                       double latent_heat_mj_kg, double *radiation_and_pet,
                       char *error, size_t error_capacity);
int32_t gh_curve_lookup(size_t count, const double *axis, const double *values,
                        double query, double *answer, char *error, size_t error_capacity);
int32_t gh_reservoir_step(size_t curve_count, const double *levels_m, const double *storage_m3,
                          double initial_level_m, double inflow_mean_cms, double outflow_mean_cms,
                          double other_net_volume_m3, double dt_seconds, double *result,
                          char *error, size_t error_capacity);
int32_t gh_xaj_runoff(double precipitation_mm, double mean_capacity_mm, double storage_mm,
                      double shape_b, double impervious_fraction, double *runoff_and_storage,
                      char *error, size_t error_capacity);
int32_t gh_xaj_daily(size_t count, size_t parameter_count, const double *parameters,
                     double area_km2, const double *precip_mm, const double *pet_mm,
                     size_t state_count, const double *initial_state, double *final_state,
                     size_t output_count, double *outputs, char *error, size_t error_capacity);

#ifdef __cplusplus
}
#endif
#endif
