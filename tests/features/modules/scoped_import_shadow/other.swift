import Alpha

func alphaPacketTag() -> String {
    let p: Packet = .raw(3)
    if case .raw(let n) = p { return "raw-\(n)" }
    return "none"
}
