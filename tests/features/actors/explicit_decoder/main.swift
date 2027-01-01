import Distributed

struct Source: DistributedTargetInvocationDecoder {
    typealias SerializationRequirement = any Codable
    mutating func decodeGenericSubstitutions() throws -> [Any.Type] { [] }
    mutating func decodeNextArgument<T: Codable>() throws -> T { 37 as! T }
    mutating func decodeReturnType() throws -> Any.Type? { nil }
    mutating func decodeErrorType() throws -> Any.Type? { nil }
}

@available(macOS 15, *)
func read<D: DistributedTargetInvocationDecoder>(_ source: inout D) throws -> Int
where D.SerializationRequirement == any Codable {
    try source.decodeNextArgument()
}

var source = Source()
if #available(macOS 15, *) { print(try read(&source)) }
