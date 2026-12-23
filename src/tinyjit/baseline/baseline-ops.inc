/* Shared by the Baseline compiler and the independent dispatch probe. */
static bool jit_baseline_opcode(int op)
{
    if ((op >= OP_call0 && op <= OP_call3) ||
        (op >= OP_push_minus1 && op <= OP_push_7) ||
        (op >= OP_get_loc0 && op <= OP_set_loc3) ||
        (op >= OP_get_arg0 && op <= OP_get_arg3) ||
        (op >= OP_get_var_ref0 && op <= OP_get_var_ref3))
        return true;
    switch (op) {
    case OP_push_this:
    case OP_get_loc0_loc1:
    case OP_get_loc: case OP_get_loc8: case OP_get_loc_check:
    case OP_put_loc: case OP_put_loc8: case OP_set_loc: case OP_set_loc8:
    case OP_get_arg: case OP_get_var_ref: case OP_get_var_ref_check:
    case OP_push_const: case OP_push_const8:
    case OP_undefined: case OP_null: case OP_push_false: case OP_push_true:
    case OP_push_i8: case OP_push_i16: case OP_push_i32:
    case OP_drop: case OP_dup: case OP_nip: case OP_swap:
    case OP_if_true: case OP_if_false: case OP_if_true8: case OP_if_false8:
    case OP_goto: case OP_goto8: case OP_goto16:
    case OP_push_atom_value:
    case OP_is_undefined: case OP_is_null: case OP_is_undefined_or_null: case OP_lnot:
    case OP_strict_eq: case OP_strict_neq:
    case OP_lt: case OP_lte: case OP_gt: case OP_gte:
    case OP_add: case OP_sub:
    case OP_inc_loc: case OP_dec_loc: case OP_add_loc:
    case OP_put_field: case OP_get_array_el: case OP_get_array_el2:
    case OP_get_var: case OP_get_field: case OP_get_field2: case OP_get_length:
    case OP_call: case OP_call_method: case OP_tail_call: case OP_tail_call_method:
    case OP_return: case OP_return_undef: case OP_nop:
        return true;
    default:
        return false;
    }
}
