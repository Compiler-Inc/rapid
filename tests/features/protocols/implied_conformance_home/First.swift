extension Early: Boxed {}               // the first file
extension Direct: Boxed {}              // Named follows from Sized, which another file states
extension Around: Scene {}              // Scene implies Drawn, which another file states
extension Reversed: Drawn {}
extension Pair: Boxed where T: Named {}
@available(macOS 99, iOS 99, *) extension Future: Boxed {}
extension Base: Boxed {}
