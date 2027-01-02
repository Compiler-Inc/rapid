struct WideRecord {
    let f0: Int; let f1: Int; let f2: Int; let f3: Int; let f4: Int
    let f5: Int; let f6: Int; let f7: Int; let f8: Int; let f9: Int
    let f10: Int; let f11: Int; let f12: Int; let f13: Int; let f14: Int
    let f15: Int; let f16: Int; let f17: Int; let f18: Int; let f19: Int
    let f20: Int; let f21: Int; let f22: Int; let f23: Int; let f24: Int
    let f25: Int; let f26: Int; let f27: Int; let f28: Int; let f29: Int
    let f30: Int; let f31: Int; let f32: Int; let f33: Int
}
let r = WideRecord(
    f0: 0, f1: 1, f2: 2, f3: 3, f4: 4, f5: 5, f6: 6, f7: 7, f8: 8, f9: 9,
    f10: 10, f11: 11, f12: 12, f13: 13, f14: 14, f15: 15, f16: 16, f17: 17, f18: 18, f19: 19,
    f20: 20, f21: 21, f22: 22, f23: 23, f24: 24, f25: 25, f26: 26, f27: 27, f28: 28, f29: 29,
    f30: 30, f31: 31, f32: 32, f33: 33
)
print(r.f0 + r.f31 + r.f32 + r.f33)
