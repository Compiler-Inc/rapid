import Foundation

func say(_ name: String, _ original: NSError, _ body: () throws -> Int) {
    do {
        print(name, try body())
    } catch {
        print(name, type(of: error), (error as NSError) === original)
    }
}

let problem = Problem(domain: "problem", code: 7)
let lost = URLError(.badURL)
let loaders: [(any Loads, NSError)] = [
    (ProblemLoader(problem: problem), problem), (URLLoader(error: lost), lost as NSError),
    (AnyLoader(error: problem), problem), (AnyLoader(error: lost), lost as NSError),
]
for (loader, original) in loaders {
    say("\(type(of: loader))", original) { try loader.load() }
}
say("closure", problem, untyped { () throws(Problem) -> Int in throw problem })
say("url closure", lost as NSError, untyped(url: { () throws(URLError) -> Int in throw lost }))
say("closure value", problem, untyped { () throws(Problem) -> Int in 12 })
