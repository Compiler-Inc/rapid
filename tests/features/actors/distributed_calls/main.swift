import Distributed

struct Writer: DistributedTargetInvocationEncoder {
    typealias SerializationRequirement = Codable
    mutating func recordGenericSubstitution<T>(_ t: T.Type) throws { print("generic", t) }
    mutating func recordArgument<V: Codable>(_ a: RemoteCallArgument<V>) throws { print(a.name, a.value) }
    mutating func recordReturnType<R: Codable>(_ t: R.Type) throws { print(R.self) }
    mutating func recordErrorType<E: Error>(_ t: E.Type) throws { print("can throw") }
    mutating func doneRecording() throws { print("done") }
}

final class Transport: DistributedActorSystem, @unchecked Sendable {
    typealias ActorID = String
    typealias InvocationEncoder = Writer
    typealias InvocationDecoder = LocalTestingInvocationDecoder
    typealias SerializationRequirement = Codable
    typealias ResultHandler = LocalTestingInvocationResultHandler
    func resolve<Act>(id: ActorID, as t: Act.Type) throws -> Act? where Act: DistributedActor, Act.ID == ActorID { nil }
    func assignID<Act>(_ t: Act.Type) -> ActorID where Act: DistributedActor, Act.ID == ActorID { "test" }
    func actorReady<Act>(_ a: Act) where Act: DistributedActor, Act.ID == ActorID {}
    func resignID(_ id: ActorID) {}
    func makeInvocationEncoder() -> InvocationEncoder { Writer() }
    nonisolated(nonsending) func remoteCall<Act, Err, Res>(on actor: Act, target: RemoteCallTarget,
        invocation: inout InvocationEncoder, throwing: Err.Type, returning: Res.Type) async throws -> Res
        where Act: DistributedActor, Act.ID == ActorID, Err: Error, Res: Codable {
        MainActor.preconditionIsolated()
        print(target.identifier.hasSuffix("FTE"))
        return 64 as! Res
    }
    nonisolated(nonsending) func remoteCallVoid<Act, Err>(on actor: Act, target: RemoteCallTarget,
        invocation: inout InvocationEncoder, throwing: Err.Type) async throws
        where Act: DistributedActor, Act.ID == ActorID, Err: Error {
        MainActor.preconditionIsolated()
        print("void")
    }
}

@available(macOS 15, *)
distributed actor Worker {
    typealias ActorSystem = Transport
    distributed func compute(_ n: Int, by step: Int) -> Int { n + step }
    distributed func notify() async throws { print("local notice") }
    distributed func identify<T: Codable & Sendable>(_ x: T) -> T { x }
}
@available(macOS 15, *)
@MainActor func test() async throws {
    let sys = Transport()
    let local = Worker(actorSystem: sys)
    print(try await local.compute(2, by: 3))
    let other = try Worker.resolve(id: "peer", using: sys)
    try await other.notify()
    print(try await other.identify(1))
    print(try await other.compute(2, by: 3))
}
if #available(macOS 15, *) { try await test() }
