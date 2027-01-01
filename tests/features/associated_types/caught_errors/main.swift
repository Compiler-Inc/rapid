for n in [1, 3, 9] {
    print(caught(Loose(n: n)), caught(Wide(n: n)), caught(Strict(n: n)), caught(Quiet(n: n)), separator: ", ")
    print(pattern(Loose(n: n)), pattern(Wide(n: n)), pattern(Strict(n: n)), pattern(Quiet(n: n)), separator: ", ")
    var log: [String] = []
    print((try? again(Loose(n: n), &log)) as Any, (try? again(Strict(n: n), &log)) as Any, log)
    do { print(try through(Loose(n: n))) } catch { print("loose", error) }
    do { print(try through(Wide(n: n))) } catch { print("wide", error) }
    print(held(n), held(n + 1))
}
