public struct container: Codable, Sendable { public var n = 1; public init() {} }
public struct decoder: Codable, Sendable { public var n = 2; public init() {} }
public struct Uses: Codable { public var a = container(); public var b = decoder(); public var c: decoder?; public init() {} }
