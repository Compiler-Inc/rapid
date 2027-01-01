@propertyWrapper
struct OnMain {
    private var stored = 0

    @MainActor var wrappedValue: Int {
        get { stored }
        set { stored = newValue }
    }

    init(wrappedValue: Int) { stored = wrappedValue }
}

struct Screen {
    @OnMain var count = 3
    var title = "a"

    func label() -> String { title + "!" }

    static func make() -> Screen { Screen() }
}

struct Plain {
    var title = "b"
    func label() -> String { title }
}

func name<T>(_ value: T) -> String {
    "\(T.self)"
}

@MainActor
func isolationNames() -> [String] {
    [name(Screen().label), name(Screen.make), name(Plain().label)]
}

@MainActor
func use() -> Int {
    var screen = Screen.make()
    screen.count += 1
    return screen.count
}
