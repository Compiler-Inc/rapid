protocol RuleBase {}

class BaseReader {
    func handle(_ value: Int) -> Int { value }
    func handle(_ text: String) -> Int { text.count }
}

class BaseWriter {
    func handle(_ value: Int) -> Bool { value > 0 }
    func handle(_ text: String) -> Bool { !text.isEmpty }
}

class ReadRule: BaseReader, RuleBase {}
class WriteRule: BaseWriter, RuleBase {}

final class SampleReader: ReadRule {
    override func handle(_ value: Int) -> Int { value + 10 }
    override func handle(_ text: String) -> Int { text.count + 100 }
}

final class SampleWriter: WriteRule {
    override func handle(_ value: Int) -> Bool { value == 7 }
    override func handle(_ text: String) -> Bool { text == "yes" }
}

class Runner {
    var out: [String] = []
    func apply<R: ReadRule, N>(_ fn: (R) -> (N) -> Int, to value: N, make: () -> R) {
        out.append("r:\(fn(make())(value))")
    }
    func apply<R: WriteRule, N>(_ fn: (R) -> (N) -> Any, to value: N, make: () -> R) {
        out.append("w:\(fn(make())(value))")
    }
}
