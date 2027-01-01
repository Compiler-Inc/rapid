/// The defaults tell where the call stands, not where the function does.
func line(_ n: Int = #line) -> Int { n }
func column(_ n: UInt = #column) -> UInt { n }
func caller(_ name: String = #function) -> String { name }

struct Note {
    var text: String
    var place: String
    init(_ text: String, file: StaticString = #fileID, line: UInt = #line, in function: StaticString = #function) {
        self.text = text
        place = "\(file):\(line) \(function)"
    }
}

func outer(_ value: Int) -> [String] {
    let here = #line, name = #function
    let small: Int32? = #line
    return ["\(line() - here) \(name) \(caller())", Note("a").place, "\(small! - Int32(here))", "\(value)"]
}

struct Holder {
    var made = caller()
    var where_: String { caller() }
    subscript(i: Int) -> String { "\(caller()) \(i)" }
}

struct Marker {
    let start: Int
    init(at: Int = #column) { start = at }
    func position(_ value: Int = #column) -> Int { value }
    subscript(_ i: Int, at: Int = #column) -> Int { at }
}

func mark(_ row: Int = #line, _ col: Int = #column, _ body: () -> Void) -> Int {
    body()
    return row * 100 + col
}

func positions() -> [Int] {
    let m = Marker()
    return [m.start, Marker.init().start, m.position(), m[1], m.position(77),
            mark {}, mark() {}, mark
                { }, #column]
}
