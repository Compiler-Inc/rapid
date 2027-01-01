struct K<T, E: Error> { let box: Box<T>; }
final class Box<T> { var v: T?; init() {} }
extension K {
    func put(_ x: T) where E == Never { box.v = x }
    func put(_ x: T) { box.v = x }
    func put() where T == () { self.put(()) }
    func put(with r: Result<T, E>) { switch r { case .success(let v): self.put(v); case .failure: break } }
    func put<Er>(with r: Result<T, Er>) where E == any Error, Er: Error { switch r { case .success(let v): self.put(v); case .failure: break } }
}
