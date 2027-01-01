class Base {
    var log: [String] = []
    init() { log.append("base") }
    func run() { log.append("run") }
    #if os(macOS)
    func only() -> Int { 1 }
    class var tag: String { "B" }
    #endif
}
final class Sub: Base {
    #if os(macOS)
    private var extra = 5
    override func only() -> Int { super.only() + extra }
    override class var tag: String { "S" }
    #endif
    #if DEBUG
    override init() { super.init(); log.append("debug") }
    #else
    override init() {
        super.init()
        log.append("release")
    }
    #endif
    override func run() {
        #if !DEBUG
        super.run()
        #endif
        log.append("sub")
    }
    deinit {
        #if os(macOS)
        print("gone", log.count)
        #endif
    }
}
