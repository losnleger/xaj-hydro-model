module hydro_common
    use iso_c_binding
    use, intrinsic :: ieee_arithmetic
    implicit none
    integer(c_int), parameter :: ok = 0, invalid = 1, null_pointer = 2, invalid_size = 3
    integer(c_int), parameter :: nonfinite = 4, no_feasible = 5, out_of_range = 6, allocation_failed = 7
    integer(c_int64_t), parameter :: rng_modulus = 2147483647_c_int64_t
contains
    function finish(code, message, error_pointer, capacity) result(status)
        integer(c_int), intent(in) :: code
        character(len=*), intent(in) :: message
        type(c_ptr), value :: error_pointer
        integer(c_size_t), value :: capacity
        integer(c_int) :: status
        character(kind=c_char), pointer :: buffer(:)
        integer :: position, length
        status = code
        if (.not. c_associated(error_pointer) .or. capacity == 0) return
        length = int(min(capacity - 1, int(len_trim(message), c_size_t)))
        call c_f_pointer(error_pointer, buffer, [length + 1])
        do position = 1, length
            buffer(position) = message(position:position)
        end do
        buffer(length + 1) = c_null_char
    end function

    function rng_next(state) result(uniform)
        integer(c_int64_t), intent(inout) :: state
        real(c_double) :: uniform
        state = modulo(16807_c_int64_t * state, rng_modulus)
        uniform = real(state, c_double) / real(rng_modulus, c_double)
    end function

    function rng_index(state, count) result(index)
        integer(c_int64_t), intent(inout) :: state
        integer, intent(in) :: count
        integer :: index
        index = 1 + int(rng_next(state) * real(count, c_double))
    end function

    function gh_abi_version() bind(C, name='gh_abi_version') result(version)
        integer(c_int) :: version
        version = 1
    end function

    function gh_rng_sequence(seed, count, output_pointer, error_pointer, capacity) &
        bind(C, name='gh_rng_sequence') result(status)
        integer(c_int), value :: seed
        integer(c_size_t), value :: count, capacity
        type(c_ptr), value :: output_pointer, error_pointer
        integer(c_int) :: status
        integer(c_int), pointer :: output(:)
        integer(c_int64_t) :: state
        integer :: position
        real(c_double) :: uniform
        status = finish(invalid, 'Seed must be between 1 and 2147483646', error_pointer, capacity)
        if (seed < 1 .or. int(seed, c_int64_t) >= rng_modulus) return
        status = finish(invalid_size, 'Count must be between 1 and 10000000', error_pointer, capacity)
        if (count < 1 .or. count > 10000000_c_size_t) return
        status = finish(null_pointer, 'Output pointer is required', error_pointer, capacity)
        if (.not. c_associated(output_pointer)) return
        call c_f_pointer(output_pointer, output, [int(count)])
        state = seed
        do position = 1, int(count)
            uniform = rng_next(state)
            output(position) = int(state, c_int)
        end do
        status = finish(ok, '', error_pointer, capacity)
    end function
end module
