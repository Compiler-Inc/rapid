@_cdecl("sample_exported_pair_sum")
public func sampleExportedPairSum(
    _ lhs: Int32,
    _ rhs: Int32,
    _ combine: @convention(c) (Int32, Int32) -> Int32
) -> Int32 {
    let wrapped: (Int32, Int32) -> Int32 = { a, b in
        combine(a, b)
    }
    return wrapped(lhs, rhs)
}

func runExport() -> Int32 {
    sampleExportedPairSum(19, 23) { $0 + $1 }
}
