infix operator /-/ : MultiplicationPrecedence

func /-/ (left: Int, right: Int) -> Int { left / right - 1 }

struct Path {
    let text: String
    static func / (left: Path, right: String) -> Path { Path(text: left.text + "/" + right) }
}

func quotients(_ a: Int, _ b: Int, _ c: Int) -> [Int] {
    [a / b / c, a/b/c, (a/b)/c, a /-/ b]
}

func join() -> String {
    (Path(text: "usr") / "local"/"bin").text
}
