public protocol Handler: AnyObject {}
public protocol InboundHandler: Handler {}
public protocol OutboundHandler: Handler {}

public protocol Decoder {
    associatedtype OutboundIn
}

public protocol WriteObservingDecoder: Decoder {
    mutating func write(data: OutboundIn)
}

public final class FramingHandler<D: Decoder>: InboundHandler {
    public var decoder: D
    public init(_ decoder: D) { self.decoder = decoder }
}

extension FramingHandler: OutboundHandler where D: WriteObservingDecoder {
    public func write(data: D.OutboundIn) {
        self.decoder.write(data: data)
    }
}

public struct Pipeline {
    public init() {}
    public func addHandler<H: Handler>(_ h: H) -> String { "any" }
    public func addHandler<H: InboundHandler & OutboundHandler>(_ h: H) -> String { "both" }
    public func addHandler<H: InboundHandler>(_ h: H) -> String { "in" }
    public func addHandler<H: OutboundHandler>(_ h: H) -> String { "out" }
}
