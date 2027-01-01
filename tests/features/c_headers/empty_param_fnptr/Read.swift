import EmptyParamFnPtr

func runEmptyParamFnPtr() -> String {
    let table = make_ops_table()
    let cb = get_counter_fn()!
    let a = table.next_id!()
    let b = table.fixed_id!()
    let c = table.apply_cb!(cb)
    return "\(a) \(b) \(c)"
}
