let inner = InnerCallback(tag: 11, optTag: 22, cb: { 33 }, direct: { 44 })
let full = OuterHolder(
    inner: inner,
    cb: { 55 },
    optCB: { 66 },
    curried: { { $0 + 100 } },
    handlers: [{ $0 * 3 }]
)
let empty = OuterHolder(inner: nil, cb: nil, optCB: nil, curried: nil, handlers: [])

print(bindHolder(full))
print(bindHolder(nil))
print(bindCurried(full), bindCurried(empty))

let s1 = ShadowedCallback(handler: { 7 })
let s2 = ShadowedCallback(handler: nil)
print(s1.runBare(), s1.runShorthand(), s1.runMember(), s2.runBare(), s2.runShorthand(), s2.runMember(), s1.handler(9))

let sub1 = ConcreteCallbackSub({ 8 })
let sub2 = ConcreteCallbackSub(nil)
print(sub1.fireShorthand(), sub1.fireMember(), sub2.fireShorthand(), sub2.fireMember())

let box1 = GenericCallbackBox<(() -> Int)?>(value: { 9 })
let box2 = GenericCallbackBox<(() -> Int)?>(value: nil)
print(box1.invokeShorthand(), box1.invokeMember(), box2.invokeShorthand(), box2.invokeMember())

let p1 = ProtocolHolder(callback: { 10 })
let p2 = ProtocolHolder(callback: nil)
print(p1.invokeProtocol(), p2.invokeProtocol())
