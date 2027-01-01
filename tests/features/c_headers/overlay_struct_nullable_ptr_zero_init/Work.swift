import Darwin

func checkNullablePtrZeroInit() -> Bool {
    var value = tm()
    let zeroed = value.tm_year == 0 && value.tm_mon == 0 && value.tm_zone == nil
    var t = time_t(0)
    _ = gmtime_r(&t, &value)
    return zeroed && value.tm_year == 70
}
