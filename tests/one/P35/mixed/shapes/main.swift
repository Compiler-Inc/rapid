import Foundation
setvbuf(stdout, nil, _IONBF, 0)
func kv(_ o: NSObject, _ keys: String...) { for k in keys { print(k, o.value(forKey: k) ?? "nil") } }
let a = StrOpt(); kv(a, "title"); a.setValue("y", forKey: "title"); kv(a, "title"); a.setValue(nil, forKey: "title"); kv(a, "title")
let b = StrFull(); kv(b, "title"); b.setValue("z", forKey: "title"); kv(b, "title"); print(b.perform(#selector(StrFull.f(_:)), with: "q").takeUnretainedValue())
let c = Arr(); kv(c, "list", "names", "table"); c.setValue([5], forKey: "list"); print(c.list)
let d = Things(); kv(d, "any", "maybe", "object", "flag", "data", "url", "date"); d.setValue("t", forKey: "any"); d.setValue(false, forKey: "flag"); d.setValue(URL(string: "x:y"), forKey: "url"); print(d.any, d.flag, d.url as Any)
typealias F = @convention(c) (AnyObject, Selector, Int, UnsafeMutablePointer<NSError?>) -> UnsafeRawPointer?
func objc(_ o: NSObject, _ s: Selector, _ n: Int) { var e: NSError?; let f = unsafeBitCast(o.method(for: s), to: F.self); let r = f(o, s, n, &e); print(r != nil, e?.code ?? 0) }
objc(Err(), #selector(Err.f(_:)), 1); objc(Err(), #selector(Err.f(_:)), -1); objc(ErrVal(), #selector(ErrVal.f(_:)), 1); objc(ErrVal(), #selector(ErrVal.f(_:)), -2)
print((try? ErrInit(t: 1)) != nil, (try? ErrInit(t: -1)) != nil, FailInit(n: 1) != nil, FailInit(n: -1) != nil)
let e = Conforms(); kv(e, "title", "count"); (e as Named).title = "p"; print((e as Named).title as Any, (e as Named).count as Any)
print(Conv(m: 1).n, ConvB(m: 2).n, ConvB(n: 2).k, made(Req.self).n, (made(ReqB.self) as! ReqB).k)
do { let x = Bye(name: "a"), y = ByeBye(name: "b"); x.kids = [y]; y.up = x }
do { let z = ByeBye(name: "c"); weak var w = z; autoreleasepool { _ = [z] as NSArray }; print(w != nil) }
let g = Blocks(); g.block = { print("block") }; (g.value(forKey: "block") as AnyObject).perform(NSSelectorFromString("invoke")); print(g.with(4)); g.run { print($0) }
let h = Structs(); kv(h, "r", "d", "f", "u8", "i16"); h.setValue(250, forKey: "u8"); print(h.u8)
let i = Copy(o: a); print(i.value(forKey: "o") as AnyObject === a, i.value(forKey: "u") as AnyObject === a); kv(i, "z"); let m = NSMutableString(string: "m"); i.s = m; m.append("n"); print(i.s)
let j = Cls(); kv(j, "cls", "t"); print(j.sel, j.me() === j)
