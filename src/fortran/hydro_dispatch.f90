module hydro_dispatch
    use hydro_common
    implicit none
    type, bind(C) :: discharge_table
        integer(c_size_t) :: level_count, opening_count
        type(c_ptr) :: levels, openings, flows
    end type
contains
    function gh_dispatch_abi_version() bind(C) result(version)
        integer(c_int) :: version
        version = 1
    end function

    function gh_discharge_table_size() bind(C) result(bytes)
        integer(c_size_t) :: bytes
        type(discharge_table) :: table
        bytes = c_sizeof(table)
    end function

    integer function interval(axis, query) result(position)
        real(c_double), intent(in) :: axis(:), query
        integer :: low, high, middle
        position = 0
        if (.not. ieee_is_finite(query)) return
        if (query < axis(1) .or. query > axis(size(axis))) return
        low = 1
        high = size(axis)
        do while (high - low > 1)
            middle = (low + high) / 2
            if (axis(middle) <= query) then
                low = middle
            else
                high = middle
            end if
        end do
        position = low
    end function

    function linear(axis, values, query, value) result(status)
        real(c_double), intent(in) :: axis(:), values(:), query
        real(c_double), intent(out) :: value
        integer(c_int) :: status
        integer :: position
        status = out_of_range
        position = interval(axis, query)
        if (position == 0) return
        value = values(position) + (values(position+1)-values(position)) * &
            ((query-axis(position))/(axis(position+1)-axis(position)))
        status = ok
    end function

    function table_arrays(table, levels, openings, flows) result(status)
        type(discharge_table), intent(in) :: table
        real(c_double), pointer :: levels(:), openings(:), flows(:,:)
        integer(c_int) :: status
        integer :: row, column
        real(c_double) :: previous
        status = invalid_size
        if (table%level_count < 2 .or. table%opening_count < 2) return
        if (table%level_count > 1000000 .or. table%opening_count > 1000000) return
        if (table%level_count * table%opening_count > 1000000) return
        status = null_pointer
        if (.not. c_associated(table%levels) .or. .not. c_associated(table%openings) .or. &
            .not. c_associated(table%flows)) return
        call c_f_pointer(table%levels, levels, [int(table%level_count)])
        call c_f_pointer(table%openings, openings, [int(table%opening_count)])
        call c_f_pointer(table%flows, flows, [int(table%level_count), int(table%opening_count)])
        status = invalid
        if (.not. all(ieee_is_finite(levels)) .or. .not. all(ieee_is_finite(openings))) return
        if (any(levels(2:) <= levels(:size(levels)-1)) .or. &
            any(openings(2:) <= openings(:size(openings)-1)) .or. any(openings < 0)) return
        if (any(ieee_is_finite(flows) .and. flows < 0)) return
        if (any(.not. ieee_is_finite(flows) .and. .not. ieee_is_nan(flows))) return
        do column = 1, size(openings)
            previous = -1
            do row = 1, size(levels)
                if (.not. ieee_is_finite(flows(row,column))) cycle
                if (flows(row,column) < previous) return
                previous = flows(row,column)
            end do
        end do
        do row = 1, size(levels)
            previous = -1
            do column = 1, size(openings)
                if (.not. ieee_is_finite(flows(row,column))) cycle
                if (flows(row,column) < previous) return
                previous = flows(row,column)
            end do
        end do
        status = ok
    end function

    function lookup(table, level, opening, flow) result(status)
        type(discharge_table), intent(in) :: table
        real(c_double), intent(in) :: level, opening
        real(c_double), intent(out) :: flow
        real(c_double), pointer :: levels(:), openings(:), flows(:,:)
        integer(c_int) :: status
        integer :: level_low, level_high, opening_low, opening_high
        real(c_double) :: fraction_level, fraction_opening, lower_flow, upper_flow
        status = table_arrays(table, levels, openings, flows)
        if (status /= ok) return
        status = out_of_range
        level_low = interval(levels, level)
        opening_low = interval(openings, opening)
        if (level_low == 0 .or. opening_low == 0) return
        level_high = level_low + 1
        opening_high = opening_low + 1
        if (level == levels(level_low)) level_high = level_low
        if (level == levels(level_high)) level_low = level_high
        if (opening == openings(opening_low)) opening_high = opening_low
        if (opening == openings(opening_high)) opening_low = opening_high
        if (.not. all(ieee_is_finite([flows(level_low,opening_low), flows(level_high,opening_low), &
            flows(level_low,opening_high), flows(level_high,opening_high)]))) return
        fraction_level = 0
        fraction_opening = 0
        if (level_low /= level_high) fraction_level = (level-levels(level_low))/(levels(level_high)-levels(level_low))
        if (opening_low /= opening_high) &
            fraction_opening = (opening-openings(opening_low))/(openings(opening_high)-openings(opening_low))
        lower_flow = flows(level_low,opening_low) + fraction_level * &
            (flows(level_high,opening_low)-flows(level_low,opening_low))
        upper_flow = flows(level_low,opening_high) + fraction_level * &
            (flows(level_high,opening_high)-flows(level_low,opening_high))
        flow = lower_flow + fraction_opening * (upper_flow-lower_flow)
        status = ok
        if (.not. ieee_is_finite(flow)) status = nonfinite
    end function

    function gh_dispatch_lookup(table_pointer, level, opening, flow_pointer, error_pointer, capacity) &
        bind(C) result(status)
        type(c_ptr), value :: table_pointer, flow_pointer, error_pointer
        real(c_double), value :: level, opening
        integer(c_size_t), value :: capacity
        integer(c_int) :: status
        type(discharge_table), pointer :: table
        real(c_double), pointer :: flow
        status = finish(null_pointer, 'Table and output pointers required', error_pointer, capacity)
        if (.not. c_associated(table_pointer) .or. .not. c_associated(flow_pointer)) return
        call c_f_pointer(table_pointer, table)
        call c_f_pointer(flow_pointer, flow)
        status = lookup(table, level, opening, flow)
        status = finish(status, 'Invalid, missing or out-of-range discharge relation node', error_pointer, capacity)
    end function

    function gh_dispatch_select(gate_count, opening_pointer, relation_count, mask_pointer, mode_pointer, &
        index_pointer, error_pointer, capacity) bind(C) result(status)
        integer(c_size_t), value :: gate_count, relation_count, capacity
        type(c_ptr), value :: opening_pointer, mask_pointer, mode_pointer, index_pointer, error_pointer
        real(c_double), pointer :: openings(:)
        integer(c_int64_t), pointer :: masks(:)
        integer(c_int), pointer :: modes(:), selected
        integer(c_int) :: status
        integer(c_int64_t) :: active
        integer :: gate, relation, first_gate, matches
        logical :: equal
        status = finish(invalid_size, 'Require 1..32 gates and 1..256 relations', error_pointer, capacity)
        if (gate_count < 1 .or. gate_count > 32 .or. relation_count < 1 .or. relation_count > 256) return
        status = finish(null_pointer, 'Selection pointers required', error_pointer, capacity)
        if (.not. c_associated(opening_pointer) .or. .not. c_associated(mask_pointer) .or. &
            .not. c_associated(mode_pointer) .or. .not. c_associated(index_pointer)) return
        call c_f_pointer(opening_pointer, openings, [int(gate_count)])
        call c_f_pointer(mask_pointer, masks, [int(relation_count)])
        call c_f_pointer(mode_pointer, modes, [int(relation_count)])
        call c_f_pointer(index_pointer, selected)
        status = finish(invalid, 'Invalid opening or relation mask/mode', error_pointer, capacity)
        if (.not. all(ieee_is_finite(openings)) .or. any(openings < 0)) return
        active = 0
        first_gate = 0
        equal = .true.
        do gate = 1, int(gate_count)
            if (openings(gate) == 0) cycle
            active = ibset(active, gate-1)
            if (first_gate == 0) first_gate = gate
            if (openings(gate) /= openings(first_gate)) equal = .false.
        end do
        selected = -1
        matches = 0
        do relation = 1, int(relation_count)
            if (masks(relation) <= 0 .or. masks(relation) >= ishft(1_c_int64_t,int(gate_count))) return
            if (modes(relation) /= 1 .and. modes(relation) /= 2) return
            if (modes(relation) == 1 .and. popcnt(masks(relation)) /= 1) return
            if (masks(relation) /= active .or. .not. equal) cycle
            selected = relation - 1
            matches = matches + 1
        end do
        if (active == 0) then
            status = ok
        else if (matches /= 1) then
            status = no_feasible
        else
            status = ok
        end if
        status = finish(status, 'No unique relation matches the active gate combination and openings', error_pointer, capacity)
    end function

    function gh_dispatch_conditions(count, actual_pointer, threshold_pointer, comparator_pointer, &
        matches_pointer, error_pointer, capacity) bind(C) result(status)
        integer(c_size_t), value :: count, capacity
        type(c_ptr), value :: actual_pointer, threshold_pointer, comparator_pointer, matches_pointer, error_pointer
        real(c_double), pointer :: actual(:), thresholds(:)
        integer(c_int), pointer :: comparators(:), matches
        integer(c_int) :: status
        integer :: position
        logical :: accepted
        status = finish(invalid_size, 'Require 1..64 conditions', error_pointer, capacity)
        if (count < 1 .or. count > 64) return
        status = finish(null_pointer, 'Condition pointers required', error_pointer, capacity)
        if (.not. c_associated(actual_pointer) .or. .not. c_associated(threshold_pointer) .or. &
            .not. c_associated(comparator_pointer) .or. .not. c_associated(matches_pointer)) return
        call c_f_pointer(actual_pointer, actual, [int(count)])
        call c_f_pointer(threshold_pointer, thresholds, [int(count)])
        call c_f_pointer(comparator_pointer, comparators, [int(count)])
        call c_f_pointer(matches_pointer, matches)
        status = finish(invalid, 'Finite conditions and comparator 1..4 required', error_pointer, capacity)
        if (.not. all(ieee_is_finite(actual)) .or. .not. all(ieee_is_finite(thresholds))) return
        matches = 1
        do position = 1, int(count)
            select case(comparators(position))
            case(1)
                accepted = actual(position) > thresholds(position)
            case(2)
                accepted = actual(position) >= thresholds(position)
            case(3)
                accepted = actual(position) < thresholds(position)
            case(4)
                accepted = actual(position) <= thresholds(position)
            case default
                return
            end select
            if (.not. accepted) matches = 0
        end do
        status = ok
    end function

    function integrate(levels, volumes, table, initial_level, inflow, other, net, dt, opening, divisions, result) result(status)
        real(c_double), intent(in) :: levels(:), volumes(:), initial_level, inflow, other, net, dt, opening
        type(discharge_table), intent(in) :: table
        integer, intent(in) :: divisions
        real(c_double), intent(out) :: result(11)
        real(c_double) :: storage, initial_storage, level, flow, next_flow, low, high, middle, right, residual
        real(c_double) :: step, gate_volume, next_level, root_low, root_high, tolerance, domain_low, domain_high, dummy
        real(c_double), pointer :: table_levels(:), table_openings(:), table_flows(:,:)
        integer :: position, iteration, node
        integer(c_int) :: status
        status = linear(levels, volumes, initial_level, initial_storage)
        if (status /= ok) return
        domain_low = levels(1)
        domain_high = levels(size(levels))
        if (opening > 0) then
            status = table_arrays(table, table_levels, table_openings, table_flows)
            if (status /= ok) return
            status = lookup(table, initial_level, opening, dummy)
            if (status /= ok) return
            node = interval(table_levels, initial_level)
            domain_low = initial_level
            domain_high = initial_level
            do position = node, 1, -1
                status = lookup(table, table_levels(position), opening, dummy)
                if (status /= ok) exit
                domain_low = table_levels(position)
            end do
            do position = node+1, size(table_levels)
                status = lookup(table, table_levels(position), opening, dummy)
                if (status /= ok) exit
                domain_high = table_levels(position)
            end do
            domain_low = max(levels(1),domain_low)
            domain_high = min(levels(size(levels)),domain_high)
        end if
        storage = initial_storage
        level = initial_level
        step = dt / divisions
        gate_volume = 0
        result = 0
        result(7:8) = initial_level
        result(10) = huge(1.0_c_double)
        do position = 1, divisions
            flow = 0
            if (opening > 0) then
                status = lookup(table, level, opening, flow)
                if (status /= ok) return
            end if
            right = storage + step * (inflow-other+net/dt) - step*flow/2
            status = linear(levels,volumes,domain_low,low)
            if (status /= ok) return
            status = linear(levels,volumes,domain_high,high)
            if (status /= ok) return
            status = equation(low, root_low)
            if (status /= ok) return
            status = equation(high, root_high)
            if (status /= ok) return
            tolerance = max(1e-8_c_double,1e-14_c_double*max(1.0_c_double,abs(storage),abs(right)))
            if (root_low > tolerance) then
                status = -11
                return
            end if
            if (root_high < -tolerance) then
                status = -12
                return
            end if
            do iteration = 1, 100
                middle = (low+high)/2
                status = equation(middle, residual)
                if (status /= ok) return
                if (abs(residual) <= tolerance) exit
                if (residual > 0) then
                    high = middle
                else
                    low = middle
                end if
            end do
            if (iteration > 100) then
                status = no_feasible
                return
            end if
            status = linear(volumes, levels, middle, next_level)
            if (status /= ok) return
            next_flow = 0
            if (opening > 0) then
                status = lookup(table, next_level, opening, next_flow)
                if (status /= ok) return
            end if
            gate_volume = gate_volume + step*(flow+next_flow)/2
            result(7) = min(result(7),next_level)
            result(8) = max(result(8),next_level)
            result(9) = max(result(9),flow+other,next_flow+other)
            result(10) = min(result(10),flow+other,next_flow+other)
            storage = middle
            level = next_level
        end do
        result(1:6) = [level,storage,gate_volume/dt+other,gate_volume/dt,opening, &
            storage-initial_storage-(inflow-other)*dt+gate_volume-net]
        result(11) = real(divisions,c_double)
        status = ok
    contains
        function equation(candidate, value) result(code)
            real(c_double), intent(in) :: candidate
            real(c_double), intent(out) :: value
            real(c_double) :: candidate_level, candidate_flow
            integer(c_int) :: code
            code = linear(volumes,levels,candidate,candidate_level)
            if (code /= ok) return
            candidate_flow = 0
            if (opening > 0) then
                code = lookup(table,candidate_level,opening,candidate_flow)
                if (code /= ok) return
            end if
            value = candidate + step*candidate_flow/2 - right
        end function
    end function

    function refined(levels, volumes, table, initial_level, inflow, other, net, dt, opening, result) result(status)
        real(c_double), intent(in) :: levels(:), volumes(:), initial_level, inflow, other, net, dt, opening
        type(discharge_table), intent(in) :: table
        real(c_double), intent(out) :: result(11)
        real(c_double) :: previous(11)
        integer(c_int) :: status
        integer :: divisions, refinement
        logical :: have_previous
        divisions = max(1,ceiling(dt/300))
        have_previous = .false.
        do refinement = 0, 10
            status = integrate(levels,volumes,table,initial_level,inflow,other,net,dt,opening,divisions,result)
            if (status == ok) then
                if (have_previous) then
                    if (abs(result(1)-previous(1)) <= 1e-5_c_double .and. &
                        abs(result(3)-previous(3)) <= max(1e-4_c_double,1e-6_c_double*abs(result(3)))) return
                end if
                previous = result
                have_previous = .true.
            else if (status /= -11 .and. status /= -12) then
                return
            else
                have_previous = .false.
            end if
            divisions = divisions * 2
        end do
        if (status == ok) status = no_feasible
    end function

    function gh_dispatch_step(count, level_pointer, volume_pointer, table_pointer, initial_level, inflow, &
        other, net, dt, opening, target, minimum_opening, maximum_opening, limit_pointer, result_pointer, &
        error_pointer, capacity) bind(C) result(status)
        integer(c_size_t), value :: count, capacity
        type(c_ptr), value :: level_pointer, volume_pointer, table_pointer, limit_pointer, result_pointer, error_pointer
        real(c_double), value :: initial_level,inflow,other,net,dt,opening,target,minimum_opening,maximum_opening
        real(c_double), pointer :: levels(:), volumes(:), limits(:), output(:)
        type(discharge_table), pointer :: supplied_table
        type(discharge_table) :: table
        real(c_double) :: result(11), candidate(11), low, high, middle, target_tolerance
        real(c_double), pointer :: table_levels(:), table_openings(:), table_flows(:,:)
        integer(c_int) :: status, code
        integer :: iteration
        logical :: found
        status = finish(invalid_size,'Curve requires 2..1000000 points',error_pointer,capacity)
        if (count < 2 .or. count > 1000000) return
        status = finish(null_pointer,'Curve, limits and output pointers required',error_pointer,capacity)
        if (.not. c_associated(level_pointer) .or. .not. c_associated(volume_pointer) .or. &
            .not. c_associated(limit_pointer) .or. .not. c_associated(result_pointer)) return
        call c_f_pointer(level_pointer,levels,[int(count)])
        call c_f_pointer(volume_pointer,volumes,[int(count)])
        call c_f_pointer(limit_pointer,limits,[4])
        call c_f_pointer(result_pointer,output,[11])
        status = finish(invalid,'Invalid finite curve, limits or step inputs',error_pointer,capacity)
        if (.not. all(ieee_is_finite(levels)) .or. .not. all(ieee_is_finite(volumes)) .or. &
            .not. all(ieee_is_finite(limits))) return
        if (.not. all(ieee_is_finite([initial_level,inflow,other,net,dt,opening,target,minimum_opening,maximum_opening]))) return
        if (any(levels(2:) <= levels(:int(count)-1)) .or. any(volumes(2:) <= volumes(:int(count)-1))) return
        if (any(volumes < 0) .or. inflow < 0 .or. other < 0 .or. dt <= 0 .or. dt > 86400) return
        if (opening < 0 .or. minimum_opening < 0 .or. maximum_opening < minimum_opening) return
        if (limits(1) > limits(2) .or. limits(3) < 0 .or. limits(3) > limits(4)) return
        table = discharge_table(0_c_size_t,0_c_size_t,c_null_ptr,c_null_ptr,c_null_ptr)
        if (c_associated(table_pointer)) then
            call c_f_pointer(table_pointer,supplied_table)
            table = supplied_table
        end if
        if (target < 0) then
            if (opening > 0 .and. (opening < minimum_opening .or. opening > maximum_opening)) return
            status = refined(levels,volumes,table,initial_level,inflow,other,net,dt,opening,result)
        else
            target_tolerance = max(1e-3_c_double,1e-6_c_double*target)
            status = finish(no_feasible,'Target below other outflow or outside feasible relation domain',error_pointer,capacity)
            if (target < other) return
            code = refined(levels,volumes,table,initial_level,inflow,other,net,dt,0.0_c_double,result)
            if (code == ok .and. abs(result(3)-target) <= target_tolerance .and. &
                result(7) >= limits(1) .and. result(8) <= limits(2) .and. &
                result(9) <= limits(4) .and. result(10) >= limits(3)) then
                status = ok
            else
                code = table_arrays(table,table_levels,table_openings,table_flows)
                if (code /= ok) return
                low = max(minimum_opening,table_openings(1))
                high = min(maximum_opening,table_openings(size(table_openings)))
                if (low > high) return
                found = .false.
                do iteration = 1, 100
                    middle = (low+high)/2
                    code = refined(levels,volumes,table,initial_level,inflow,other,net,dt,middle,candidate)
                    if (code == -11) then
                        high = middle
                        cycle
                    else if (code == -12) then
                        low = middle
                        cycle
                    end if
                    if (code /= ok) return
                    if (candidate(7) < limits(1) .or. candidate(9) > limits(4)) then
                        high = middle
                    else if (candidate(8) > limits(2)) then
                        low = middle
                    else if (candidate(10) < limits(3)) then
                        if (candidate(3) < target) then
                            low = middle
                        else
                            high = middle
                        end if
                    else if (candidate(3) >= target-target_tolerance) then
                        if (abs(candidate(3)-target) <= target_tolerance) then
                            result = candidate
                            found = .true.
                        end if
                        high = middle
                    else
                        low = middle
                    end if
                    if (high-low <= 1e-10_c_double) exit
                end do
                if (.not. found) return
                if (abs(result(3)-target) > target_tolerance) return
                status = ok
            end if
        end if
        if (status /= ok) then
            if (status < 0) status = out_of_range
            status = finish(status,'Storage/table range exceeded or integration failed to converge',error_pointer,capacity)
            return
        end if
        status = finish(no_feasible,'Water level or total outflow constraint violated',error_pointer,capacity)
        if (result(7) < limits(1) .or. result(8) > limits(2) .or. &
            result(9) > limits(4) .or. result(10) < limits(3)) return
        output = result
        status = finish(ok,'',error_pointer,capacity)
    end function
end module
