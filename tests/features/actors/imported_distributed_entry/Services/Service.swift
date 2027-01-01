import Distributed

@available(macOS 15, *)
public distributed actor Service {
    public typealias ActorSystem = LocalTestingDistributedActorSystem
}

@available(macOS 15, *)
extension Service {
    public distributed func increment(_ n: Int) -> Int { n + 1 }
}
