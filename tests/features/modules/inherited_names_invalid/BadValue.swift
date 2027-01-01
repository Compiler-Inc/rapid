import Marks

struct Payload {}
struct Wrong: Tagged {
    typealias Tagged = Int
    let value: Payload
}
