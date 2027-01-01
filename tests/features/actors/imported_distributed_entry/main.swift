import Distributed
import Services

if #available(macOS 15, *) {
    let system = LocalTestingDistributedActorSystem()
    let service = Service(actorSystem: system)
    print(try await service.increment(41))
}
