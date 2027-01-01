import Foundation

func key() -> String { NSLocalizedDescriptionKey }
func missing() -> Int { NSNotFound }
func name() -> Notification.Name { .NSSystemClockDidChange }
func domain() -> String { NSCocoaErrorDomain }
func empty() -> [String: Any] { [:] }
