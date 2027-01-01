import Foundation

func code(_ body: () throws -> Void) -> Int {
    do { try body(); return 0 } catch { return (error as NSError).code }
}

func run() throws {
    let job = Job(), full = try Job(text: "words")
    print(code { try job.run(0) }, code { try job.run(3) })
    print(try full.load(), code { _ = try job.load() }, (try? job.load()) ?? "nothing")
    print(try job.lines(ofFile: "a/b/c"))
    print(code { _ = try Job(text: "") }, (try? Job(text: "")) == nil)
    var e: NSError?
    print(job.check(&e), e!.code, e!.domain)
}
