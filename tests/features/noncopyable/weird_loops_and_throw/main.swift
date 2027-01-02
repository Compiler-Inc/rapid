// ~Copyable conditional consumption in loops, throwing functions, optional ~Copyable
enum NCErr: Error { case fail(Int) }
var log: [String] = []

struct Resource: ~Copyable {
    var id: Int
    init(_ id: Int) { self.id = id; log.append("+\(id)") }
    consuming func release() -> Int {
        let v = id
        log.append("!\(v)")
        discard self
        return v
    }
    deinit { log.append("-\(id)") }
}

func maybeConsume(_ r: consuming Resource, failAt: Int) throws -> Int {
    if r.id == failAt {
        throw NCErr.fail(r.id)
    }
    return r.release() * 2
}

for i in 1...4 {
    do {
        let v = try maybeConsume(Resource(i), failAt: 3)
        print("ok:\(v)")
    } catch NCErr.fail(let k) {
        print("err:\(k)")
    }
}

var opt: Resource? = Resource(10)
if let taken = opt.take() {
    print("taken=\(taken.release())")
}
print("optNil=\(opt == nil)")

func makeMaybe(_ flag: Bool) -> Resource? {
    flag ? Resource(20) : nil
}
if case .some(let r) = makeMaybe(true) {
    print("got=\(r.id)")
}
_ = makeMaybe(false)
print(log.joined(separator: ","))
