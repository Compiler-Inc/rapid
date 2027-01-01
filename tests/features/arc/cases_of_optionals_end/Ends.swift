func test(_ yes: Bool) {
    switch maybe(6) { case .some where yes: print("yes"); case .some: print("no"); case nil: break }
    switch maybe(7) { case let part? where part.id == 1: print("one"); case _?: print("not one"); case nil: break }
    switch maybe(8) { case .some(let part): print("part", part.id); case nil: break }
    switch (maybe(9), maybe(10)) { case (.some, let other): print("other", other!.id); case (nil, _): break }
}

func ends() {
    // All cases are tested together: a value that no clause names ends before the statements, however its case is written.
    switch maybe(1) { case .some: print("some"); case nil: print("none") }
    switch maybe(2) { case _?: print("some"); case .none: print("none") }
    switch maybe(3) { case .some(_): print("some"); case nil: print("none") }
    switch maybe(0) { case .some: print("some"); case nil: print("none") }
    switch slot(4) { case .full?: print("full"); case .half?, .empty?: print("other"); case nil: print("none") }

    // Another clause may still need it, so it stays.
    switch maybe(5) { case .some: print("some"); default: print("none") }

    test(true)
    test(false)

    switch maybe(11) { case .some: print("some"); fallthrough; case nil: print("and none") }
    let number = switch maybe(12) { case .some: 1; case nil: 0 }
    print(number)
}
