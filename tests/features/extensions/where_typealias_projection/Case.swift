protocol BaseCodec {}

protocol ObservingCodec: BaseCodec {
    associatedtype Outbound
}

protocol Sink {
    associatedtype Input
    func accept(_ value: Input) -> Int
}

final class Pipe<Codec: BaseCodec> {
    let codec: Codec
    init(codec: Codec) { self.codec = codec }
}

extension Pipe: Sink where Codec: ObservingCodec {
    typealias Input = Codec.Outbound
    func accept(_ value: Input) -> Int { 1 }
}

struct IntCodec: ObservingCodec {
    typealias Outbound = Int
}

func run() {
    let p = Pipe(codec: IntCodec())
    print(p.accept(42))
}
