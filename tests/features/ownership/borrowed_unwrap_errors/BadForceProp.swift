struct PropNote { var text: String }
func badForceProp(_ x: borrowing PropNote?) -> String { x!.text }
