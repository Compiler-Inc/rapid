func plain() -> ReferenceWritableKeyPath<Part, Int> { \Part.plain }
func made() -> ReferenceWritableKeyPath<Part, Int> { \Part.made }
func isOn() -> KeyPath<Part, Bool> { \Part.isOn }
func last() -> ReferenceWritableKeyPath<Part, Int> { \Part.last }
func held() -> ReferenceWritableKeyPath<Holder, Int> { \Holder.part.made }
