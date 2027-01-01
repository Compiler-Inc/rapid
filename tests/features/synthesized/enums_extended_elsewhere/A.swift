import Combine
enum Mode { case on(Int), off }
struct Holder: Equatable { let m: Just<Mode>; let r: Just<Tag> }
enum Tag { case a, b }
extension Mode: Hashable {}
