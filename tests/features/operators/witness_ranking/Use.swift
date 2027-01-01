func runDiv<T: Div>(_ a: T, _ b: T) -> T { a / b }
func runBase<T: Base>(_ a: T, _ b: T) -> T { a / b }
func runLow<T: Low>(_ a: T, _ b: T) -> T { a / b }
func runSame<T: SameParam>(_ a: T, _ b: T) -> T { a / b }
func runImported<T: ImportedDiv>(_ a: T, _ b: T) -> T { a / b }
func runEq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
