import SwiftUI

/// A local draft for a typed backend state. Editing never starts RPCs.
/// Own the editor on the main actor and explicitly submit or discard edits.
@MainActor
public final class RivetStateEditor<Value: Sendable & Equatable>: ObservableObject {
    @Published public private(set) var draft: Value
    @Published public private(set) var baseline: Value
    @Published public private(set) var isSubmitting = false

    private let store: RivetStateStore
    private let key: RivetStateKey<Value>
    private final class Revision {}
    private var revision = Revision()

    public init(store: RivetStateStore, key: RivetStateKey<Value>, initialValue: Value) {
        self.store = store
        self.key = key
        self.draft = initialValue
        self.baseline = initialValue
    }

    public var isDirty: Bool { draft != baseline }

    public var binding: Binding<Value> {
        Binding(get: { self.draft }, set: { self.edit($0) })
    }

    public func edit(_ value: Value) {
        guard draft != value else { return }
        revision = Revision()
        draft = value
    }

    /// Adopt the cached backend value when available. Dirty drafts survive
    /// unless the caller explicitly requests replacement.
    @discardableResult
    public func synchronize(discardEdits: Bool = false) throws -> Bool {
        guard !isSubmitting else { return false }
        guard let value = try store.value(for: key) else { return false }
        let replace = discardEdits || !isDirty
        baseline = value
        if replace { edit(value) }
        return true
    }

    public func discard() {
        edit(baseline)
    }

    /// Returns the RPC response. The baseline is taken from the current
    /// projection, which may contain a newer event than the response.
    /// Concurrent submissions from this editor are rejected.
    @discardableResult
    public func submit() async throws -> Value {
        guard !isSubmitting else { throw RivetStateEditorError.alreadySubmitting }
        try Task.checkCancellation()
        let submittedRevision = revision
        let submitted = draft
        isSubmitting = true
        defer { isSubmitting = false }
        let confirmed = try await store.set(key, value: submitted)
        if let current = try store.value(for: key) {
            baseline = current
            if revision === submittedRevision { edit(current) }
        }
        return confirmed
    }
}

public enum RivetStateEditorError: Error, Equatable, Sendable {
    case alreadySubmitting
}
