import Distributed

@available(macOS 15, *)
distributed actor Counter {
    typealias ActorSystem = LocalTestingDistributedActorSystem

    distributed func read() -> Int { 7 }
    distributed func read(_ offset: Int) -> Int { read() + offset }
    distributed func indirect() async throws -> Int {
        let peer = self
        return try await peer.read(5)
    }
    distributed func total() -> Int {
        let read = { 2 }
        return read() + self.read(3)
    }
}

if #available(macOS 15, *) {
    let system = LocalTestingDistributedActorSystem()
    let local = Counter(actorSystem: system)
    let resolved = try Counter.resolve(id: local.id, using: system)
    print(local === resolved)
    print(try await resolved.total())
    print(try await resolved.indirect())
}
