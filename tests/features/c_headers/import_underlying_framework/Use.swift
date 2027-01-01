public func fwRun(_ value: Int32, _ factor: Int32) -> Int32 {
    let box = FwBox(value: value)
    return fwSecondFile(box, factor)
}
