struct Brush {
    var size: Int

    @available(macOS 11, iOS 14, *)
    func soft() -> String {
        return "soft \(size)"
    }

    @available(macOS 99, iOS 99, *)
    func holographic() -> String {
        return "holographic \(size)"
    }
}

@available(macOS 99, iOS 99, *)
final class FuturePen {
    let ink = "light"
}

@available(macOS, introduced: 10.15)
func plain(_ brush: Brush) -> String {
    return "plain \(brush.size)"
}
