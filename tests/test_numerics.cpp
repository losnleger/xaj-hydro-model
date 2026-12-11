#include "hydro_core.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

static void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

static bool close(double actual, double expected, double absolute = 1e-8, double relative = 1e-8) {
    return std::isfinite(actual) && std::abs(actual - expected) <= absolute + relative * std::max(std::abs(actual), std::abs(expected));
}

struct ObjectiveContext {
    std::vector<std::vector<double>> calls;
    std::vector<double> lower;
    std::vector<double> upper;
};

extern "C" double sphere(int32_t dimensions, const double *parameters, void *context_pointer) {
    auto &context = *static_cast<ObjectiveContext *>(context_pointer);
    context.calls.emplace_back(parameters, parameters + dimensions);
    double cost = 0;
    for (int coordinate = 0; coordinate < dimensions; ++coordinate) {
        if (parameters[coordinate] < context.lower[coordinate] || parameters[coordinate] > context.upper[coordinate]) return NAN;
        const double delta = parameters[coordinate] - (coordinate + 1);
        cost += delta * delta;
    }
    return cost;
}

static void numerical_checks() {
    char error[256];
    double output[4];
    require(gh_oudin_daily(246, -20, 20, 2.45, output, error, sizeof(error)) == GH_OK, error);
    require(close(output[0], 32.2, 0.06, 0), "FAO56 Example8 radiation mismatch");
    require(close(output[1], output[0] / 2.45 * 0.25), "Oudin unit/temperature adaptation mismatch");
    require(gh_oudin_daily(366, 25.3, -5, 2.45, output, error, sizeof(error)) == GH_OK && output[1] == 0, "PET threshold or day366 failed");
    require(gh_oudin_daily(1, 25.3, -6, 2.45, output, error, sizeof(error)) == GH_OK && output[1] == 0, "Cold PET failed");
    const double levels[3] = {100, 110, 120};
    const double volumes[3] = {0, 1000000, 3000000};
    require(gh_reservoir_step(3, levels, volumes, 110, 2, 1, 1000, 86400, output, error, sizeof(error)) == GH_OK, error);
    require(output[0] == 1000000 && close(output[2], 1087400), "Mean-flow integration or volume units failed");
    require(close(output[1], 110.437), "Reservoir interpolation failed");
    require(std::abs(output[3]) < 0.001, "Reservoir conservation failed");
    const double whole_end_level = output[1];
    require(gh_reservoir_step(3, levels, volumes, 110, 2, 1, 500, 43200, output, error, sizeof(error)) == GH_OK, error);
    const double half_end_level = output[1];
    require(gh_reservoir_step(3, levels, volumes, half_end_level, 2, 1, 500, 43200, output, error, sizeof(error)) == GH_OK, error);
    require(close(output[1], whole_end_level, 1e-6), "Split reservoir integration failed");
    for (double stored : {0.0, 30.0, 100.0}) {
        for (double precipitation : {0.0, 1.0, 20.0, 200.0}) {
            require(gh_xaj_runoff(precipitation, 100, stored, 0.2, 0.02, output, error, sizeof(error)) == GH_OK, error);
            require(close(precipitation - output[0], output[1] - stored), "XAJ tension-water conservation failed");
            const double maximum_capacity = 100 * 1.2 / 0.98;
            const double threshold = maximum_capacity * (1 - std::pow(1 - stored / 100, 1 / 1.2));
            const int subdivisions = 20000;
            long double integral = 0;
            for (int substep = 0; substep < subdivisions; ++substep) {
                const double depth = threshold + precipitation * (substep + 0.5) / subdivisions;
                const double saturated_fraction = depth >= maximum_capacity ? 1 : 1 - 0.98 * std::pow(1 - depth / maximum_capacity, 0.2);
                integral += saturated_fraction * precipitation / subdivisions;
            }
            require(close(output[0], static_cast<double>(integral), 3e-4, 1e-6), "XAJ closed form differs from independent published curve integral");
        }
    }
    gh_de_options options{4, 32, 12000, 12345, 0.7, 0.9};
    gh_de_result result{};
    std::vector<double> lower(4, -5), upper(4, 5), best(4), repeated_best(4);
    ObjectiveContext first{{}, lower, upper};
    require(gh_de_minimize(&options, lower.data(), upper.data(), nullptr, sphere, &first, best.data(), &result, error, sizeof(error)) == GH_OK, error);
    require(result.best_cost < 1e-8, "DE failed analytic sphere optimization");
    require(result.evaluations == options.max_evaluations && result.stop_reason == 1, "DE budget stop incorrect");
    const auto first_result = result;
    ObjectiveContext repeated{{}, lower, upper};
    require(gh_de_minimize(&options, lower.data(), upper.data(), nullptr, sphere, &repeated, repeated_best.data(), &result, error, sizeof(error)) == GH_OK, error);
    require(best == repeated_best && first.calls == repeated.calls && first_result.final_seed == result.final_seed, "DE not reproducible");
    options = {4, 8, 73, 12345, 2.0, 0.0};
    ObjectiveContext crossover{{}, lower, upper};
    require(gh_de_minimize(&options, lower.data(), upper.data(), nullptr, sphere, &crossover, best.data(), &result, error, sizeof(error)) == GH_OK, error);
    for (int member = 0; member < 8; ++member) {
        int differences = 0;
        for (int coordinate = 0; coordinate < 4; ++coordinate) {
            differences += crossover.calls[member][coordinate] != crossover.calls[member + 8][coordinate];
        }
        require(differences == 1, "CR=0 failed forced single-coordinate crossover");
    }
    require(result.evaluations == 73 && result.completed_generations == 8, "Partial-generation budget failed");
    lower[2] = upper[2] = 3;
    ObjectiveContext frozen{{}, lower, upper};
    options.crossover_probability = 1;
    const double initial[4] = {1, 2, 3, 4};
    require(gh_de_minimize(&options, lower.data(), upper.data(), initial, sphere, &frozen, best.data(), &result, error, sizeof(error)) == GH_OK, error);
    require(result.best_cost == 0 && best[2] == 3, "Initial/frozen parameter handling failed");
    std::cout << "FAO reference, PET boundary, conservation, curve integral and DE checks passed\n";
}

int main() {
    try {
        numerical_checks();
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
