module hydro_hourly
    use hydro_xaj
    implicit none
contains
    function gh_xaj_hourly(count, supplied_parameter_count, parameters_pointer, area, precipitation_pointer, &
        pet_pointer, supplied_state_count, initial_pointer, final_pointer, supplied_output_count, output_pointer, &
        error_pointer, capacity) bind(C, name='gh_xaj_hourly') result(status)
        integer(c_size_t), value :: count, supplied_parameter_count, supplied_state_count, supplied_output_count, capacity
        type(c_ptr), value :: parameters_pointer, precipitation_pointer, pet_pointer, initial_pointer
        type(c_ptr), value :: final_pointer, output_pointer, error_pointer
        real(c_double), value :: area
        real(c_double), pointer :: parameters(:), initial(:), output(:, :)
        real(c_double), target :: hourly_parameters(parameter_count)
        real(c_double) :: daily_release, hourly_release, retention_root, geometric_sum
        integer :: exponent
        integer(c_int) :: status
        status = finish(invalid_size, 'Hourly XAJ requires 14 daily parameters and 8 inventory states', error_pointer, capacity)
        if (supplied_parameter_count /= parameter_count .or. supplied_state_count /= state_count) return
        status = finish(null_pointer, 'Hourly XAJ requires parameter and initial state pointers', error_pointer, capacity)
        if (.not. c_associated(parameters_pointer) .or. .not. c_associated(initial_pointer)) return
        call c_f_pointer(parameters_pointer, parameters, [parameter_count])
        call c_f_pointer(initial_pointer, initial, [state_count])
        status = check_configuration(parameters, initial)
        if (status /= ok) then
            status = finish(status, 'Invalid daily parameters or inventory state for hourly adaptation', error_pointer, capacity)
            return
        end if
        hourly_parameters = parameters
        daily_release = sum(parameters(10:11))
        retention_root = (1 - daily_release)**(1.0_c_double / 24)
        geometric_sum = 0
        do exponent = 0, 23
            geometric_sum = geometric_sum + retention_root**exponent
        end do
        hourly_release = daily_release / geometric_sum
        hourly_parameters(10:11) = hourly_release * parameters(10:11) / daily_release
        hourly_parameters(12:14) = parameters(12:14)**(1.0_c_double / 24)
        if (sum(hourly_parameters(10:11)) <= 0 .or. any(hourly_parameters(12:14) >= 1)) then
            status = finish(out_of_range, 'Hourly decay is not representable in double precision; daily parameters unchanged', &
                error_pointer, capacity)
            return
        end if
        status = gh_xaj_daily(count, supplied_parameter_count, c_loc(hourly_parameters), area, precipitation_pointer, &
            pet_pointer, supplied_state_count, initial_pointer, final_pointer, supplied_output_count, output_pointer, &
            error_pointer, capacity)
        if (status /= ok) return
        call c_f_pointer(output_pointer, output, [diagnostic_count, int(count)])
        output(1, :) = output(1, :) * 24
        if (.not. all(ieee_is_finite(output(1, :)))) &
            status = finish(nonfinite, 'Hourly discharge conversion overflow', error_pointer, capacity)
    end function
end module
