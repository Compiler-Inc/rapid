import Other
let log: Logger = Log.main
func note() { Log.main.nothing("one") }
let url: URL? = nil
let word = Place().nothing
let once = Optional(Place())??.name
struct Point: Codable {
    let x: Int
    static let zero = 0
    init(from decoder: any Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        x = try values.decode(Int.self, forKey: .zero)
    }
}

protocol CustomStringConvertible {}
struct Local: CustomStringConvertible {}
func check<S: Other.Sink>(_ sink: S, _ value: Int) {
    sink.accept(value)
    sink.accept(Other.Item())
    sink.accept(Local())
    let _: CustomStringConvertible = Other.Item()
}

final class TaskInput {}
struct Extra: Other.TaskInput {}
func send(_ target: Other.Item, _ input: Int, _ local: TaskInput) {
    target.submit(input)
    submit(input)
    submit(Extra())
    target.submit(local)
    submit(local)
}
