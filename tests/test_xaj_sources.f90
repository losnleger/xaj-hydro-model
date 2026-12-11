program test_xaj_sources
    use hydro_xaj
    implicit none
    real(c_double) :: parameters(14), state(8), flows(3), overflow
    real(c_double) :: rainfall(4), runoff(4), previous, residual
    integer(c_int) :: status
    integer :: position
    parameters = [1.0_c_double, 0.3_c_double, 0.0_c_double, 15.0_c_double, 85.0_c_double, 20.0_c_double, &
        0.14_c_double, 20.0_c_double, 1.5_c_double, 0.35_c_double, 0.35_c_double, &
        0.2_c_double, 0.7_c_double, 0.985_c_double]
    state = [0.0_c_double, 0.0_c_double, 0.0_c_double, 0.0_c_double, 0.05_c_double, &
        0.0_c_double, 0.0_c_double, 0.0_c_double]
    rainfall = [50.0_c_double, 5.0_c_double, 0.0_c_double, 0.0_c_double]
    runoff = [15.0_c_double, 1.0_c_double, 0.0_c_double, 0.0_c_double]
    do position = 1, 4
        previous = state(4)
        status = source_step(parameters, rainfall(position), runoff(position), state, flows, overflow)
        residual = runoff(position) - sum(flows) - state(4) + previous
        if (status /= ok .or. abs(residual) > 1e-10_c_double) stop 1
        if (any(flows < 0.0_c_double) .or. state(4) < 0.0_c_double) stop 1
        if (state(4) > state(5) * parameters(8) + 1e-10_c_double) stop 1
    end do
    print *, 'Synthetic free-water source conservation, positivity and capacity checks passed'
end program
