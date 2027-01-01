extension Tag: CustomStringConvertible { var description: String { self == .a ? "A" : "B" } }
extension Mode: CustomStringConvertible { var description: String { self == .off ? "off" : "on" } }
