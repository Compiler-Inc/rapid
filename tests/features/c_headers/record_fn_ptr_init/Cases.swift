import RecordFnPtrInit

nonisolated(unsafe) var lastVal: Int32 = 0

func checkRecordFnPtrInit() -> String {
    let s1 = cb_struct_t(tag: 1, required_cb: { $0 * 2 }, optional_cb: { lastVal = $0 })
    let s2 = cb_struct_t(tag: 2, required_cb: { $0 + 10 }, optional_cb: nil)
    let r1 = s1.required_cb?(6) ?? -1
    s1.optional_cb?(17)
    let r2 = s2.required_cb?(5) ?? -1

    let u1 = cb_union_t(handler: { lastVal = $0 + 100 })
    u1.handler?(4)
    let afterU1 = lastVal
    let u2 = cb_union_t(handler: nil)

    return "\(r1) \(r2) \(s2.optional_cb == nil) \(afterU1) \(u2.handler == nil)"
}
