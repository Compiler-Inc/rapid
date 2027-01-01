func keep() {
    let number = two().0.number
    print("kept", number)
}

func ends() {
    // Existentials exist only in memory. The element that is read ends in its place among the others: last to first.
    show(two().0.number)
    print("first")
    show(three().0.number)
    print("second")

    keep()
}
