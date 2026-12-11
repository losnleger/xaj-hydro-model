module hydro_calibration
    use hydro_common
    implicit none
    type, bind(C) :: de_options
        integer(c_int) :: dimensions, population_size, max_evaluations, seed
        real(c_double) :: mutation_factor, crossover_probability
    end type
    type, bind(C) :: de_result
        integer(c_int) :: evaluations, completed_generations, final_seed, stop_reason
        real(c_double) :: best_cost
    end type
    abstract interface
        function objective_callback(dimensions, parameters, context) bind(C) result(cost)
            import c_int, c_double, c_ptr
            integer(c_int), value :: dimensions
            real(c_double), intent(in) :: parameters(*)
            type(c_ptr), value :: context
            real(c_double) :: cost
        end function
    end interface
contains
    function gh_de_options_size() bind(C, name='gh_de_options_size') result(length)
        integer(c_size_t) :: length
        type(de_options) :: options
        length = c_sizeof(options)
    end function

    function gh_de_result_size() bind(C, name='gh_de_result_size') result(length)
        integer(c_size_t) :: length
        type(de_result) :: result
        length = c_sizeof(result)
    end function

    function gh_metrics(count, observed_pointer, simulated_pointer, values_pointer, mask_pointer, &
        error_pointer, capacity) bind(C, name='gh_metrics') result(status)
        integer(c_size_t), value :: count, capacity
        type(c_ptr), value :: observed_pointer, simulated_pointer, values_pointer, mask_pointer, error_pointer
        integer(c_int) :: status
        real(c_double), pointer :: observed(:), simulated(:), values(:)
        integer(c_int), pointer :: valid_mask
        real(c_double) :: mean_observed, mean_simulated, sum_squared_error, sum_absolute_error
        real(c_double) :: variance_observed, variance_simulated, covariance, count_real, delta
        integer :: position
        status = finish(invalid_size, 'Count must be between 1 and 10000000', error_pointer, capacity)
        if (count < 1 .or. count > 10000000_c_size_t) return
        status = finish(null_pointer, 'Metric input and output pointers are required', error_pointer, capacity)
        if (.not. c_associated(observed_pointer) .or. .not. c_associated(simulated_pointer) .or. &
            .not. c_associated(values_pointer) .or. .not. c_associated(mask_pointer)) return
        call c_f_pointer(observed_pointer, observed, [int(count)])
        call c_f_pointer(simulated_pointer, simulated, [int(count)])
        call c_f_pointer(values_pointer, values, [8])
        call c_f_pointer(mask_pointer, valid_mask)
        values = ieee_value(0.0_c_double, ieee_quiet_nan)
        valid_mask = 0
        status = finish(nonfinite, 'Metrics require finite paired values; no implicit missing mask', error_pointer, capacity)
        if (.not. all(ieee_is_finite(observed)) .or. .not. all(ieee_is_finite(simulated))) return
        count_real = real(count, c_double)
        mean_observed = sum(observed / count_real)
        mean_simulated = sum(simulated / count_real)
        if (all(observed == observed(1))) mean_observed = observed(1)
        if (all(simulated == simulated(1))) mean_simulated = simulated(1)
        sum_squared_error = 0
        sum_absolute_error = 0
        variance_observed = 0
        variance_simulated = 0
        covariance = 0
        do position = 1, int(count)
            delta = simulated(position) - observed(position)
            sum_squared_error = sum_squared_error + delta * delta
            sum_absolute_error = sum_absolute_error + abs(delta)
            variance_observed = variance_observed + (observed(position) - mean_observed)**2
            variance_simulated = variance_simulated + (simulated(position) - mean_simulated)**2
            covariance = covariance + (observed(position) - mean_observed) * (simulated(position) - mean_simulated)
        end do
        if (.not. all(ieee_is_finite([mean_observed, mean_simulated, sum_squared_error, sum_absolute_error, &
            variance_observed, variance_simulated, covariance]))) return
        values(3) = sqrt(sum_squared_error / count_real)
        values(4) = sum_absolute_error / count_real
        valid_mask = ibset(ibset(valid_mask, 2), 3)
        if (variance_observed > 0) then
            values(1) = 1 - sum_squared_error / variance_observed
            values(7) = sqrt(variance_simulated) / sqrt(variance_observed)
            valid_mask = ibset(ibset(valid_mask, 0), 6)
        end if
        if (mean_observed /= 0) then
            values(8) = mean_simulated / mean_observed
            values(5) = 100 * (mean_simulated - mean_observed) / mean_observed
            valid_mask = ibset(ibset(valid_mask, 7), 4)
        end if
        if (variance_observed > 0 .and. variance_simulated > 0) then
            values(6) = max(-1.0_c_double, min(1.0_c_double, &
                covariance / sqrt(variance_observed) / sqrt(variance_simulated)))
            valid_mask = ibset(valid_mask, 5)
            if (mean_observed /= 0) then
                values(2) = 1 - sqrt((values(6) - 1)**2 + (values(7) - 1)**2 + (values(8) - 1)**2)
                valid_mask = ibset(valid_mask, 1)
            end if
        end if
        do position = 1, 8
            if (btest(valid_mask, position - 1)) then
                if (.not. ieee_is_finite(values(position))) then
                    valid_mask = 0
                    return
                end if
            end if
        end do
        status = finish(ok, '', error_pointer, capacity)
    end function

    function gh_de_minimize(options_pointer, lower_pointer, upper_pointer, initial_pointer, &
        callback_pointer, context, best_pointer, result_pointer, error_pointer, capacity) &
        bind(C, name='gh_de_minimize') result(status)
        type(c_ptr), value :: options_pointer, lower_pointer, upper_pointer, initial_pointer
        type(c_ptr), value :: context, best_pointer, result_pointer, error_pointer
        type(c_funptr), value :: callback_pointer
        integer(c_size_t), value :: capacity
        integer(c_int) :: status
        type(de_options), pointer :: options
        type(de_result), pointer :: result
        real(c_double), pointer :: lower(:), upper(:), initial(:), best(:)
        procedure(objective_callback), pointer :: objective
        real(c_double), allocatable :: population(:, :), next_population(:, :), costs(:), next_costs(:), trial(:)
        integer(c_int64_t) :: state
        integer :: dimensions, population_size, member, coordinate, first, second, third, forced
        integer :: allocation_status, best_location, feasible_count
        real(c_double) :: cost, uniform, mutant
        status = finish(null_pointer, 'DE requires options, bounds, callback, best and result', error_pointer, capacity)
        if (.not. c_associated(options_pointer) .or. .not. c_associated(lower_pointer) .or. &
            .not. c_associated(upper_pointer) .or. .not. c_associated(callback_pointer) .or. &
            .not. c_associated(best_pointer) .or. .not. c_associated(result_pointer)) return
        call c_f_pointer(options_pointer, options)
        call c_f_pointer(result_pointer, result)
        result = de_result(0, 0, options%seed, 0, ieee_value(0.0_c_double, ieee_quiet_nan))
        dimensions = options%dimensions
        population_size = options%population_size
        status = finish(invalid_size, 'DE dimensions 1..256, population 4..10000, budget population..100000000', &
            error_pointer, capacity)
        if (dimensions < 1 .or. dimensions > 256 .or. population_size < 4 .or. population_size > 10000) return
        if (options%max_evaluations < population_size .or. options%max_evaluations > 100000000) return
        status = finish(invalid, 'DE requires seed 1..2147483646, finite 0<F<=2 and 0<=CR<=1', error_pointer, capacity)
        if (options%seed < 1 .or. int(options%seed, c_int64_t) >= rng_modulus) return
        if (.not. all(ieee_is_finite([options%mutation_factor, options%crossover_probability]))) return
        if (options%mutation_factor <= 0 .or. options%mutation_factor > 2 .or. &
            options%crossover_probability < 0 .or. options%crossover_probability > 1) return
        call c_f_pointer(lower_pointer, lower, [dimensions])
        call c_f_pointer(upper_pointer, upper, [dimensions])
        call c_f_pointer(best_pointer, best, [dimensions])
        status = finish(invalid, 'DE bounds and optional initial vector must be finite and ordered', error_pointer, capacity)
        if (.not. all(ieee_is_finite(lower)) .or. .not. all(ieee_is_finite(upper))) return
        if (any(upper < lower) .or. .not. all(ieee_is_finite(upper - lower))) return
        if (c_associated(initial_pointer)) then
            call c_f_pointer(initial_pointer, initial, [dimensions])
            if (.not. all(ieee_is_finite(initial))) return
            if (any(initial < lower) .or. any(initial > upper)) return
        end if
        allocate(population(dimensions, population_size), next_population(dimensions, population_size), &
            costs(population_size), next_costs(population_size), trial(dimensions), stat=allocation_status)
        status = finish(allocation_failed, 'Unable to allocate DE population', error_pointer, capacity)
        if (allocation_status /= 0) return
        call c_f_procpointer(callback_pointer, objective)
        state = options%seed
        feasible_count = 0
        do member = 1, population_size
            do coordinate = 1, dimensions
                uniform = rng_next(state)
                population(coordinate, member) = lower(coordinate) + uniform * (upper(coordinate) - lower(coordinate))
            end do
            if (member == 1 .and. c_associated(initial_pointer)) population(:, member) = initial
            cost = objective(options%dimensions, population(:, member), context)
            result%evaluations = result%evaluations + 1
            costs(member) = ieee_value(0.0_c_double, ieee_positive_inf)
            if (ieee_is_finite(cost)) then
                feasible_count = feasible_count + 1
                costs(member) = cost
            end if
        end do
        result%final_seed = int(state, c_int)
        status = finish(no_feasible, 'All initial candidates returned nonfinite costs', error_pointer, capacity)
        if (feasible_count == 0) return
        do while (result%evaluations < options%max_evaluations)
            next_population = population
            next_costs = costs
            do member = 1, population_size
                do
                    first = rng_index(state, population_size)
                    if (first /= member) exit
                end do
                do
                    second = rng_index(state, population_size)
                    if (second /= member .and. second /= first) exit
                end do
                do
                    third = rng_index(state, population_size)
                    if (third /= member .and. third /= first .and. third /= second) exit
                end do
                forced = rng_index(state, dimensions)
                trial = population(:, member)
                do coordinate = 1, dimensions
                    uniform = rng_next(state)
                    if (uniform <= options%crossover_probability .or. coordinate == forced) then
                        mutant = population(coordinate, first) + options%mutation_factor * &
                            (population(coordinate, second) - population(coordinate, third))
                        if (.not. ieee_is_finite(mutant)) then
                            mutant = lower(coordinate) + rng_next(state) * (upper(coordinate) - lower(coordinate))
                        else if (mutant < lower(coordinate) .or. mutant > upper(coordinate)) then
                            mutant = lower(coordinate) + rng_next(state) * (upper(coordinate) - lower(coordinate))
                        end if
                        trial(coordinate) = mutant
                    end if
                end do
                cost = objective(options%dimensions, trial, context)
                result%evaluations = result%evaluations + 1
                if (ieee_is_finite(cost)) then
                    if (cost <= costs(member)) then
                        next_population(:, member) = trial
                        next_costs(member) = cost
                    end if
                end if
                if (result%evaluations == options%max_evaluations) exit
            end do
            if (member >= population_size) result%completed_generations = result%completed_generations + 1
            population = next_population
            costs = next_costs
        end do
        best_location = minloc(costs, dim=1)
        best = population(:, best_location)
        result%best_cost = costs(best_location)
        result%final_seed = int(state, c_int)
        result%stop_reason = 1
        status = finish(ok, '', error_pointer, capacity)
    end function
end module
