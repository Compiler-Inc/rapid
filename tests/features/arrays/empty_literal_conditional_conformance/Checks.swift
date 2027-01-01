import Foundation

protocol ByteTag {}
extension Array: ByteTag where Element == UInt8 {}

protocol CountTag {}
extension Array: CountTag where Element == Int {}

protocol AnyTag {}
extension Array: AnyTag {}

func describeByte<T: ByteTag>(_ value: T) -> String {
    "\(T.self)"
}

func describeCount<T: CountTag>(_ value: T) -> String {
    "\(T.self)"
}

func describeAny<T: AnyTag>(_ value: T) -> String {
    "\(T.self)"
}

func describeComposed<T: Collection & ByteTag>(_ value: T) -> String {
    "\(T.self)"
}

func sinkPacket<P: DataProtocol>(payload: P) -> String {
    "\(P.self):\(payload.count)"
}

func forwardPacket<P: DataProtocol>(payload: P? = nil) -> String {
    if let p = payload {
        return sinkPacket(payload: p)
    } else {
        return sinkPacket(payload: [])
    }
}
