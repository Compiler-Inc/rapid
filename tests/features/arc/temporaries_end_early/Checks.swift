func say(_ what: String, _ value: Int) { print(what, value) }

func readMembers() {
    say("number", Crate(1).number)
    say("lid", Crate(2).lid.weight)
    say("slot", Crate(3).slot.lid.weight)
    say("found", Crate.find(4)?.slot.count ?? 0)
    say("missing", Crate.find(0)?.lid.weight ?? 0)
}

func leaveOneOut() {
    let (_, kept) = Crate.pair(5)
    print("kept", kept.number)
    let _ = Crate(7)
    print("after")
}
