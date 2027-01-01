import Darwin

func checkUnionFieldInit() -> String {
    let v1 = sigval(sival_int: 42)
    let v2 = sigval(sival_ptr: nil)
    let v3 = sigval()
    return "\(v1.sival_int) \(v2.sival_ptr == nil) \(v3.sival_int)"
}
