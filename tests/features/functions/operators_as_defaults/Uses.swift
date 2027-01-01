func values() {
    let f = Folds()
    print(f.join?(2, 3) ?? 0, f.turn(1.5), f.before(1, 2))
}

func calls() {
    print(total([1, 2]), total([2, 3, 4], by: (*)), total([5]))
    print(best([1, 3, 2]), best(["a", "b"], by: (<)), alike(1, 1), alike("a", "b"))
}
