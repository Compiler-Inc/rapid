import Tags

protocol Additional: Root {}
extension Int: Additional {}
extension Array: Additional where Element: Mid {}

func describe<T>(_ value: T) -> Int { 0 }
func describe<T: Root>(_ value: T) -> Int { value.score() }
func score<T: Additional>(_ value: T) -> Int { value.score() }

func run() {
    let value = 5
    print(root(value), mid(value), root([value, 8]))
    print(describe([value]), describe([false]), describe(false))
    print(score(value), score([value]))
    print(value == 5)
}
