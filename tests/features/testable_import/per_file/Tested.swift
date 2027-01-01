@testable import Lib

func tested() {
    print(pick(3), Box().get(3), Box().get(""), inner(3), 1 <+> 2, Item().text(), nobody, Box.level2, separator: ", ")
    print(Space.Item().text(), type(of: Space.Known()))
}
