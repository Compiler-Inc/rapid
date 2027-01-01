struct Er: Error {}
print(W<Int, Never>(v: 1, e: nil).a(), W<Int, Er>(v: 1, e: nil).b())
print(W<(), Er>(v: (), e: nil).c(), W<Int, Never>(v: 4, e: nil).d(), W<Int, Er>(v: 4, e: nil).e(3).v)
print(W<Int, Never>(v: 1, e: nil).f())
var w = W<String, Er>(v: "s", e: nil); w.g(); print(w.v)
let k = K<Int, Never>(box: Box()); k.put(3); print(k.box.v as Any)
let u = K<(), any Error>(box: Box()); u.put(); print(u.box.v as Any)
let z = K<Int, any Error>(box: Box()); z.put(with: .success(5)); print(z.box.v as Any)
