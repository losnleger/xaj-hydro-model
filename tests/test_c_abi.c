#include "hydro_core.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void require(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "%s\n", message);
        exit(1);
    }
}

static double invalid_objective(int32_t dimensions, const double *parameters, void *context) {
    (void)dimensions;
    (void)parameters;
    (void)context;
    return NAN;
}

int main(void) {
    char error[128];
    int32_t random_values[5];
    const int32_t expected[5] = {207482415, 1790989824, 2035175616, 77048696, 24794531};
    require(gh_abi_version() == 1, "ABI version mismatch");
    require(sizeof(gh_de_options) == gh_de_options_size(), "DE options layout mismatch");
    require(sizeof(gh_de_result) == gh_de_result_size(), "DE result layout mismatch");
    require(gh_rng_sequence(12345, 5, random_values, error, sizeof(error)) == GH_OK, error);
    require(memcmp(random_values, expected, sizeof(expected)) == 0, "Published RNG vector mismatch");
    require(error[0] == '\0', "Success message not cleared");
    require(gh_rng_sequence(0, 5, random_values, error, sizeof(error)) == GH_INVALID_ARGUMENT, "Zero seed accepted");
    require(gh_rng_sequence(1, 0, random_values, error, sizeof(error)) == GH_INVALID_SIZE, "Empty count accepted");
    require(gh_rng_sequence(1, 1, NULL, error, sizeof(error)) == GH_NULL_POINTER, "Null output accepted");
    char tiny[2] = {'x', 'x'};
    require(gh_rng_sequence(0, 1, random_values, tiny, sizeof(tiny)) == GH_INVALID_ARGUMENT, "Tiny buffer return mismatch");
    require(tiny[1] == '\0', "Tiny message not NUL terminated");
    char zero_capacity = 'z';
    require(gh_rng_sequence(0, 1, random_values, &zero_capacity, 0) == GH_INVALID_ARGUMENT, "Zero message capacity failed");
    require(zero_capacity == 'z', "Zero capacity wrote to message");
    require(gh_rng_sequence(0, 1, random_values, NULL, 0) == GH_INVALID_ARGUMENT, "Null message failed");
    const double observed[3] = {1, 2, 3};
    const double simulated[3] = {2, 3, 4};
    double metrics[GH_METRIC_COUNT];
    int32_t mask = 0;
    require(gh_metrics(3, observed, simulated, metrics, &mask, error, sizeof(error)) == GH_OK, error);
    require(mask == 255, "Defined metric mask mismatch");
    require(fabs(metrics[GH_NSE] + 0.5) < 1e-12, "Hand-calculated NSE mismatch");
    require(fabs(metrics[GH_KGE2009] - 0.5) < 1e-12, "Hand-calculated KGE mismatch");
    require(metrics[GH_RMSE] == 1 && metrics[GH_MAE] == 1, "Hand-calculated RMSE/MAE mismatch");
    require(fabs(metrics[GH_PBIAS] - 50) < 1e-12, "PBIAS sign mismatch");
    require(gh_metrics(3, NULL, simulated, metrics, &mask, error, sizeof(error)) == GH_NULL_POINTER, "Null observation accepted");
    double nonfinite_values[3] = {0, NAN, 1};
    require(gh_metrics(3, observed, nonfinite_values, metrics, &mask, error, sizeof(error)) == GH_NONFINITE, "NaN pair accepted");
    const double constant[3] = {0.1, 0.1, 0.1};
    require(gh_metrics(3, constant, constant, metrics, &mask, error, sizeof(error)) == GH_OK, error);
    require(!(mask & (1 << GH_NSE)) && isnan(metrics[GH_NSE]), "Constant NSE invented");
    require(!(mask & (1 << GH_KGE2009)) && isnan(metrics[GH_KGE2009]), "Constant KGE invented");
    require(gh_metrics(3, observed, constant, metrics, &mask, error, sizeof(error)) == GH_OK, error);
    require(!(mask & (1 << GH_KGE2009)), "Constant simulation KGE invented");
    gh_de_options options = {1, 4, 20, 12345, 0.7, 0.9};
    gh_de_result result;
    double lower[1] = {0}, upper[1] = {1}, best[1];
    require(gh_de_minimize(&options, lower, upper, NULL, invalid_objective, NULL, best, &result, error, sizeof(error)) == GH_NO_FEASIBLE_CANDIDATE, "All-invalid objectives accepted");
    require(result.evaluations == 4, "Invalid population evaluation count mismatch");
    require(gh_de_minimize(NULL, lower, upper, NULL, invalid_objective, NULL, best, &result, error, sizeof(error)) == GH_NULL_POINTER, "Null DE options accepted");
    double output[4];
    require(gh_oudin_daily(0, 25.3, 20, 2.45, output, error, sizeof(error)) == GH_INVALID_ARGUMENT, "Invalid day accepted");
    require(gh_oudin_daily(1, 25.3, NAN, 2.45, output, error, sizeof(error)) == GH_NONFINITE, "NaN temperature accepted");
    require(gh_oudin_daily(1, 25.3, 20, 2.45, NULL, error, sizeof(error)) == GH_NULL_POINTER, "Null PET output accepted");
    const double axis[2] = {0, 1}, volumes[2] = {0, 100};
    require(gh_curve_lookup(2, axis, volumes, 2, output, error, sizeof(error)) == GH_OUT_OF_RANGE, "Curve extrapolation accepted");
    require(gh_curve_lookup(1, axis, volumes, 0, output, error, sizeof(error)) == GH_INVALID_SIZE, "One-point curve accepted");
    require(gh_reservoir_step(2, axis, volumes, 0.5, 0, 100, 0, 1, output, error, sizeof(error)) == GH_OUT_OF_RANGE, "Impossible release accepted");
    require(gh_xaj_runoff(1, 100, 101, 0.2, 0.01, output, error, sizeof(error)) == GH_INVALID_ARGUMENT, "Over-capacity soil state accepted");
    puts("C ABI, published RNG vector, metrics and error-boundary checks passed");
    return 0;
}
