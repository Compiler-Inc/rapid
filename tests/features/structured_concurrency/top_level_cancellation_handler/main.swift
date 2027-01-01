let result = await withTaskCancellationHandler {
    return cancelValue()
} onCancel: {
}
print(result)
