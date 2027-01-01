import CoreGraphics
import Foundation

func exerciseDevice(_ d: Device) -> String {
    let n = d.bump(2)
    return "\(d.describe())|\(n)|\(d.tag())|\(d.status())"
}

func exerciseMeta(_ t: Device.Type, name: String) -> String {
    let made = t.init(label: name)
    return "\(t.kind()):\(made.describe())"
}

func exerciseInspector(_ i: Inspector) -> String {
    var b = ObjCBool(false)
    i.flip(&b)
    var r = i.frame
    let a = i.area(&r)
    let ok = i.check(a == 12 && b.boolValue)
    return "\(Inspector.title()):\(i.report()):\(a):\(ok)"
}

func exerciseHolder(_ h: Holder<Int>) -> String {
    "\(type(of: h).flavor()):\(h.read())"
}

func exerciseRenamed(_ b: RenamedBox) -> Int {
    b.compute()
}

func exerciseDecoder() -> Int {
    let dec = CustomDecoder()
    dec.dateDecodingStrategy = .iso8601
    _ = dec.dateDecodingStrategy
    let data = Data("42".utf8)
    return (try? dec.decode(Int.self, from: data)) ?? -1
}

func runAll() {
    let d = Device(label: "a")
    let m = Meter(label: "b")
    let s = SmartMeter(label: "c")
    print(exerciseDevice(d))
    print(exerciseDevice(m))
    print(exerciseDevice(s))
    print(exerciseMeta(Device.self, name: "x"))
    print(exerciseMeta(Meter.self, name: "y"))
    print(exerciseMeta(SmartMeter.self, name: "z"))

    let insp = Inspector()
    print(exerciseInspector(insp))
    insp.optKey = .isDirectoryKey
    print(insp.report())

    print(exerciseHolder(Holder(7)))
    print(exerciseHolder(IntHolder(7)))

    print(exerciseRenamed(RenamedBox(5)), exerciseRenamed(RenamedSubBox(5)))
    print(exerciseDecoder())
}
