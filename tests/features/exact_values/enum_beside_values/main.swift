let s = next(State(mode: .slow, armed: true, limit: 60, urgent: false))
print(s.mode, s.armed, s.limit ?? 0, s.urgent, limit(s))
let e = next(State(mode: .fast, armed: false, limit: nil, urgent: true))
print(e.mode, e.armed, e.limit ?? 0, e.urgent, limit(e))
