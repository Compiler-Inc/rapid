func grown(_ frame: Frame, by n: Int) -> Frame {
    var copy = frame
    copy.size.width += n
    copy.size.height *= n
    return copy
}
