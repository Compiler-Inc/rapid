struct OptFnHolder { let fn: (() -> Void)?; init(_ fn: (() -> Void)?) { self.fn = fn } }
func badOptFnInit(_ fn: borrowing (() -> Void)?) -> OptFnHolder { OptFnHolder(fn) }
