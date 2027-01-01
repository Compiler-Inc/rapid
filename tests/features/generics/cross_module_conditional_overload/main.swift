import Lib

public struct Req {}
public struct Resp {}
public struct ClientReq {}
public struct ClientResp {}

public struct Codec<In, Out>: Decoder {
    public typealias OutboundIn = Out
    public init() {}
}

extension Codec: WriteObservingDecoder where In == ClientResp, Out == ClientReq {
    public mutating func write(data: ClientReq) {}
}

let p = Pipeline()
let server = FramingHandler(Codec<Req, Resp>())
let client = FramingHandler(Codec<ClientResp, ClientReq>())
print(p.addHandler(server), p.addHandler(client))
