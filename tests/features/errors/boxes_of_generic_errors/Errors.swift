struct Small: Error { let n: Int }
enum Named: Error { case one, pair(String, Int) }
final class Shared: Error { let text: String; init(_ text: String) { self.text = text } }

func boxed<E: Error>(_ e: E) -> any Error { e }
func opened(_ e: some Error) -> any Error { boxed(e) }

protocol Failing { associatedtype Failure: Error; var failure: Failure { get } }
struct Holder<F: Error>: Failing { let failure: F }
func failure(of f: some Failing) -> any Error { f.failure }
