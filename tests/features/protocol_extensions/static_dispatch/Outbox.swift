func viaExistential(_ message: any Message) -> String {
    return message.body() + " | " + message.footer()
}

func viaGeneric<M: Message>(_ message: M) -> String {
    return message.body() + " | " + message.footer()
}

func viaConcrete(_ invoice: Invoice, _ notice: Notice) -> String {
    return invoice.body() + " | " + invoice.footer() + " | " + notice.body() + " | " + notice.footer()
}
