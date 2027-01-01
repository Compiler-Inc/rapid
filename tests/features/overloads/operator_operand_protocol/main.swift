func collect(_ a: Set<Int>, _ b: Set<Int>) -> Set<Int> {
    Set(a + b.filter { $0 > 3 })
}
print(collect([1, 2], [3, 4]).sorted())
