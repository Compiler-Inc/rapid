import Records
func dumpFields(_ f: Flags) {
    print(f.kind, f.delta, f.count, f.stamp, f.code, f.tail)
}
func update(_ value: inout UInt32) { value += 1 }
var flags = Flags()
flags.kind = 17
flags.delta = -22
flags.count = 65534
flags.stamp = 1234
flags.tail = 33
flags.code = 800
update(&flags.code)
dumpFields(flags)
withUnsafeMutablePointer(to: &flags) { p in
    p.pointee.delta = -512
    print(p.pointee.kind, p.pointee.delta, p.pointee.count)
}

var v = Kinds()
v.a = 15
v.b = 10
v.c = -63
v.d = -244
v.e = 0xffffffff
v.f = -62511
v.g = -9999999999
print(v.a, v.b, v.c, v.d, v.e, v.f, v.g)
