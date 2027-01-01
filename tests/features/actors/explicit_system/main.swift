import Distributed

distributed actor Worker {
    typealias ActorSystem = LocalTestingDistributedActorSystem
    let value: Int

    init(value: Int, on system: ActorSystem) {
        self.value = value
        self.actorSystem = system
    }
}

let system = LocalTestingDistributedActorSystem()
let worker = Worker(value: 42, on: system)
let resolved = try Worker.resolve(id: worker.id, using: system)
print(resolved === worker)
print(await resolved.whenLocal { $0.value } ?? -1)
