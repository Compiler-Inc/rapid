// The stock side of values.ir: closures of functions whose generic arguments are numbers.
nonisolated(unsafe) var failures = 0
nonisolated(unsafe) var calls: [String] = []

func check(_ got: @autoclosure () -> Bool, _ what: String) {
    if !got() { failures += 1; print("FAILED:", what) }
}
struct Sized<let N: Int> { var value: Int64 }
@_silgen_name("host_count") func hostCount<let N: Int>(_ s: Sized<N>) -> Int64 {
    calls.append("\(N):\(s.value)")
    return s.value + Int64(N)
}
@_silgen_name("make_count") func makeCount<let N: Int>(_ s: Sized<N>) -> (Int64) -> Int64
@_silgen_name("make_seven") func makeSeven(_ n: Int64) -> (Int64) -> Int64

let five = makeCount(Sized<5>(value: 100)), seven = makeSeven(200), negative = makeCount(Sized< -3>(value: 10))
check(five(1) == 114 && calls == ["5:1", "5:100", "9:105", "5:6"], "five: \(calls)")
calls = []
check(seven(1) == 216 && calls == ["7:1", "7:200", "9:207", "7:8"], "seven: \(calls)")
calls = []
check(negative(1) == 16 && calls == ["-3:1", "-3:10", "9:7", "-3:-2"], "negative: \(calls)")
print(failures == 0 ? "P30 values: passed" : "P30 values: \(failures) failed")
if failures != 0 { fatalError() }
