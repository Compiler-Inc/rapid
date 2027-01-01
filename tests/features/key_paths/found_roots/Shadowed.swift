/// `Walk` means the type that is nearest.
struct Diary {
    struct Walk { var steps = [1, 2, 3] }
    func read() -> [Int] { Walk()[keyPath: \Walk.steps] }
}

struct Forced {
    var title: String! = "abc"
    var walk: Walk! = Walk()
}

func readShadowed() {
    print(Diary().read(), Walk()[keyPath: \Walk.start])
    var forced = Forced()
    forced[keyPath: \.walk.start] = 9
    print(forced[keyPath: \.title.count], forced.walk.start, forced[keyPath: \.title?.count] as Any)
    print([forced].map(\.walk.start), \Forced.walk.start == \Forced.walk!.start)
}
