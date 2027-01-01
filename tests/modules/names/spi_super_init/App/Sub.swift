import Lib

final class Sub: Base {
    let value: Int

    init(value: Int) {
        self.value = value
    }
}

func runSub() -> String {
    let s = Sub(value: 7)
    return "\(s.mode) \(s.value)"
}
