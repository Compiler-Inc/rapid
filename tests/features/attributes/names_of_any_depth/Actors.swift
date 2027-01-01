@globalActor actor myActor { static let shared = myActor() }
enum space { @globalActor actor Act { static let shared = Act() } }

@myActor func here() -> Bool { myActor.shared.preconditionIsolated(); return true }
@space.Act func there() -> Bool { space.Act.shared.preconditionIsolated(); return true }

func actors() async { print(await here(), await there()) }
