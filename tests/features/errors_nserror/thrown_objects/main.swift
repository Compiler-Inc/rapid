import Foundation

func say(_ name: String, _ error: any Error, _ original: AnyObject? = nil) {
    let object = error as NSError
    print(name, type(of: error), object.domain, object.code, error is Problem, object is Problem)
    if let original { print(object === original) }
}

let problem = Problem(domain: "given", code: 2)
let lost = URLError(.badURL)
let shared = Shared(5)
do { print(try throwNew(3)) } catch { say("new", error) }
do { print(try throwShared(3)) } catch { say("shared", error, Problem.shared) }
do { print(try throwGiven(problem)) } catch { say("given", error, problem) }
do { print(try throwURL(3)) } catch { say("url", error) }
do { print(try throwAny(problem)) } catch { say("any", error, problem) }
do { print(try throwAny(lost)) } catch { say("any url", error, lost as NSError) }
do { print(try throwWrapped(4)) } catch { say("wrapped", error) }
do { print(try throwObject(shared)) } catch { say("object", error); print((error as? Shared) === shared) }
do { print(try await laterProblem(3)) } catch { say("later", error) }
do { print(try await laterURL(3)) } catch { say("later url", error) }
do { print(try throwCase(3)) } catch { say("case", error) }
do { print(try await laterCase(0), try await laterCase(4)) } catch { say("later case", error) }
