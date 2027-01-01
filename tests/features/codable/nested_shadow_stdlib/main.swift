let inner = ShadowOuter.Inner(x: ShadowOuter.String(raw: "hi"))
let dInner = try roundTripShadow(inner)
print(dInner == inner, dInner.x.raw)

let plain = ShadowOuter.Plain(count: 7)
let dPlain = try roundTripShadow(plain)
print(dPlain == plain, dPlain.count)

let tag = ShadowOuter.Tag.named(ShadowOuter.String(raw: "ok"))
print(try roundTripShadow(tag) == tag)
