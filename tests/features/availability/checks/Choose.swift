func stroke(_ brush: Brush) -> String {
    if #available(macOS 99, iOS 99, *) {
        return brush.holographic() + FuturePen().ink
    } else if #available(macOS 11, iOS 14, *) {
        return brush.soft()
    }
    return plain(brush)
}

func guarded(_ n: Int) -> Int {
    guard #available(macOS 99, iOS 99, *) else { return n * -2 }
    return n
}

func inverted(_ n: Int) -> String {
    if #unavailable(macOS 99, iOS 99) {
        return "old \(n)"
    }
    return "new \(n)"
}

func combined(_ size: Int?) -> String {
    if let size, size > 10, #available(macOS 12, iOS 15, *) {
        return "large \(size)"
    }
    return "small"
}
