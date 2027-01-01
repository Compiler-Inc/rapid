import Foundation

func show(_ name: String, _ original: NSError, _ body: () throws -> Int) {
    do {
        print(name, try body())
    } catch {
        let same = (error as NSError) === original
        print(name, same, type(of: error), type(of: error as NSError), (error as NSError).code)
    }
}

let plain = NSError(domain: "plain", code: 8)
let problem = Problem(domain: "problem", code: 9)
let lost = URLError(.badURL)
show("plain", plain) { try read(.failure(plain)) }
show("subclass", problem) { try read(.failure(problem as NSError)) }
show("value", plain) { try read(.success(41)) }
show("text", plain) { try length(.success("four")) }
show("no text", problem) { try length(.failure(problem)) }
show("problem", problem) { try read(problem: .failure(problem)) }
show("url", lost as NSError) { try read(url: .failure(lost)) }
show("any", problem) { try read(any: .failure(problem)) }
show("generic problem", problem) { try read(generic: Result<Int, Problem>.failure(problem)) }
show("generic url", lost as NSError) { try read(generic: Result<Int, URLError>.failure(lost)) }
let long = String(repeating: "long ", count: 9)
show("long text", plain) { try length(.success(long)) }
show("after", plain) { try after(long, .success(1)) }
show("not after", problem) { try after(long, .failure(problem)) }
