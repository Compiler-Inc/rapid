func remainingSteps(from stage: Int) -> [String] {
    var steps: [String] = []
    switch stage {
    case 1:
        steps.append("wash")
        fallthrough
    case 2:
        steps.append("cut")
        fallthrough
    case 3:
        steps.append("cook")
    case 4:
        steps.append("serve")
        fallthrough
    default:
        steps.append("clean")
    }
    return steps
}

func describeNumber(_ n: Int) -> String {
    var text = "\(n) is"
    switch n {
    case 2, 3, 5, 7:
        text += " prime and"
        fallthrough
    case 1, 4, 6, 8, 9:
        text += " a digit and"
        fallthrough
    default:
        text += " an integer"
    }
    return text
}
