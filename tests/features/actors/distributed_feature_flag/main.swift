import Distributed

@available(macOS 15, *)
distributed actor Scale {
    typealias ActorSystem = LocalTestingDistributedActorSystem
    distributed func twice(_ input: Int) -> Int { 2 * input }
}

if #available(macOS 15, *) {
    let scale = Scale(actorSystem: LocalTestingDistributedActorSystem())
    print(try await scale.twice(6))
}
