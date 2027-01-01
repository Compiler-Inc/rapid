import Distributed

protocol Service: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem {
    func read() async -> Int
}

distributed actor Counter: Service {
    typealias ActorSystem = LocalTestingDistributedActorSystem
    var value = 41
    func read() async -> Int {
        value += 1
        return value
    }
}

func request(_ service: any Service) async -> Int? {
    await service.whenLocal { local in await local.read() }
}

let worker = Counter(actorSystem: LocalTestingDistributedActorSystem())
print(await request(worker) ?? -1)
print(await request(worker) ?? -1)
