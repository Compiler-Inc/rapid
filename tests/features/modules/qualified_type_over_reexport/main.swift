import Base
import Bridge

struct Box<T> {
    let n: Int
    init() { n = 0 }
    init() where T == Bridge.Tag { n = 1 }
}
print(Box<Bridge.Tag>().n, Box<Base.Tag>().n, Box<Bridge.Token>().n)
