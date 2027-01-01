for doc in [Doc(1), Page(2)] {
    print(type(of: doc).own(), type(of: type(of: doc).find(0)), type(of: type(of: doc).find(1)!))
    print(doc.form1(), doc.form2(), doc.form3(), doc.form4(), separator: " | ")
    print(doc.form5(), doc.form6(), doc.form7(), doc.form8(), separator: " | ")
    print(doc.form9(), doc.form10(), doc.form11(), doc.form12(), separator: " | ")
    print(doc.form13(), doc.form14(), doc.form15(), doc.form16(), separator: " | ")
    print(doc.form17(), doc.form18(), doc.form19(), doc.form20(), separator: " | ")
    print(doc.form21(), doc.form22(), doc.form23(), doc.form24(), separator: " | ")
    print(doc.form25(), doc.form26(), doc.form27(), doc.form28(), separator: " | ")
    print(doc.form29(), doc.form30(), doc.form31(), doc.form32(), separator: " | ")
    print(doc.form33(), doc.form34(), doc.form35(), doc.form36(), separator: " | ")
    print(await doc.later(), await doc.inClosure(), await doc.inTask().value, separator: " | ")
}
