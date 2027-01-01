func show(_ r: Result<Int, any Error>) {
    switch r {
    case .success(let n): print("got \(n)")
    case .failure(let e as Fault): print("fault \(e)")
    case .failure(let e as Trace): print("trace \(e.text)")
    case .failure(let e): print("other \(e)")
    }
}
for n in [1, 12, -3] { show(outcome(n)) }
print(outcomes([4]).map { try! $0.get() }, (try? outcomes([10])[0].get()) ?? "none")

var attempt = Attempt<String, Fault>()
print(attempt.run { () throws(Fault) in try text(0) }, attempt)
print(attempt.run { () throws(Fault) in try text(3) }, attempt)

for n in [1, 0] {
    let f = failure(of: { () throws(Fault) in try text(n) }) { print(n, $0) }
    print(f as Any)
}
