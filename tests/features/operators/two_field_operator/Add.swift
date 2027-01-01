// Both fields count: adding the first machine word alone is not enough.
func add() {
    let sum = Pair(a: 1, b: 2) + Pair(a: 4, b: 5)
    print(total(sum))
}
