// @dynamicCallable + @autoclosure side effects, short-circuit, throwing
@dynamicCallable
struct Recorder {
    var prefix: String
    func dynamicallyCall(withArguments args: [Int]) -> Int {
        args.reduce(0) { $0 * 10 + $1 }
    }
    func dynamicallyCall(withKeywordArguments args: KeyValuePairs<String, String>) -> String {
        prefix + ":" + args.map { "\($0.key)=\($0.value)" }.joined(separator: "&")
    }
}

var order: [String] = []
func probe(_ tag: String, _ val: Bool) -> Bool {
    order.append(tag)
    return val
}

func myAnd(_ a: @autoclosure () -> Bool, _ b: @autoclosure () -> Bool) -> Bool {
    a() ? b() : false
}

enum ACError: Error { case fail }
func guardAC(_ cond: @autoclosure () throws -> Bool, _ msg: @autoclosure () -> String) -> String {
    do {
        return try cond() ? "ok" : msg()
    } catch {
        return "err:\(msg())"
    }
}

let rec = Recorder(prefix: "q")
print(rec(1, 2, 3, 4))
print(rec(a: "hi", b: "there", a: "again"))
print(myAnd(probe("L1", false), probe("R1", true)))
print(myAnd(probe("L2", true), probe("R2", true)))
print(guardAC(try { order.append("throw"); throw ACError.fail }(), { order.append("msg"); return "fallback" }()))
print(order.joined(separator: ","))
