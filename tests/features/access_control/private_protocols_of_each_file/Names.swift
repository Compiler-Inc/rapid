fileprivate protocol Named { var name: String { get } }
extension Named { func hello() -> String { "hello " + name } }

private struct One: Named { var name: String }
fileprivate final class Two: Named { let name = "two" }

func greetings() -> [String] {
    let all: [any Named] = [One(name: "one"), Two()]
    return all.map { $0.hello() }
}

func isNamed(_ value: Any) -> Bool { value is any Named }
