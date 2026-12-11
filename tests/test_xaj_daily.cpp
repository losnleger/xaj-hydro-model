#include "hydro_core.h"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using Parameters = std::array<double, GH_XAJ_PARAMETER_COUNT>;
using State = std::array<double, GH_XAJ_STATE_COUNT>;
using Daily = std::array<double, GH_XAJ_OUTPUT_COUNT>;

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

void near(double actual, double expected, double tolerance, const std::string &label) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > tolerance)
        throw std::runtime_error(label + ": actual=" + std::to_string(actual) + " expected=" + std::to_string(expected));
}

Parameters sample_parameters() {
    return {0.95, 0.3, 0.0, 15.0, 85.0, 20.0, 0.14, 20.0, 1.5, 0.35, 0.35, 0.2, 0.7, 0.985};
}

Daily step(const Parameters &parameters, State &state, double rain, double pet, double area = 1.0) {
    Daily output{};
    State final{};
    char error[256]{};
    auto status = gh_xaj_daily(1, parameters.size(), parameters.data(), area, &rain, &pet,
                              state.size(), state.data(), final.data(), output.size(), output.data(), error, sizeof(error));
    require(status == GH_OK, error);
    state = final;
    return output;
}

void depletion_and_recession() {
    auto parameters = sample_parameters();
    State state{0, 0.01, 0.02, 4, 0.5, 1, 2, 3};
    auto output = step(parameters, state, 0, 1000);
    near(output[1], 0.03, 1e-12, "finite soil supply");
    near(output[4], 1.4, 1e-12, "dry interflow release");
    near(output[5], 1.4, 1e-12, "dry groundwater release");
    near(state[3], 1.2, 1e-12, "dry free water");
    for (int day = 0; day < 200; ++day) {
        output = step(parameters, state, 0, 1000);
        near(output[9], 0, 1e-10, "dry balance");
    }
    State empty{};
    output = step(parameters, empty, 0, 1000);
    for (double value : output) near(value, 0, 1e-12, "zero storage");
    parameters[9] = 0;
    empty = {0, 0, 0, 4, 0.5, 0, 0, 0};
    output = step(parameters, empty, 0, 0);
    near(output[4], 0, 1e-12, "zero KI");
    near(output[5], 1.4, 1e-12, "single groundwater outlet");
    parameters[10] = 0;
    parameters[9] = 0.35;
    output = step(parameters, empty, 20, 0);
    near(output[5], 0, 1e-12, "zero KG wet day");
}

void area_transfer_and_units() {
    auto parameters = sample_parameters();
    State state{0, 0, 0, 20, 1, 0, 0, 0};
    auto output = step(parameters, state, 0.01, 0);
    require(output[6] > 19, "shrinking FR must export excess, not discard it");
    near(output[8], 0, 1e-10, "area transfer balance");
    State initial{15, 85, 20, 0, 0, 0, 0, 0};
    State first = initial;
    State second = initial;
    auto unit = step(parameters, first, 20, 0, 1);
    auto scaled = step(parameters, second, 20, 0, 5.0);
    near(scaled[0], unit[0] * 5.0, 1e-12, "mm km2 to m3/s");
    for (std::size_t position = 0; position < first.size(); ++position)
        near(first[position], second[position], 1e-12, "area independent depth states");
    parameters[2] = 0.2;
    parameters[11] = 0;
    State impervious{};
    output = step(parameters, impervious, 1, 0);
    require(output[3] >= 0.2, "impervious runoff is accounted");
    near(output[9], 0, 1e-10, "mixed area balance");
}

void continuity_and_long_balance() {
    auto parameters = sample_parameters();
    parameters[2] = 0.07;
    State initial{1, 30, 5, 1, 0.1, 2, 3, 4};
    State final{};
    State incremental = initial;
    const std::size_t count = 4000;
    std::vector<double> rain(count), pet(count), outputs(count * GH_XAJ_OUTPUT_COUNT);
    for (std::size_t day = 0; day < count; ++day) {
        rain[day] = day % 137 == 0 ? 500 : (day % 11 == 0 ? 40 : 0);
        pet[day] = 4 + std::sin(static_cast<double>(day) / 60);
    }
    char error[256]{};
    auto status = gh_xaj_daily(count, parameters.size(), parameters.data(), 5.0, rain.data(), pet.data(),
                              initial.size(), initial.data(), final.data(), outputs.size(), outputs.data(), error, sizeof(error));
    require(status == GH_OK, error);
    long double rainfall = 0, evaporation = 0, outlet_depth = 0;
    for (std::size_t day = 0; day < count; ++day) {
        auto output = step(parameters, incremental, rain[day], pet[day], 5.0);
        for (std::size_t position = 0; position < output.size(); ++position)
            near(output[position], outputs[day * output.size() + position], 1e-12, "chunk continuation");
        rainfall += rain[day];
        evaporation += output[1];
        outlet_depth += static_cast<long double>(output[0]) * 86.4L / 5.0L;
    }
    for (std::size_t position = 0; position < final.size(); ++position)
        near(final[position], incremental[position], 1e-12, "final state continuation");
    auto inventory = [&parameters](const State &state) {
        return (1 - parameters[2]) * (state[0] + state[1] + state[2] + state[3]) + state[5] + state[6] + state[7];
    };
    near(static_cast<double>(rainfall - evaporation - outlet_depth - inventory(final) + inventory(initial)),
         0, 1e-7, "independent cumulative balance");
}

void rejects_bad_inputs() {
    auto parameters = sample_parameters();
    State initial{}, final{};
    Daily output{};
    double rain = 1, pet = 1;
    char error[256]{};
    auto run = [&](std::size_t parameter_length, std::size_t state_length, std::size_t output_length) {
        return gh_xaj_daily(1, parameter_length, parameters.data(), 1, &rain, &pet, state_length,
                            initial.data(), final.data(), output_length, output.data(), error, sizeof(error));
    };
    require(run(13, 8, 10) == GH_INVALID_SIZE, "parameter length");
    require(run(14, 7, 10) == GH_INVALID_SIZE, "state length");
    require(run(14, 8, 9) == GH_INVALID_SIZE, "output length");
    initial[3] = 1;
    require(run(14, 8, 10) == GH_INVALID_ARGUMENT, "zero FR with positive free water");
    initial = {};
    parameters[9] = 0.65;
    require(run(14, 8, 10) == GH_INVALID_ARGUMENT, "KI+KG endpoint");
    parameters = sample_parameters();
    rain = -1;
    require(run(14, 8, 10) == GH_INVALID_ARGUMENT, "negative rain");
    rain = std::numeric_limits<double>::quiet_NaN();
    require(run(14, 8, 10) == GH_NONFINITE, "NaN forcing");
    require(gh_xaj_daily(1, 14, nullptr, 1, &rain, &pet, 8, initial.data(), final.data(), 10,
                         output.data(), error, sizeof(error)) == GH_NULL_POINTER, "null parameters");
}

int main() {
    try {
        depletion_and_recession();
        area_transfer_and_units();
        continuity_and_long_balance();
        rejects_bad_inputs();
        std::cout << "Daily XAJ: boundaries, units, conservation and continuation passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
