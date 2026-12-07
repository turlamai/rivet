import Combine
import RivetRuntime

/// The most recent local operation for a key, independent of cached data.
public enum RivetStateActivity: Equatable, Sendable {
    case refreshing
    case writing
}

/// A host-owned observable projection of backend state. Forward state events
/// in transport order on the main actor. The backend remains authoritative.
@MainActor
public final class RivetStateStore: ObservableObject {
    @Published public private(set) var values: [String: RivetValue] = [:]

    /// Only the latest outstanding local operation per key is represented.
    /// Events can supersede a response without ending its transport operation.
    @Published public private(set) var activities: [String: RivetStateActivity] = [:]

    private let client: any RivetRPCClient
    // Identity tokens avoid wraparound and invalidate outstanding reads on
    // newer reads, writes, events, or reset.
    private final class Ticket {}
    private var pending: [String: Ticket] = [:]
    private var active: [String: Ticket] = [:]

    public init(client: any RivetRPCClient) {
        self.client = client
    }

    public func value(for name: String) -> RivetValue? {
        values[name]
    }

    public func activity(for name: String) -> RivetStateActivity? {
        activities[name]
    }

    public func apply(_ change: RivetStateChange) {
        pending.removeValue(forKey: change.name)
        publish(change.value, for: change.name)
    }

    @discardableResult
    public func receive(eventName: String, value: RivetValue) -> Bool {
        guard let change = RivetClient.stateChange(eventName: eventName, value: value) else {
            return false
        }
        apply(change)
        return true
    }

    /// Returns the server response. A superseded response does not replace
    /// newer cached state.
    @discardableResult
    public func refresh(_ name: String) async throws -> RivetValue {
        try Task.checkCancellation()
        let ticket = begin(name, activity: .refreshing)
        defer { retire(name, ticket) }
        let value = try await client.getState(name)
        try Task.checkCancellation()
        if pending[name] === ticket { publish(value, for: name) }
        return value
    }

    /// Publish the authoritative response, not the proposed value. An event
    /// received while the write is pending takes precedence over its reply.
    @discardableResult
    public func set(_ name: String, value: RivetValue) async throws -> RivetValue {
        try Task.checkCancellation()
        let ticket = begin(name, activity: .writing)
        defer { retire(name, ticket) }
        let confirmed = try await client.setState(name, value: value)
        try Task.checkCancellation()
        if pending[name] === ticket { publish(confirmed, for: name) }
        return confirmed
    }

    /// Clear the projection and invalidate all outstanding responses. This
    /// does not cancel remote requests or roll back backend side effects.
    public func reset() {
        pending.removeAll()
        active.removeAll()
        if !activities.isEmpty { activities = [:] }
        if !values.isEmpty { values = [:] }
    }

    private func begin(_ name: String, activity: RivetStateActivity) -> Ticket {
        let ticket = Ticket()
        pending[name] = ticket
        active[name] = ticket
        if activities[name] != activity { activities[name] = activity }
        return ticket
    }

    private func retire(_ name: String, _ ticket: Ticket) {
        if pending[name] === ticket { pending.removeValue(forKey: name) }
        if active[name] === ticket {
            active.removeValue(forKey: name)
            activities.removeValue(forKey: name)
        }
    }

    private func publish(_ value: RivetValue, for name: String) {
        if values[name] != value { values[name] = value }
    }
}
