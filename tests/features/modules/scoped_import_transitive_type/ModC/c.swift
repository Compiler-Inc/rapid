import ModB
import class ModA.Other

public final class Holder {
    public let tag: String
    public init(thing: Thing) {
        self.tag = thing.tag
    }
}
