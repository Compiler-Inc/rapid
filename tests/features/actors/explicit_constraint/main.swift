import Distributed

struct Writer: DistributedTargetInvocationEncoder {
    typealias SerializationRequirement = any Codable
    mutating func recordGenericSubstitution<T>(_ type: T.Type) throws {}
    mutating func recordArgument<T: Codable>(_ arg: RemoteCallArgument<T>) throws {}
    mutating func recordReturnType<T: Codable>(_ type: T.Type) throws { print(type) }
    mutating func recordErrorType<E: Error>(_ type: E.Type) throws {}
    mutating func doneRecording() throws {}
}

@available(macOS 15, *)
func record<W: DistributedTargetInvocationEncoder>(_ writer: inout W) throws
where W.SerializationRequirement == any Codable {
    try writer.recordReturnType(Int.self)
    try writer.recordReturnType(String.self)
}

var writer = Writer()
if #available(macOS 15, *) { try record(&writer) }
