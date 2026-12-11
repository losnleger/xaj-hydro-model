module hydro_physics
    use hydro_common
    implicit none
contains
    function gh_oudin_daily(day_of_year, latitude_deg, temperature_c, latent_heat, output_pointer, &
        error_pointer, capacity) bind(C, name='gh_oudin_daily') result(status)
        integer(c_int), value :: day_of_year
        real(c_double), value :: latitude_deg, temperature_c, latent_heat
        type(c_ptr), value :: output_pointer, error_pointer
        integer(c_size_t), value :: capacity
        integer(c_int) :: status
        real(c_double), pointer :: output(:)
        real(c_double) :: pi, latitude, distance, declination, sunset, radiation, pet
        status = finish(null_pointer, 'Radiation and PET output requires two doubles', error_pointer, capacity)
        if (.not. c_associated(output_pointer)) return
        status = finish(nonfinite, 'PET arguments must be finite', error_pointer, capacity)
        if (.not. all(ieee_is_finite([latitude_deg, temperature_c, latent_heat]))) return
        status = finish(invalid, 'Requires J=1..366, latitude within +/-55 degrees and latent heat >0', &
            error_pointer, capacity)
        if (day_of_year < 1 .or. day_of_year > 366 .or. abs(latitude_deg) > 55 .or. latent_heat <= 0) return
        pi = acos(-1.0_c_double)
        latitude = latitude_deg * pi / 180
        distance = 1 + 0.033_c_double * cos(2 * pi * day_of_year / 365)
        declination = 0.409_c_double * sin(2 * pi * day_of_year / 365 - 1.39_c_double)
        sunset = acos(max(-1.0_c_double, min(1.0_c_double, -tan(latitude) * tan(declination))))
        radiation = 24 * 60 / pi * 0.0820_c_double * distance * &
            (sunset * sin(latitude) * sin(declination) + cos(latitude) * cos(declination) * sin(sunset))
        pet = radiation / latent_heat * max(temperature_c + 5, 0.0_c_double) / 100
        status = finish(nonfinite, 'PET calculation overflow', error_pointer, capacity)
        if (.not. all(ieee_is_finite([radiation, pet]))) return
        call c_f_pointer(output_pointer, output, [2])
        output = [radiation, pet]
        status = finish(ok, '', error_pointer, capacity)
    end function

    function interpolate(count, axis, values, query, answer) result(status)
        integer, intent(in) :: count
        real(c_double), intent(in) :: axis(count), values(count), query
        real(c_double), intent(out) :: answer
        integer(c_int) :: status
        integer :: position
        status = nonfinite
        if (.not. all(ieee_is_finite(axis)) .or. .not. all(ieee_is_finite(values)) .or. &
            .not. ieee_is_finite(query)) return
        status = invalid
        if (any(axis(2:) <= axis(:count - 1)) .or. any(values(2:) <= values(:count - 1))) return
        status = nonfinite
        if (.not. all(ieee_is_finite(axis(2:) - axis(:count - 1)))) return
        if (.not. all(ieee_is_finite(values(2:) - values(:count - 1)))) return
        status = out_of_range
        if (query < axis(1) .or. query > axis(count)) return
        if (query == axis(count)) then
            answer = values(count)
        else
            do position = 1, count - 1
                if (query >= axis(position) .and. query <= axis(position + 1)) then
                    answer = values(position) + (query - axis(position)) / &
                        (axis(position + 1) - axis(position)) * (values(position + 1) - values(position))
                    exit
                end if
            end do
        end if
        status = nonfinite
        if (.not. ieee_is_finite(answer)) return
        status = ok
    end function

    function gh_curve_lookup(count, axis_pointer, values_pointer, query, answer_pointer, &
        error_pointer, capacity) bind(C, name='gh_curve_lookup') result(status)
        integer(c_size_t), value :: count, capacity
        type(c_ptr), value :: axis_pointer, values_pointer, answer_pointer, error_pointer
        real(c_double), value :: query
        integer(c_int) :: status
        real(c_double), pointer :: axis(:), values(:), answer
        real(c_double) :: interpolated
        status = finish(invalid_size, 'Curve requires 2..1000000 points', error_pointer, capacity)
        if (count < 2 .or. count > 1000000_c_size_t) return
        status = finish(null_pointer, 'Curve pointers are required', error_pointer, capacity)
        if (.not. c_associated(axis_pointer) .or. .not. c_associated(values_pointer) .or. &
            .not. c_associated(answer_pointer)) return
        call c_f_pointer(axis_pointer, axis, [int(count)])
        call c_f_pointer(values_pointer, values, [int(count)])
        status = interpolate(int(count), axis, values, query, interpolated)
        if (status /= ok) then
            status = finish(status, 'Curve requires finite strictly increasing axes and an in-range query', &
                error_pointer, capacity)
            return
        end if
        call c_f_pointer(answer_pointer, answer)
        answer = interpolated
        status = finish(ok, '', error_pointer, capacity)
    end function

    function gh_reservoir_step(count, levels_pointer, volumes_pointer, initial_level, inflow, outflow, &
        other_net_volume, dt, output_pointer, error_pointer, capacity) bind(C, name='gh_reservoir_step') result(status)
        integer(c_size_t), value :: count, capacity
        type(c_ptr), value :: levels_pointer, volumes_pointer, output_pointer, error_pointer
        real(c_double), value :: initial_level, inflow, outflow, other_net_volume, dt
        integer(c_int) :: status
        real(c_double), pointer :: levels(:), volumes(:), output(:)
        real(c_double) :: initial_volume, final_volume, final_level, net_volume
        status = finish(invalid_size, 'Reservoir curve requires 2..1000000 points', error_pointer, capacity)
        if (count < 2 .or. count > 1000000_c_size_t) return
        status = finish(null_pointer, 'Reservoir requires curve and four-double output pointers', error_pointer, capacity)
        if (.not. c_associated(levels_pointer) .or. .not. c_associated(volumes_pointer) .or. &
            .not. c_associated(output_pointer)) return
        status = finish(nonfinite, 'Reservoir arguments must be finite', error_pointer, capacity)
        if (.not. all(ieee_is_finite([initial_level, inflow, outflow, other_net_volume, dt]))) return
        status = finish(invalid, 'Reservoir requires dt>0 and nonnegative mean flows', error_pointer, capacity)
        if (dt <= 0 .or. inflow < 0 .or. outflow < 0) return
        call c_f_pointer(levels_pointer, levels, [int(count)])
        call c_f_pointer(volumes_pointer, volumes, [int(count)])
        if (any(volumes < 0)) return
        status = interpolate(int(count), levels, volumes, initial_level, initial_volume)
        if (status /= ok) then
            status = finish(status, 'Invalid curve or initial level outside curve', error_pointer, capacity)
            return
        end if
        net_volume = (inflow - outflow) * dt + other_net_volume
        final_volume = initial_volume + net_volume
        status = interpolate(int(count), volumes, levels, final_volume, final_level)
        if (status /= ok) then
            status = finish(status, 'Storage outside curve or invalid balance; release cannot be satisfied', &
                error_pointer, capacity)
            return
        end if
        call c_f_pointer(output_pointer, output, [4])
        output = [initial_volume, final_level, final_volume, final_volume - initial_volume - net_volume]
        status = finish(ok, '', error_pointer, capacity)
    end function

    function gh_xaj_runoff(precipitation, mean_capacity, storage, shape_b, impervious, output_pointer, &
        error_pointer, capacity) bind(C, name='gh_xaj_runoff') result(status)
        real(c_double), value :: precipitation, mean_capacity, storage, shape_b, impervious
        type(c_ptr), value :: output_pointer, error_pointer
        integer(c_size_t), value :: capacity
        integer(c_int) :: status
        real(c_double), pointer :: output(:)
        real(c_double) :: maximum_capacity, capacity_threshold, runoff, storage_after, roundoff_tolerance
        status = finish(null_pointer, 'XAJ runoff output requires two doubles', error_pointer, capacity)
        if (.not. c_associated(output_pointer)) return
        status = finish(nonfinite, 'XAJ runoff arguments must be finite', error_pointer, capacity)
        if (.not. all(ieee_is_finite([precipitation, mean_capacity, storage, shape_b, impervious]))) return
        status = finish(invalid, 'Requires P>=0, WM>0, 0<=W<=WM, b>0, 0<=imp<1', error_pointer, capacity)
        if (precipitation < 0 .or. mean_capacity <= 0 .or. storage < 0 .or. storage > mean_capacity .or. &
            shape_b <= 0 .or. impervious < 0 .or. impervious >= 1) return
        maximum_capacity = mean_capacity * (1 + shape_b) / (1 - impervious)
        status = finish(nonfinite, 'XAJ capacity calculation overflow', error_pointer, capacity)
        if (.not. ieee_is_finite(maximum_capacity)) return
        capacity_threshold = maximum_capacity * (1 - (1 - storage / mean_capacity)**(1 / (1 + shape_b)))
        if (precipitation == 0) then
            runoff = 0
        else if (capacity_threshold + precipitation >= maximum_capacity) then
            runoff = precipitation - (mean_capacity - storage)
        else
            runoff = precipitation - mean_capacity + storage + mean_capacity * &
                (1 - (capacity_threshold + precipitation) / maximum_capacity)**(1 + shape_b)
        end if
        status = finish(nonfinite, 'XAJ runoff calculation overflow', error_pointer, capacity)
        if (.not. ieee_is_finite(runoff)) return
        roundoff_tolerance = 1e-10_c_double * max(1.0_c_double, mean_capacity, precipitation)
        status = finish(invalid, 'XAJ runoff violated physical bounds beyond roundoff', error_pointer, capacity)
        if (runoff < -roundoff_tolerance .or. runoff > precipitation + roundoff_tolerance) return
        runoff = max(0.0_c_double, min(precipitation, runoff))
        storage_after = storage + precipitation - runoff
        if (storage_after < -roundoff_tolerance .or. storage_after > mean_capacity + roundoff_tolerance) return
        storage_after = max(0.0_c_double, min(mean_capacity, storage_after))
        call c_f_pointer(output_pointer, output, [2])
        output = [runoff, storage_after]
        status = finish(ok, '', error_pointer, capacity)
    end function
end module
