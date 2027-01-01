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
    func assignID<Act>(_ t: Act.Type) -> ActorID where Act: DistributedActor, Act.ID == ActorID { print("assign"); return "test" }
    func actorReady<Act>(_ a: Act) where Act: DistributedActor, Act.ID == ActorID { print("ready") }
    func resignID(_ id: ActorID) { print("resign", id) }
    func makeInvocationEncoder() -> InvocationEncoder { LocalTestingDistributedActorSystem().makeInvocationEncoder() }
    func remoteCall<Act, Err, Res>(on actor: Act, target: RemoteCallTarget, invocation: inout InvocationEncoder, throwing: Err.Type, returning: Res.Type) async throws -> Res where Act: DistributedActor, Act.ID == ActorID, Err: Error, Res: Codable {
        return 64 as! Res
    }
    func remoteCallVoid<Act, Err>(on actor: Act, target: RemoteCallTarget, invocation: inout InvocationEncoder, throwing: Err.Type) async throws where Act: DistributedActor, Act.ID == ActorID, Err: Error {}
}
final class Token: Sendable {
    init() { print("created") }
    deinit { print("released") }
}
@available(macOS 15, *)
distributed actor Worker {
    typealias ActorSystem = Transport
    let token = Token()
    let number: Int
    init(start: Int, transport: Transport) { number = start; print(number) }
    deinit { print("finished") }
}
@available(macOS 15, *)
func test() throws {
    let sys = Transport()
    do {
        let local = Worker(start: 8, transport: sys)
        print(local.id, __isRemoteActor(local))
    }
    let other = try Worker.resolve(id: "peer", using: sys)
    print(other.id, __isRemoteActor(other))
}
if #available(macOS 15, *) { try test() }
