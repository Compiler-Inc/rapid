import Foundation

typealias AF = @convention(block) (NSString?, NSError?) -> Void
typealias EF = @convention(block) (Int, NSString) -> Void
@MainActor func go(_ w: W) async {
  let o = w as NSObject
  for x in [1, -4] { await withCheckedContinuation { k in
    let s = NSSelectorFromString("a:name:completionHandler:"); let block: AF = { print($0 ?? "nil", $1?.code ?? 0, $1?.domain ?? "-"); k.resume() }
    let imp = o.method(for: s); typealias F = @convention(c) (NSObject, Selector, Int, NSString, AF) -> Void
    unsafeBitCast(imp, to: F.self)(o, s, x, "nm", block) } }
  await withCheckedContinuation { k in
    let s = NSSelectorFromString("goWith:completion:"); let block: EF = { print($0, $1); k.resume() }
    typealias F = @convention(c) (NSObject, Selector, Int, EF) -> Void
    unsafeBitCast(o.method(for: s), to: F.self)(o, s, 5, block) }
  let p: any Work = w
  do { print(try await p.a(3, name: "q")); try await p.d(1, on: 2); try await p.d(2, on: 2) } catch { print((error as NSError).code) }
  do { print(try await p.a(-3, name: "q")) } catch { print((error as NSError).domain, (error as NSError).code) }
  await p.b(8); print(await p.c({ 30 }, tail: "four"))
  let r = await w.e(9); print(r.0, r.1)
}
await go(W(10)); await go(V("tt")); await go(V([1.5]))
