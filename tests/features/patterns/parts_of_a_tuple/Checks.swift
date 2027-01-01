// An element of a matched tuple that a case does not name ends before the statements of the case.
func unnamed(_ load: Load) {
    switch (load, Parcel("p")) {
    case (.one(let x), _): print(x.name)
    case (_, let y): print("y", y.name)
    }
    print("unnamed")
}

func first(_ load: Load) {
    switch (Parcel("p"), load) {
    case (_, .one(let x)): print(x.name)
    case (let y, _): print("y", y.name)
    }
    print("first")
}

func three(_ load: Load) {
    switch (load, Parcel("p"), Parcel("q")) {
    case (.one(let x), _, _): print(x.name)
    case (_, let y, _): print("y", y.name)
    }
    print("three")
}

func made<Other>(_ load: Load, _ other: () -> Other) {
    switch (load, other(), Parcel("p")) {
    case (.one(let x), _, _): print(x.name)
    case (_, _, let y): print("y", y.name)
    }
    print("made")
}

// Here the element after the one that does not fit is never made.
func ifCase(_ load: Load) {
    if case (.one(let x), _) = (load, Parcel("p")) { print(x.name) } else { print("no") }
    print("ifCase")
}

func guardCase(_ load: Load) {
    guard case (_, .one(let x), _) = (Parcel("p"), load, Parcel("q")) else { print("no"); return }
    print("guardCase", x.name)
}

func numbers(_ made: (Int) -> Int) {
    if case (1, 2) = (made(3), made(2)) { print("yes") } else { print("no") }
    if case (1, 2) = (made(1), made(2)) { print("yes") } else { print("no") }
}

func whole(_ load: Load) {
    switch (load, Parcel("p")) {
    case (.one(let x), _): print(x.name)
    default: print("default")
    }
    print("whole")
}

func checkAll() {
    for kind in 0..<3 {
        unnamed(load(kind))
        first(load(kind))
        three(load(kind))
        ifCase(load(kind))
        guardCase(load(kind))
        whole(load(kind))
        made(load(kind)) { 5 }
    }
    numbers { print("makes", $0); return $0 }
}
