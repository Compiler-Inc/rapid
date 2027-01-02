public enum Tree {
    case leaf(String)
    case branch(String, [(String, String?)], [Tree])
    case group([Tree])
}
