func advance(_ walker: inout any Walker, steps: Int) {
    for _ in 0..<steps {
        walker.step()
    }
}

func leap(_ walker: any Walker, by distance: Int) -> String {
    var local = walker
    let old = local.jump(by: distance)
    local.step()
    return "\(old) -> \(local.position)"
}
