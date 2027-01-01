import Distributed

struct Sink: DistributedTargetInvocationResultHandler {
    typealias SerializationRequirement = Codable
    func onReturn<S: Codable>(value: S) async throws { print(value) }
    func onReturnVoid() async throws {}
    func onThrow<E: Error>(error: E) async throws {}
}

final class Transport: DistributedActorSystem, @unchecked Sendable {
    typealias ActorID = String
    typealias InvocationEncoder = LocalTestingInvocationEncoder
    typealias InvocationDecoder = LocalTestingInvocationDecoder
    typealias SerializationRequirement = Codable
    typealias ResultHandler = Sink
    func resolve<Act>(id: ActorID, as t: Act.Type) throws -> Act? where Act: DistributedActor, Act.ID == ActorID { nil }
    func assignID<Act>(_ t: Act.Type) -> ActorID where Act: DistributedActor, Act.ID == ActorID { "test" }
    func actorReady<Act>(_ a: Act) where Act: DistributedActor, Act.ID == ActorID {}
    func resignID(_ id: ActorID) {}
    func makeInvocationEncoder() -> InvocationEncoder { LocalTestingDistributedActorSystem().makeInvocationEncoder() }
    func remoteCall<Act, Err, Res>(on actor: Act, target: RemoteCallTarget, invocation: inout InvocationEncoder, throwing: Err.Type, returning: Res.Type) async throws -> Res where Act: DistributedActor, Act.ID == ActorID, Err: Error, Res: Codable {
        throw Missing()
    }
    func remoteCallVoid<Act, Err>(on actor: Act, target: RemoteCallTarget, invocation: inout InvocationEncoder, throwing: Err.Type) async throws where Act: DistributedActor, Act.ID == ActorID, Err: Error {}
}
struct Missing: Error {}

@available(macOS 15, *)
func complete<System: DistributedActorSystem>(_ system: System, _ sink: System.ResultHandler) async throws {
    let box = UnsafeMutablePointer<Int>.allocate(capacity: 1)
    box.initialize(to: 71)
    defer { box.deinitialize(count: 1); box.deallocate() }
    try await system.invokeHandlerOnReturn(handler: sink, resultBuffer: UnsafeRawPointer(box), metatype: Int.self)
}
if #available(macOS 15, *) { try await complete(Transport(), Sink()) }
