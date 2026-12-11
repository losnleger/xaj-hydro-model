#include "hydro_dispatch.h"
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

static void check(bool accepted, const char *message) {
    if (!accepted) throw std::runtime_error(message);
}

int main() {
    char error[512]{};
    check(gh_dispatch_abi_version() == 1 && gh_discharge_table_size() == sizeof(gh_discharge_table),"Dispatch ABI");
    double levels[] = {90,100,110}, openings[] = {0,1,2};
    double flows[] = {0,0,0,0,10,20,0,20,40};
    gh_discharge_table table{3,3,levels,openings,flows};
    double flow = 0;
    check(gh_dispatch_lookup(&table,105,0.5,&flow,error,sizeof(error)) == GH_OK && flow == 7.5,"Bilinear reference");
    check(gh_dispatch_lookup(&table,111,0.5,&flow,error,sizeof(error)) == GH_OUT_OF_RANGE,"No extrapolation");
    flows[8] = std::numeric_limits<double>::quiet_NaN();
    check(gh_dispatch_lookup(&table,100,1,&flow,error,sizeof(error)) == GH_OK && flow == 10,"Exact node ignores unrelated missing cells");
    check(gh_dispatch_lookup(&table,105,1.5,&flow,error,sizeof(error)) == GH_OUT_OF_RANGE,"Missing cell rejected");
    flows[8] = 40;
    int64_t masks[] = {1,2,3}; int32_t modes[] = {1,1,2}; int32_t selected = -5;
    double gates[] = {0.5,0.5};
    check(gh_dispatch_select(2,gates,3,masks,modes,&selected,error,sizeof(error)) == GH_OK && selected == 2,"Group matching");
    gates[1] = 0;
    check(gh_dispatch_select(2,gates,3,masks,modes,&selected,error,sizeof(error)) == GH_OK && selected == 0,"Single matching");
    gates[1] = 0.7;
    check(gh_dispatch_select(2,gates,3,masks,modes,&selected,error,sizeof(error)) == GH_NO_FEASIBLE_CANDIDATE,"Unequal combination rejected");
    gates[0] = gates[1] = 0;
    check(gh_dispatch_select(2,gates,3,masks,modes,&selected,error,sizeof(error)) == GH_OK && selected == -1,"All closed");
    double actual[] = {100,5}, thresholds[] = {100,6}; int32_t compare[] = {2,3}, matches = 0;
    check(gh_dispatch_conditions(2,actual,thresholds,compare,&matches,error,sizeof(error)) == GH_OK && matches == 1,"AND/equality conditions");
    double storage[] = {0,1e7,2e7};
    double limits[] = {90,110,0,1000};
    std::array<double,GH_DISPATCH_RESULT_COUNT> result{};
    auto run = [&](double opening, double target, double dt, double initial = 100.0, double inflow = 5.0) {
        return gh_dispatch_step(3,levels,storage,&table,initial,inflow,0,0,dt,opening,target,0,2,limits,result.data(),error,sizeof(error));
    };
    check(run(1,-1,3600) == GH_OK,error);
    long double equilibrium = 95;
    long double expected = equilibrium+(100-equilibrium)*std::exp(-3600.0L/1000000.0L);
    check(std::abs(result[0]-expected) < 1e-6,"Analytic linear reservoir");
    check(std::abs(result[5]) < 1e-4,"Independent water balance");
    check(std::abs((result[1]-1e7)-(5-result[2])*3600) < 1e-4,"Volume identity");
    auto full = result;
    check(run(1,-1,1800) == GH_OK,error);
    double half_level = result[0];
    check(run(1,-1,1800,half_level) == GH_OK,error);
    check(std::abs(result[0]-full[0]) < 1e-7,"Split integration");
    check(run(0,-1,86400) == GH_OK,error);
    check(std::abs(result[0]-100.432) < 1e-7 && result[2] == 0,"Daily closed-gate balance");
    check(run(1,6,3600) == GH_OK,error);
    check(std::abs(result[2]-6) <= 0.001 && result[4] > 0 && result[4] < 1,"Mean-target inverse");
    check(run(1,100,3600) == GH_NO_FEASIBLE_CANDIDATE,"Unreachable target");
    limits[3] = 1;
    check(run(1,-1,3600) == GH_NO_FEASIBLE_CANDIDATE,"Instantaneous flow limit");
    check(gh_dispatch_lookup(nullptr,100,1,&flow,error,sizeof(error)) == GH_NULL_POINTER,"Null ABI");
    double wide_levels[] = {0,100}, wide_storage[] = {0,1e8}, wide_openings[] = {0,2};
    double constant_flows[] = {0,0,20,20}, minimum_limits[] = {0,100,10,100};
    gh_discharge_table constant{2,2,wide_levels,wide_openings,constant_flows};
    check(gh_dispatch_step(2,wide_levels,wide_storage,&constant,50,10,0,0,3600,0,10,0,2,
        minimum_limits,result.data(),error,sizeof(error)) == GH_OK,error);
    check(result[9] >= 10 && std::abs(result[2]-10) <= .001,"Target respects feasible minimum flow");
    double stiff_levels[] = {0,1}, stiff_storage[] = {0,10000}, stiff_openings[] = {0,1};
    double stiff_flows[] = {0,0,0,100}, stiff_limits[] = {0,1,0,1000};
    gh_discharge_table stiff{2,2,stiff_levels,stiff_openings,stiff_flows};
    check(gh_dispatch_step(2,stiff_levels,stiff_storage,&stiff,1,0,0,0,3600,1,-1,0,1,
        stiff_limits,result.data(),error,sizeof(error)) == GH_OK,error);
    check(std::abs(result[0]-std::exp(-36.0)) < 1e-5 && result[10] > 12,"Coarse failure recovers through refinement");
    double draining_openings[] = {0,8}, draining_flows[] = {0,0,0,800};
    double draining_limits[] = {0,1,30,1000};
    gh_discharge_table draining{2,2,stiff_levels,draining_openings,draining_flows};
    double draining_target = 100*(1-std::exp(-.5));
    check(gh_dispatch_step(2,stiff_levels,stiff_storage,&draining,1,0,0,0,100,0,draining_target,0,8,
        draining_limits,result.data(),error,sizeof(error)) == GH_OK,error);
    check(result[9] >= 30 && std::abs(result[2]-draining_target) <= .001,"Draining minimum-flow constraint retains lower-opening root");
    double bad_openings[] = {0,.5,1,2}, bad_flows[] = {0,0,20,20,0,0,5,5};
    gh_discharge_table nonmonotone{2,4,wide_levels,bad_openings,bad_flows};
    check(gh_dispatch_lookup(&nonmonotone,50,.5,&flow,error,sizeof(error)) == GH_INVALID_ARGUMENT,"Nonmonotone ABI table rejected");
    double extra_limits[] = {0,100,0,100};
    check(gh_dispatch_step(2,wide_levels,wide_storage,&constant,50,10,2,3600,3600,0,10,0,2,
        extra_limits,result.data(),error,sizeof(error)) == GH_OK,error);
    check(std::abs(result[2]-10) <= .001 && std::abs(result[3]-(result[2]-2)) < 1e-12 &&
        std::abs(result[1]-5e7-(10-result[2])*3600-3600) < 1e-4,"Other outlet and positive net counted once");
    std::cout << "Dispatch analytic, conservation, matching and ABI checks passed\n";
}
