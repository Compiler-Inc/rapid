func run(_ f: @escaping () -> Int) -> Int { f() + 1 }
func runAll(_ f: @escaping (Int) -> Int) -> Int { [f, f].map { $0(4) }.reduce(0, +) }

func lent(_ f: () -> Int) -> Int { withoutActuallyEscaping(f) { g in run(g) } }
func lentTwice(_ f: (Int) -> Int) -> Int { withoutActuallyEscaping(f) { runAll($0) } }
func nothingFits(_ f: (Int) -> Bool, _ xs: [Int]) -> Bool {
    withoutActuallyEscaping(f, do: { fits in xs.lazy.filter { fits($0) }.isEmpty })
}
