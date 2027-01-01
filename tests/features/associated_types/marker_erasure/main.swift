import Distributed

func tag(_ x: any DistributedActor) -> String {
    "\(x.id)"
}
@available(macOS 15, *)
distributed actor Agent {
    typealias ActorSystem = LocalTestingDistributedActorSystem
}
if #available(macOS 15, *) {
    let actor = Agent(actorSystem: LocalTestingDistributedActorSystem())
    print(tag(actor) == String(describing: actor.id))
}
