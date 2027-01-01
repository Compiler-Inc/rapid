func convert() {
    let first: (Any, Part?) = pair()
    print("converted", first.1?.id ?? 0)
    show((pair() as (any Named, Part?)).1!.id, 0)
    show((pair() as (any Named, Part?)).0.id, 0)
}

func ends() {
    // One element is wanted: the other objects end at once, but what exists only in memory waits for the call.
    show(pair().0.id, 0)
    show(pair().1.id, 0)
    show(beside(label(4), 5).0.number, 0)
    show(beside(label(4), 5).1, 0)
    show(beside(label(4), 5).2.id, 0)
    show(beside(label(4), label(5)).2.id, 0)
    passed()

    // A conversion takes the elements of a tuple that nobody else has.
    convert()
}
