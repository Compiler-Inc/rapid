protocol Endpoint {}
struct LoopEnd: Endpoint { var port: Int }
extension Endpoint where Self == LoopEnd {
    static func local(port: Int) -> Self { LoopEnd(port: port) }
}

protocol Engine { var tag: String { get } }
struct BasicEngine: Engine { var tag: String }

actor Service {
    let summary: String
    init(endpoint: some Endpoint, timeout: Double = 10, engine: some Engine = defaultEngine()) {
        self.summary = "\(engine.tag)"
    }
}

extension Service {
    static func defaultEngine() -> some Engine { BasicEngine(tag: "basic") }
}

let s = Service(endpoint: .local(port: 0))
print(s.summary)
