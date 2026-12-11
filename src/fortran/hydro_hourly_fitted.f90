module hydro_hourly_fitted
    use hydro_xaj
    implicit none
contains
    function gh_xaj_hourly_native(count, supplied_parameter_count, parameters_pointer, area, precipitation_pointer, &
        pet_pointer, supplied_state_count, initial_pointer, final_pointer, supplied_output_count, output_pointer, &
        error_pointer, capacity) bind(C, name='gh_xaj_hourly_native') result(status)
        integer(c_size_t), value :: count, supplied_parameter_count, supplied_state_count, supplied_output_count, capacity
        type(c_ptr), value :: parameters_pointer, precipitation_pointer, pet_pointer, initial_pointer
        type(c_ptr), value :: final_pointer, output_pointer, error_pointer
        real(c_double), value :: area
        real(c_double), pointer :: output(:, :)
        integer(c_int) :: status
        status = gh_xaj_daily(count, supplied_parameter_count, parameters_pointer, area, precipitation_pointer, &
            pet_pointer, supplied_state_count, initial_pointer, final_pointer, supplied_output_count, output_pointer, &
            error_pointer, capacity)
        if (status /= ok) return
        call c_f_pointer(output_pointer, output, [diagnostic_count, int(count)])
        output(1, :) = output(1, :) * 24
        if (.not. all(ieee_is_finite(output(1, :)))) &
            status = finish(nonfinite, 'Native hourly discharge conversion overflow', error_pointer, capacity)
    end function
end module
