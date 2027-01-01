class B0 { var p: Int { get { 1 } set {} }; var r: Int { 1 }; var q = 1; subscript(i: Int) -> Int { get { 1 } set {} } }
class D1: B0 { @MainActor override var p: Int { get { 2 } set { } } }
class D2: B0 { @MainActor override var r: Int { get { 2 } } }
class D3: B0 { @MainActor override var q: Int { willSet {} didSet {} } }
class D4: B0 { @MainActor override var q: Int { get { 2 } set {} } }
class D5: B0 { @MainActor override subscript(i: Int) -> Int { get { 2 } set {} } }
