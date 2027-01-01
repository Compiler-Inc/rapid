func f(_ r: Result<Int, any Error>) -> Int { switch r { case .failure: return 0; case .success: return 1 } }
func g(_ r: Result<Int, any Error>) -> Int { if case .success(let n) = r { return n }; return 0 }
enum E { case a(Int, b: String), c, d(Int) }
func h(_ e: E) -> Int { switch e { case .a: return 1; case .c: return 2; case .d: return 3 } }
print(f(.success(1)), g(.success(1)), h(.c))
