let w = rawTypeBits(Widget.self)
let g = rawTypeBits(Gadget.self)
let n = rawTypeBits(Int.self)

print("force:", recoverForce(w).tag, recoverForce(g).tag)
print("opt:", recoverOptional(w)?.tag ?? "none", recoverOptional(g)?.tag ?? "none", recoverOptional(n)?.tag ?? "none")
print("any:", String(reflecting: recoverAny(w)), String(reflecting: recoverAny(n)))
print("sizes:", sizeOf(Any.Type.self), sizeOf(Marker.Type.self), sizeOf((any Marker).Type.self), sizeOf(AnyObject.Type.self))
print("obj:", String(reflecting: recoverAnyObject(g)))

let _: Any.Type.Protocol = Any.Type.self
let _: Any.Type.Type.Protocol = Any.Type.Type.self
let _: Any.Protocol.Type = Any.Protocol.self
let _: Marker.Type.Protocol = BareMarker.Type.self
let _: Marker.Type.Type.Protocol = MarkerMeta.Type.self
let _: Marker.Protocol.Type = ExistMarker.Type.self
let _: Marker.Protocol.Type = (any Marker).Type.self
let _: AnyObject.Type.Protocol = AnyObject.Type.self
let _: Int.Type.Type = Int.Type.self

describe("anyType", Any.Type.self)
describe("anyTypeType", Any.Type.Type.self)
describe("anyProto", Any.Protocol.self)
describe("bareMeta", BareMarker.Type.self)
describe("metaMeta", MarkerMeta.Type.self)
describe("existMeta", ExistMarker.Type.self)
describe("anyObjMeta", AnyObject.Type.self)
describe("intMeta", Int.Type.self)
