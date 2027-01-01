enum Step: Int {
    case zero = 0
    case one = 1
    func advanced(by n: Int) -> Step {
        Step(rawValue: self.rawValue + n) ?? .zero
    }
}

func classify(_ s: Step) -> String {
    switch s {
    case .zero: return "zero"
    case .zero.advanced(by: 1): return "one"
    default: return "other"
    }
}

print(classify(.zero))
print(classify(.one))
