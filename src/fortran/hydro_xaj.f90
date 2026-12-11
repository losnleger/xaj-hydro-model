module hydro_xaj
    use hydro_physics
    implicit none
    integer, parameter :: parameter_count = 14, state_count = 8, diagnostic_count = 10
contains
    function check_configuration(parameters, state) result(status)
        real(c_double), intent(in) :: parameters(parameter_count), state(state_count)
        integer(c_int) :: status
        status = nonfinite
        if (.not. all(ieee_is_finite(parameters)) .or. .not. all(ieee_is_finite(state))) return
        status = invalid
        if (parameters(1) <= 0 .or. parameters(2) <= 0) return
        if (parameters(3) < 0 .or. parameters(3) >= 1) return
        if (any(parameters(4:6) <= 0) .or. parameters(7) < 0 .or. parameters(7) > 1) return
        if (parameters(8) <= 0 .or. parameters(9) <= 0) return
        if (any(parameters(10:11) < 0) .or. sum(parameters(10:11)) <= 0 .or. &
            sum(parameters(10:11)) >= 1) return
        if (any(parameters(12:14) < 0) .or. any(parameters(12:14) >= 1)) return
        if (any(state < 0) .or. any(state(1:3) > parameters(4:6))) return
        if (state(5) > 1 .or. state(4) > state(5) * parameters(8)) return
        status = nonfinite
        if (.not. ieee_is_finite(sum(parameters(4:6)))) return
        if (.not. ieee_is_finite(sum(state))) return
        status = ok
    end function

    function tension_step(parameters, precipitation, pet, state, evaporation, runoff) result(status)
        real(c_double), intent(in) :: parameters(parameter_count), precipitation, pet
        real(c_double), intent(inout) :: state(state_count)
        real(c_double), intent(out) :: evaporation, runoff
        real(c_double), target :: answer(2)
        real(c_double) :: demand, deficit, evap_upper, evap_lower, evap_deep, addition, transfer
        real(c_double) :: net_rain, total_capacity
        integer(c_int) :: status
        demand = parameters(1) * pet
        status = nonfinite
        if (.not. ieee_is_finite(demand)) return
        net_rain = precipitation - demand
        runoff = 0
        if (net_rain > 0) then
            total_capacity = sum(parameters(4:6))
            status = gh_xaj_runoff(net_rain, total_capacity, sum(state(1:3)), parameters(2), &
                0.0_c_double, c_loc(answer), c_null_ptr, 0_c_size_t)
            if (status /= ok) return
            runoff = answer(1)
            addition = net_rain - runoff
            transfer = min(addition, parameters(4) - state(1))
            state(1) = state(1) + transfer
            addition = addition - transfer
            transfer = min(addition, parameters(5) - state(2))
            state(2) = state(2) + transfer
            addition = addition - transfer
            state(3) = min(parameters(6), state(3) + addition)
            evaporation = demand
        else
            evap_upper = min(demand, state(1) + precipitation)
            deficit = demand - evap_upper
            evap_lower = 0
            evap_deep = 0
            if (deficit > 0) then
                if (state(2) > parameters(7) * parameters(5)) then
                    evap_lower = min(state(2), deficit * state(2) / parameters(5))
                else
                    evap_lower = min(state(2), parameters(7) * deficit)
                    evap_deep = min(state(3), max(0.0_c_double, parameters(7) * deficit - evap_lower))
                end if
            end if
            state(1) = max(0.0_c_double, state(1) + precipitation - evap_upper)
            state(2) = state(2) - evap_lower
            state(3) = state(3) - evap_deep
            evaporation = evap_upper + evap_lower + evap_deep
        end if
        status = ok
    end function

    function source_step(parameters, net_rain, runoff, state, flows, overflow) result(status)
        real(c_double), intent(in) :: parameters(parameter_count), net_rain, runoff
        real(c_double), intent(inout) :: state(state_count)
        real(c_double), intent(out) :: flows(3), overflow
        real(c_double), target :: answer(2)
        real(c_double) :: fraction, free_storage, capacity_free, coefficient_sum, sub_release
        real(c_double) :: sub_inter, sub_ground, sub_rain, intermediate, interflow, groundwater
        integer :: segments, segment
        integer(c_int) :: status
        flows = 0
        overflow = 0
        fraction = state(5)
        free_storage = state(4)
        capacity_free = parameters(8)
        coefficient_sum = sum(parameters(10:11))
        status = invalid_size
        if (net_rain > 1000000.0_c_double) return
        if (runoff > 0) then
            fraction = runoff / net_rain
            overflow = max(0.0_c_double, free_storage - fraction * capacity_free)
            free_storage = free_storage - overflow
            flows(1) = overflow
            segments = int(net_rain / 5) + 1
            sub_release = 1 - (1 - coefficient_sum)**(1.0_c_double / segments)
            sub_inter = sub_release * parameters(10) / coefficient_sum
            sub_ground = sub_release * parameters(11) / coefficient_sum
            sub_rain = net_rain / segments
            do segment = 1, segments
                status = gh_xaj_runoff(sub_rain, capacity_free, &
                    min(capacity_free, free_storage / fraction), parameters(9), 0.0_c_double, &
                    c_loc(answer), c_null_ptr, 0_c_size_t)
                if (status /= ok) return
                flows(1) = flows(1) + answer(1) * fraction
                intermediate = answer(2) * fraction
                interflow = sub_inter * intermediate
                groundwater = sub_ground * intermediate
                flows(2) = flows(2) + interflow
                flows(3) = flows(3) + groundwater
                free_storage = intermediate - interflow - groundwater
            end do
        else
            flows(2) = parameters(10) * free_storage
            flows(3) = parameters(11) * free_storage
            free_storage = free_storage - flows(2) - flows(3)
        end if
        state(4) = free_storage
        state(5) = fraction
        status = ok
    end function

    function daily_step(parameters, area, precipitation, pet, state, diagnostics) result(status)
        real(c_double), intent(in) :: parameters(parameter_count), area, precipitation, pet
        real(c_double), intent(inout) :: state(state_count)
        real(c_double), intent(out) :: diagnostics(diagnostic_count)
        real(c_double) :: old_tension, old_free, old_total, new_total, pervious, demand, net_rain
        real(c_double) :: evaporation, runoff, overflow, flows(3), routed(3), available(3)
        real(c_double) :: tension_residual, source_residual, total_residual, tolerance
        integer(c_int) :: status
        pervious = 1 - parameters(3)
        old_tension = sum(state(1:3))
        old_free = state(4)
        old_total = pervious * (old_tension + old_free) + sum(state(6:8))
        demand = parameters(1) * pet
        net_rain = max(0.0_c_double, precipitation - demand)
        status = tension_step(parameters, precipitation, pet, state, evaporation, runoff)
        if (status /= ok) return
        tension_residual = pervious * (precipitation - evaporation - runoff - sum(state(1:3)) + old_tension)
        status = source_step(parameters, net_rain, runoff, state, flows, overflow)
        if (status /= ok) return
        source_residual = pervious * (runoff - sum(flows) - state(4) + old_free)
        flows = pervious * flows
        flows(1) = flows(1) + parameters(3) * net_rain
        available = state(6:8) + flows
        routed = (1 - parameters(12:14)) * available
        state(6:8) = parameters(12:14) * available
        evaporation = pervious * evaporation + parameters(3) * min(precipitation, demand)
        new_total = pervious * (sum(state(1:3)) + state(4)) + sum(state(6:8))
        total_residual = precipitation - evaporation - sum(routed) - new_total + old_total
        diagnostics = [sum(routed) * (area / 86.4_c_double), evaporation, &
            pervious * runoff + parameters(3) * net_rain, flows, pervious * overflow, &
            tension_residual, source_residual, total_residual]
        status = nonfinite
        if (.not. all(ieee_is_finite(diagnostics)) .or. .not. all(ieee_is_finite(state))) return
        status = invalid
        tolerance = 1e-8_c_double * max(1.0_c_double, precipitation, demand, old_total, new_total)
        if (any(abs(diagnostics(8:10)) > tolerance)) return
        status = check_configuration(parameters, state)
    end function

    function gh_xaj_daily(count, supplied_parameter_count, parameters_pointer, area, precipitation_pointer, &
        pet_pointer, supplied_state_count, initial_pointer, final_pointer, supplied_output_count, output_pointer, &
        error_pointer, capacity) bind(C, name='gh_xaj_daily') result(status)
        integer(c_size_t), value :: count, supplied_parameter_count, supplied_state_count, supplied_output_count, capacity
        type(c_ptr), value :: parameters_pointer, precipitation_pointer, pet_pointer, initial_pointer
        type(c_ptr), value :: final_pointer, output_pointer, error_pointer
        real(c_double), value :: area
        real(c_double), pointer :: parameters(:), precipitation(:), pet(:), initial(:), final(:), output(:, :)
        real(c_double) :: state(state_count), diagnostics(diagnostic_count)
        integer :: position
        integer(c_int) :: status
        character(len=160) :: message
        status = finish(invalid_size, 'Daily XAJ requires 1..1000000 steps, 14 parameters, 8 states and 10*n outputs', &
            error_pointer, capacity)
        if (count < 1 .or. count > 1000000_c_size_t) return
        if (supplied_parameter_count /= parameter_count .or. supplied_state_count /= state_count .or. &
            supplied_output_count /= diagnostic_count * count) return
        status = finish(null_pointer, 'Daily XAJ requires all input, final state and output pointers', error_pointer, capacity)
        if (.not. c_associated(parameters_pointer) .or. .not. c_associated(precipitation_pointer) .or. &
            .not. c_associated(pet_pointer) .or. .not. c_associated(initial_pointer) .or. &
            .not. c_associated(final_pointer) .or. .not. c_associated(output_pointer)) return
        status = finish(invalid, 'Area must be finite and positive, in km2', error_pointer, capacity)
        if (.not. ieee_is_finite(area) .or. area <= 0) return
        call c_f_pointer(parameters_pointer, parameters, [parameter_count])
        call c_f_pointer(initial_pointer, initial, [state_count])
        call c_f_pointer(final_pointer, final, [state_count])
        call c_f_pointer(precipitation_pointer, precipitation, [int(count)])
        call c_f_pointer(pet_pointer, pet, [int(count)])
        call c_f_pointer(output_pointer, output, [diagnostic_count, int(count)])
        status = check_configuration(parameters, initial)
        if (status /= ok) then
            status = finish(status, 'Invalid daily XAJ parameters or initial state; see versioned layout', error_pointer, capacity)
            return
        end if
        status = finish(nonfinite, 'Daily forcing must be finite; no implicit missing values', error_pointer, capacity)
        if (.not. all(ieee_is_finite(precipitation)) .or. .not. all(ieee_is_finite(pet))) return
        status = finish(invalid, 'Daily precipitation and PET must be nonnegative', error_pointer, capacity)
        if (any(precipitation < 0) .or. any(pet < 0)) return
        state = initial
        do position = 1, int(count)
            status = daily_step(parameters, area, precipitation(position), pet(position), state, diagnostics)
            if (status /= ok) then
                write(message, '(A,I0,A,I0)') 'Daily XAJ failed at zero-based step ', position - 1, '; status ', status
                status = finish(status, trim(message), error_pointer, capacity)
                return
            end if
            output(:, position) = diagnostics
        end do
        final = state
        status = finish(ok, '', error_pointer, capacity)
    end function
end module
