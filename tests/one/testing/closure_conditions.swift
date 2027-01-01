import Testing

private enum Record {
    case count(Int)
    case end
}

@Test func predicateInsideCondition() {
    let records: [Record] = [.count(1), .end, .count(3)]
    var visited = 0
    #expect(records.contains(where: {
        visited += 1
        if case .end = $0 { return true } else { return false }
    }))
    #expect(visited == 2)
}

@Test func predicateReportsFailure() {
    let values = [2, 3, 5]
    withKnownIssue {
        #expect(values.contains(where: { $0 > 10 }), "No element qualifies")
    }
}
