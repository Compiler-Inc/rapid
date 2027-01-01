let re = buildPattern()
if let m1 = "item: alpha".wholeMatch(of: re) {
    print(m1.output.label ?? "none")
}
if let m2 = "item".wholeMatch(of: re) {
    print(m2.output.label ?? "none")
}
