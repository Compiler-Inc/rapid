func runBuiltins() -> [String] {
    let ov = cb_test_overflow(Int64.max, 1)
    let bits = cb_test_bits(0x0010_0020, 0x1234_5678)
    let fp = cb_test_fp(4.25, 1.5)
    let ms = cb_test_mem_str()
    let hv = cb_test_hints_and_vec(7)
    return [
        "ov \(ov)",
        "bits \(bits)",
        "fp \(fp)",
        "ms \(ms)",
        "hv \(hv)",
    ]
}
