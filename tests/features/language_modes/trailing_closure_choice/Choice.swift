func both(first: (() -> Int)? = nil, second: (() -> Int)? = nil) -> String {
    "\(first.map { $0() } ?? -1) \(second.map { $0() } ?? -1)"
}

struct Panel {
    let text: String

    init(title: String, onShow: (() -> Int)? = nil, onHide: (() -> Int)? = nil) {
        text = "\(title) \(onShow?() ?? -1) \(onHide?() ?? -1)"
    }
}

func choices() -> [String] {
    [both { 7 }, Panel(title: "p") { 8 }.text]
}
