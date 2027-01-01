struct Pair {
    var first: Int
    var second: Int
    var sum: Int { first + second }
}
func route(_ total: Bool) -> () -> KeyPath<Pair, Int> {
    { total ? \Pair.sum : \Pair.second }
}
