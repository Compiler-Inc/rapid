struct CheckError {
    let reason: String
}

struct CheckContext<Subject> {
    let subject: Subject
}

struct Rule<Subject> {
    let check: (CheckContext<Subject>) -> [CheckError]
    let predicate: (CheckContext<Subject>) -> Bool

    init(
        description: String? = nil,
        check: @escaping (CheckContext<Subject>) -> [CheckError],
        when: @escaping (CheckContext<Subject>) -> Bool = { _ in true }
    ) {
        self.check = check
        self.predicate = when
    }

    init(
        description: String,
        check: @escaping (CheckContext<Subject>) -> Bool,
        when: @escaping (CheckContext<Subject>) -> Bool = { _ in true }
    ) {
        self.init(
            description: description,
            check: { ctx in check(ctx) ? [] : [CheckError(reason: description)] },
            when: when
        )
    }

    func run(_ subject: Subject) -> String {
        let ctx = CheckContext(subject: subject)
        guard predicate(ctx) else { return "skip" }
        let errs = check(ctx)
        return errs.isEmpty ? "pass" : "fail:\(errs[0].reason)"
    }
}

func == <T, U: Equatable>(lhs: KeyPath<CheckContext<T>, U>, rhs: U) -> (CheckContext<T>) -> Bool {
    { $0[keyPath: lhs] == rhs }
}

func == <T, U: Equatable>(lhs: KeyPath<T, U>, rhs: U) -> (CheckContext<T>) -> Bool {
    { $0.subject[keyPath: lhs] == rhs }
}

func != <T, U: Equatable>(lhs: KeyPath<CheckContext<T>, U>, rhs: U) -> (CheckContext<T>) -> Bool {
    { $0[keyPath: lhs] != rhs }
}

func != <T, U: Equatable>(lhs: KeyPath<T, U>, rhs: U) -> (CheckContext<T>) -> Bool {
    { $0.subject[keyPath: lhs] != rhs }
}

func > <T, U: Comparable>(lhs: KeyPath<CheckContext<T>, U>, rhs: U) -> (CheckContext<T>) -> Bool {
    { $0[keyPath: lhs] > rhs }
}

func > <T, U: Comparable>(lhs: KeyPath<T, U>, rhs: U) -> (CheckContext<T>) -> Bool {
    { $0.subject[keyPath: lhs] > rhs }
}

func || <T>(
    lhs: @escaping (CheckContext<T>) -> [CheckError],
    rhs: @escaping (CheckContext<T>) -> [CheckError]
) -> (CheckContext<T>) -> [CheckError] {
    { lhs($0) + rhs($0) }
}

func || <T>(
    lhs: @escaping (CheckContext<T>) -> Bool,
    rhs: @escaping (CheckContext<T>) -> Bool
) -> (CheckContext<T>) -> Bool {
    { lhs($0) || rhs($0) }
}

enum Location { case path, query, header }

struct Doc {
    let paths: [Int]
    let ref: Int?
    let loc: Location
}

let nonEmpty: Rule<Doc> = .init(description: "nonEmpty", check: \.paths.count > 0)
let emptySubject: Rule<Doc> = .init(description: "empty", check: \.subject.paths.isEmpty == false)
let hasRef: Rule<Doc> = .init(description: "hasRef", check: { _ in return true }, when: \.ref != nil)
let validLoc: Rule<Doc> = .init(description: "loc", check: \.loc == .path || \.loc == .query, when: \.ref != nil)

let d1 = Doc(paths: [1], ref: 9, loc: .path)
let d2 = Doc(paths: [], ref: nil, loc: .header)
print(nonEmpty.run(d1), nonEmpty.run(d2))
print(emptySubject.run(d1), emptySubject.run(d2))
print(hasRef.run(d1), hasRef.run(d2))
print(validLoc.run(d1), validLoc.run(d2))
