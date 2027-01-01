import Distributed

protocol WireValue {}
extension Int: WireValue {}

struct Packet: DistributedTargetInvocationEncoder, DistributedTargetInvocationDecoder,
               DistributedTargetInvocationResultHandler {
    typealias SerializationRequirement = WireValue
    mutating func recordGenericSubstitution<T>(_ type: T.Type) throws {}
    mutating func recordArgument<T: WireValue>(_ arg: RemoteCallArgument<T>) throws {
        print(arg.effectiveLabel, arg.value)
    }
    mutating func recordReturnType<T: WireValue>(_ type: T.Type) throws { print(type) }
    mutating func recordErrorType<E: Error>(_ type: E.Type) throws {}
    mutating func doneRecording() throws {}
    mutating func decodeGenericSubstitutions() throws -> [Any.Type] { [] }
    mutating func decodeNextArgument<T: WireValue>() throws -> T { 17 as! T }
    mutating func decodeReturnType() throws -> Any.Type? { nil }
    mutating func decodeErrorType() throws -> Any.Type? { nil }
    func onReturn<T: WireValue>(value: T) async throws { print(value) }
    func onReturnVoid() async throws {}
    func onThrow<E: Error>(error: E) async throws {}
}

@available(macOS 15, *)
func exchange<T>(_ value: T) async throws
where T: DistributedTargetInvocationEncoder & DistributedTargetInvocationDecoder & DistributedTargetInvocationResultHandler {
    var packet = value
    try packet.recordArgument(RemoteCallArgument(label: "key", name: "k", value: 13))
    try packet.recordReturnType(Int.self)
    let value: Int = try packet.decodeNextArgument()
    try await packet.onReturn(value: value)
}

if #available(macOS 15, *) {
    try await exchange(Packet())
}
