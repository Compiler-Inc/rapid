struct P2: ~Copyable { let fd: Int;
init(_ n: Int) { fd = n }
consuming func close() -> Int { let f = fd; return f }
deinit { print("closed", fd) } }
@main struct M { static func main() { let p = P2(3); let r = p.close(); print(r) } }
