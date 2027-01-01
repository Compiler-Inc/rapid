import Foundation

struct ProblemLoader: Loads {
    let problem: Problem
    func load() throws(Problem) -> Int { throw problem }
}

struct URLLoader: Loads {
    let error: URLError
    func load() throws(URLError) -> Int { throw error }
}
