func nested(_ n: Int) throws -> Int { try pick(true, pick(n > 0, ask(-n), 5), 1) }
func use() {
    // What the closure throws stays in `safe`; `pick` throws it on.
    print(safe(try ask(2)), safe(try ask(-2)), safe(4), pick(true, 1, 2))
    do { print(try pick(false, ask(-1), 2)); print(try pick(true, ask(-1), 2)) } catch { print("got", error) }
    do { print(try typed(3)); print(try typed({ () throws(Bad) in throw .n(7) }())) } catch { print("got", error) }
    print((try? nested(0)) as Any, (try? nested(1)) as Any, safe(try nested(4)))
}
