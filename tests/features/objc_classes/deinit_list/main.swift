func entries() { _ = Entry(1, Entry(2, Entry(3, nil))) }
entries(); print(log); log = []

func marked() { _ = Marked(1, Marked(2, Marked(3, nil))) }
marked(); print(log); log = []

func held() {
    let tail = Entry(2, Entry(3, nil))
    _ = Entry(1, tail)
    print(log); log = []
    withExtendedLifetime(tail) { print("held") }
}
held(); print(log)

func untie() {
    var end = rope(200_000)
    print(end == nil, untied)
    end = nil
}
untie(); print(untied)
