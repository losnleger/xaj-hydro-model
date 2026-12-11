#include "hydro_hourly.h"
#include "hydro_hourly_fitted.h"
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

using Parameters = std::array<double, 14>;
using State = std::array<double, 8>;

static void check(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

static void near(double actual, double expected, double tolerance = 1e-10) {
    check(std::isfinite(actual) && std::abs(actual - expected) <= tolerance, "Hourly reference mismatch");
}

static std::vector<double> run(bool hourly, const Parameters &parameters, const std::vector<double> &rain,
    const std::vector<double> &pet, const State &initial, State &final, double area = 5.0) {
    std::vector<double> output(rain.size() * 10);
    char error[512]{};
    auto core = hourly ? gh_xaj_hourly : gh_xaj_daily;
    auto status = core(rain.size(), 14, parameters.data(), area, rain.data(), pet.data(), 8,
        initial.data(), final.data(), output.size(), output.data(), error, sizeof(error));
    if (status != GH_OK) throw std::runtime_error(error);
    return output;
}

int main() {
    try {
        Parameters parameters{0.95, 0.3, 0.07, 15, 85, 20, 0.14, 20, 1.5, 0.25, 0.1, 0.2, 0.7, 0.985};
        Parameters converted = parameters;
        double release = -std::expm1(std::log1p(-parameters[9] - parameters[10]) / 24.0);
        converted[9] = release / (1 + parameters[10] / parameters[9]);
        converted[10] = release - converted[9];
        for (size_t position = 11; position < 14; ++position)
            converted[position] = std::exp(std::log(parameters[position]) / 24.0);
        State initial{1, 30, 5, 1, 0.1, 2, 3, 4}, final{}, reference{};
        std::vector<double> rain(144), pet(144, 0.1);
        rain[60] = 63.7; rain[61] = 37.1; rain[83] = 28.4;
        auto output = run(true, parameters, rain, pet, initial, final);
        auto expected = run(false, converted, rain, pet, initial, reference);
        std::vector<double> native(rain.size() * 10);
        State native_final{};
        char native_error[256]{};
        check(gh_xaj_hourly_native(rain.size(), 14, converted.data(), 5.0, rain.data(), pet.data(), 8,
            initial.data(), native_final.data(), native.size(), native.data(), native_error, sizeof(native_error)) == GH_OK,
            "Native hourly core failed");
        for (size_t index = 0; index < native.size(); ++index) near(native[index], output[index]);
        for (size_t index = 0; index < native_final.size(); ++index) near(native_final[index], final[index]);
        auto native_invalid = converted;
        native_invalid[9] = 0.8; native_invalid[10] = 0.3;
        check(gh_xaj_hourly_native(rain.size(), 14, native_invalid.data(), 5.0, rain.data(), pet.data(), 8,
            initial.data(), native_final.data(), native.size(), native.data(), native_error, sizeof(native_error)) != GH_OK,
            "Native hourly coupled release constraint must be checked");
        State incremental = initial;
        long double rainfall = 0, evaporation = 0, discharge_depth = 0;
        for (size_t position = 0; position < rain.size(); ++position) {
            State next{};
            auto chunk = run(true, parameters, {rain[position]}, {pet[position]}, incremental, next);
            incremental = next;
            for (size_t field = 0; field < 10; ++field) {
                near(output[position * 10 + field], expected[position * 10 + field] * (field == 0 ? 24 : 1));
                near(output[position * 10 + field], chunk[field]);
            }
            rainfall += rain[position]; evaporation += output[position * 10 + 1];
            discharge_depth += output[position * 10] * 3.6L / 5.0L;
        }
        auto inventory = [&](const State &state) {
            return (1 - parameters[2]) * (state[0] + state[1] + state[2] + state[3]) + state[5] + state[6] + state[7];
        };
        near(static_cast<double>(rainfall - evaporation - discharge_depth - inventory(final) + inventory(initial)), 0, 1e-8);
        for (size_t position = 0; position < 8; ++position) { near(final[position], reference[position]); near(final[position], incremental[position]); }
        std::vector<double> dry(24, 0);
        for (const auto &state : {State{0,0,0,4,0.5,0,0,0}, State{0,0,0,0,0,1,2,3}}) {
            State hour_final{}, day_final{};
            run(true, parameters, dry, dry, state, hour_final);
            run(false, parameters, {0}, {0}, state, day_final);
            near(hour_final[3], day_final[3]);
            if (state[3] == 0) for (size_t position = 5; position < 8; ++position) near(hour_final[position], day_final[position]);
        }
        parameters[9] = 0; parameters[11] = 0;
        output = run(true, parameters, {0}, {0}, State{0,0,0,4,0.5,0,0,0}, final);
        near(output[4], 0);
        near(output[5], 4 * (1 - std::pow(0.9, 1.0 / 24)) * (1 - parameters[2]));
        parameters[9] = 0.25; parameters[10] = 0;
        output = run(true, parameters, {1}, {0}, State{}, final);
        near(output[5], 0);
        check(output[0] >= parameters[2] * 5.0 / 3.6, "Zero CS must route impervious rainfall in one hour");
        char error[256]{};
        double forcing = 1;
        double diagnostics[10]{};
        check(gh_xaj_hourly(1, 14, nullptr, 1, &forcing, &forcing, 8, initial.data(), final.data(), 10, diagnostics, error, sizeof(error)) == GH_NULL_POINTER, "Null guard");
        check(gh_xaj_hourly(0, 14, parameters.data(), 1, &forcing, &forcing, 8, initial.data(), final.data(), 10, diagnostics, error, sizeof(error)) == GH_INVALID_SIZE, "Count guard");
        parameters[9] = 1e-16; parameters[10] = 0;
        output = run(true, parameters, {0}, {0}, State{0,0,0,4,0.5,0,0,0}, final);
        check(output[4] > 0, "Tiny release must not cancel to zero");
        near(output[4], 4e-16 / 24 * (1 - parameters[2]), 1e-30);
        parameters[11] = std::nextafter(1.0, 0.0);
        check(gh_xaj_hourly(1, 14, parameters.data(), 1, &forcing, &forcing, 8, initial.data(), final.data(), 10, diagnostics, error, sizeof(error)) == GH_OUT_OF_RANGE,
            "Unrepresentable hourly retention must fail explicitly without clipping");
        std::cout << "Hourly coefficients, units, recession, conservation, boundaries and continuation passed\n";
        return 0;
    } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
