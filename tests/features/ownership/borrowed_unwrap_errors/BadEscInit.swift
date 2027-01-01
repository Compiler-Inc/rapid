struct EscFnHolder { let fn: () -> Void; init(_ fn: @escaping () -> Void) { self.fn = fn } }
func badEscInit(_ fn: borrowing @escaping () -> Void) -> EscFnHolder { EscFnHolder(fn) }
