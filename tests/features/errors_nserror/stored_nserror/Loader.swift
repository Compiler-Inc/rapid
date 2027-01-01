import Foundation

enum LoadError: Error { case empty }

func load(_ step: Int) throws -> String {
    switch step {
    case 0: throw URLError(.badURL)
    case 1: throw CocoaError(.fileNoSuchFile, userInfo: ["step": 1])
    case 2: throw URLError(.timedOut, userInfo: ["why": "slow"])
    case 3: throw LoadError.empty
    default: return "loaded \(step)"
    }
}

func asError(_ e: URLError) -> any Error { e }
func generic<E: Error>(_ e: E) -> any Error { e }

func typed(_ bad: Bool) throws(URLError) -> Int {
    if bad { throw URLError(.timedOut) }
    return 5
}

func widened(_ e: any Error & CustomNSError) -> any Error { e }
func kept(_ e: URLError?) -> (any Error)? { e }
