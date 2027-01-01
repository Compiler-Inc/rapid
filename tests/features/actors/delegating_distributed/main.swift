import Distributed

distributed actor Worker {
    typealias ActorSystem = LocalTestingDistributedActorSystem
    let value: Int

    init(value: Int, on system: ActorSystem) async throws {
        self.value = value
    }

    init(start: Int, system: ActorSystem) async throws {
        try await self.init(value: start, on: system)
        await Task.yield()
    }
}

let system = LocalTestingDistributedActorSystem()
let worker = try await Worker(start: 42, system: system)
let resolved = try Worker.resolve(id: worker.id, using: system)
print(resolved === worker)
print(await resolved.whenLocal { $0.value } ?? -1)
