// Recursive closures, escaping mutable capture, withoutActuallyEscaping, generic partial_apply
func makeCounter(_ start: Int) -> (() -> Int, (Int) -> Void) {
    var n = start
    return ({ n += 1; return n }, { d in n += d })
}

func applyEscape(_ body: () -> Int, via runner: (() -> Int) -> Int) -> Int {
    withoutActuallyEscaping(body) { esc in
        runner(esc)
    }
}

struct Adder<T: Numeric> {
    let base: T
    func add(_ x: T) -> T { base + x }
}

let (inc, shift) = makeCounter(10)
print(inc(), inc())
shift(5)
print(inc())

var acc = 0
let res = applyEscape({ acc += 7; return acc }) { f in f() + f() + f() }
print("esc=\(res) acc=\(acc)")

let adder = Adder(base: 100)
let fn: (Int) -> Int = adder.add
print("partial=\(fn(23)) \(fn(-5))")

var fib: ((Int) -> Int)!
fib = { n in n <= 1 ? n : fib(n - 1) + fib(n - 2) }
print("fib10=\(fib(10))")
fib = nil
