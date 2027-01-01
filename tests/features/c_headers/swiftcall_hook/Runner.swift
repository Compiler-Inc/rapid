func runHooked(_ initial: Int32) -> (Int32, Int32, Int32) {
    let item = make_item(initial)
    defer { free_item(item) }

    trigger_item(item)
    let first = read_item(item)

    dispatch_hook = { handle, original in
        write_item(handle, read_item(handle) * 2)
        original(handle)
    }
    trigger_item(item)
    let second = read_item(item)

    dispatch_hook = nil
    trigger_item(item)
    let third = read_item(item)

    return (first, second, third)
}
